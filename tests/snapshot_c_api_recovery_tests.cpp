#include "nexa/c_api.h"
#include "nexa/snapshot_journal.hpp"
#include "test_process.hpp"
#include <array>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <initializer_list>
#include <stdexcept>
#include <string>

namespace fs = std::filesystem;

static fs::path rootPath() {
    return fs::temp_directory_path() / "nexa-c-api-crash-recovery";
}
static void fillFile(const fs::path& path, unsigned char value) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    std::array<unsigned char, 512> bytes{};
    bytes.fill(value);
    out.write(reinterpret_cast<const char*>(bytes.data()),
              static_cast<std::streamsize>(bytes.size()));
    out.flush();
    if (!out) throw std::runtime_error("failed to write disk fixture");
}
static bool createSession(NexaContext* context, uint64_t& session) {
    return nexa_session_create(context, "restore-crash-test", 1024, &session) == 0;
}
static bool attachDisk(NexaContext* context, uint64_t session, const fs::path& disk) {
    return nexa_disk_attach(context, session, disk.string().c_str(), 512) == 0;
}

int main(int argc, char** argv) {
    std::cerr << "[TRACE] snapshot C API recovery test entered; argc=" << argc << std::endl;
    const auto root = rootPath();
    const auto disk = root / "guest.disk";
    const auto vmState = root / "snapshot.vm";
    const auto preCrashVm = root / "pre-crash.vm";
    const auto snapshotDir = root / "bundle";
    const auto journal = fs::path(disk.string() + ".nexa-journal");

    if (argc == 3 && std::string(argv[1]) == "--restore-crash-child") {
        std::cerr << "[TRACE] child mode entered; failpoint=" << argv[2] << std::endl;
        NexaContext* context = nexa_context_create();
        if (!context) return 10;
        uint64_t session = 0;
        if (!createSession(context, session) || !attachDisk(context, session, disk)) {
            std::cerr << "child setup failed: " << nexa_last_error(context) << '\n';
            nexa_context_destroy(context);
            return 11;
        }
        if (nexa_snapshot_load(context, session, preCrashVm.string().c_str()) != 0) {
            std::cerr << "child could not load pre-crash VM image: "
                      << nexa_last_error(context) << '\n';
            nexa_context_destroy(context);
            return 13;
        }
        nexa_snapshot_test_set_failpoint(std::stoi(argv[2]));
        const int result = nexa_snapshot_restore_bundle(context, session, vmState.string().c_str(), snapshotDir.string().c_str());
        std::cerr << "restore returned instead of crashing, result=" << result
                  << " error=" << nexa_last_error(context) << '\n';
        nexa_context_destroy(context);
        return 12;
    }

    fs::remove_all(root);
    fs::create_directories(root);
    fillFile(disk, 0x41);
    std::cerr << "[TRACE] parent fixture initialized" << std::endl;

    NexaContext* setup = nexa_context_create();
    if (!setup) return 1;
    uint64_t setupSession = 0;
    NexaSessionInfo expectedCpuState{};
    NexaCpuState expectedRegisters{};
    int guestAlive = 0;
    if (!createSession(setup, setupSession) || !attachDisk(setup, setupSession, disk) ||
        nexa_session_load_assembly(setup, setupSession, "LOAD A, 12\nLOAD B, 34\nHALT\n") != 0 ||
        nexa_session_start(setup, setupSession) != 0 ||
        nexa_session_step(setup, setupSession, &guestAlive) != 0 ||
        nexa_session_step(setup, setupSession, &guestAlive) != 0 ||
        nexa_session_info(setup, setupSession, &expectedCpuState) != 0 ||
        nexa_cpu_state_get(setup, setupSession, &expectedRegisters) != 0 ||
        expectedCpuState.instructions == 0 || expectedRegisters.accumulator != 12 ||
        expectedRegisters.second_register != 34 || expectedRegisters.halted != 0 ||
        nexa_memory_write(setup, setupSession, 17, 0x11) != 0 ||
        nexa_snapshot_save_bundle(setup, setupSession, vmState.string().c_str(),
                                  snapshotDir.string().c_str()) != 0) {
        std::cerr << "snapshot setup failed: " << nexa_last_error(setup) << '\n';
        nexa_context_destroy(setup);
        return 2;
    }

    std::array<uint8_t, 512> mutated{};
    mutated.fill(0x42);
    if (nexa_disk_write_sector(setup, setupSession, 0, mutated.data()) != 0 ||
        nexa_disk_flush(setup, setupSession) != 0 ||
        nexa_memory_write(setup, setupSession, 17, 0x22) != 0 ||
        nexa_snapshot_save(setup, setupSession, preCrashVm.string().c_str()) != 0) {
        std::cerr << "pre-crash state setup failed: " << nexa_last_error(setup) << '\n';
        nexa_context_destroy(setup);
        return 3;
    }
    nexa_context_destroy(setup);
    std::cerr << "[TRACE] baseline snapshot and pre-crash state saved" << std::endl;

    for (const int failpoint : {3, 4}) {
        for (int repetition = 0; repetition < 3; ++repetition) {
        std::cerr << "[TRACE] launching child failpoint=" << failpoint << " repetition=" << repetition << std::endl;
        const int childStatus = nexa_test::runChildProcess(
            argv[0], {"--restore-crash-child", std::to_string(failpoint)});
        const int expectedStatus = failpoint == 3 ? 83 : 84;
        std::cerr << "[TRACE] child returned status=" << childStatus << std::endl;
        if (childStatus != expectedStatus || !fs::exists(journal)) {
            std::cerr << "restore child missed crash failpoint " << failpoint
                      << " (status " << childStatus << ")\n";
            return 4;
        }

        // Recover the VM image and all disks before attaching devices in a fresh process.
        NexaContext* restarted = nexa_context_create();
        if (!restarted) return 5;
        uint64_t restartedSession = 0;
        NexaRecoveryReport recoveryReport{};
        std::cerr << "[TRACE] child crash observed; starting fresh-session recovery" << std::endl;
        if (nexa_session_create_recovering(restarted, "restarted-session", 1024,
                                               vmState.string().c_str(), snapshotDir.string().c_str(),
                                               &restartedSession) != 0 ||
            nexa_snapshot_recovery_report_get(restarted, &recoveryReport) != 0 ||
            recoveryReport.attempted != 1 || recoveryReport.success != 1 ||
            !attachDisk(restarted, restartedSession, disk)) {
            std::cerr << "restart session recovery failed: "
                      << nexa_last_error(restarted) << '\n';
            nexa_context_destroy(restarted);
            return 6;
        }
        std::cerr << "[TRACE] fresh-session recovery completed" << std::endl;
        std::array<uint8_t, 512> observed{};
        uint8_t restoredRam = 0;
        NexaSessionInfo restoredCpuState{};
        NexaCpuState restoredRegisters{};
        const int readStatus =
            nexa_disk_read_sector(restarted, restartedSession, 0, observed.data());
        const int memoryStatus = nexa_memory_read(restarted, restartedSession, 17, &restoredRam);
        const int cpuStatus = nexa_session_info(restarted, restartedSession, &restoredCpuState);
        const int registerStatus = nexa_cpu_state_get(restarted, restartedSession, &restoredRegisters);
        nexa_context_destroy(restarted);
        if (readStatus != 0 || observed[0] != 0x42 || memoryStatus != 0 ||
            restoredRam != 0x22 || cpuStatus != 0 ||
            restoredCpuState.pc != expectedCpuState.pc ||
            restoredCpuState.instructions != expectedCpuState.instructions ||
            registerStatus != 0 ||
            restoredRegisters.accumulator != expectedRegisters.accumulator ||
            restoredRegisters.second_register != expectedRegisters.second_register ||
            restoredRegisters.pc != expectedRegisters.pc ||
            restoredRegisters.instructions != expectedRegisters.instructions ||
            restoredRegisters.stack_depth != expectedRegisters.stack_depth ||
            restoredRegisters.halted != expectedRegisters.halted || fs::exists(journal)) {
            std::cerr << "new session did not restore pre-transaction RAM and disk at failpoint "
                      << failpoint << '\n';
            return 7;
            }
        }
    }

    std::cerr << "[TRACE] all six abrupt-crash recovery cycles passed; entering commit-marker consistency test" << std::endl;
    // The durable VM commit marker is published only after the disk
    // coordinator reaches COMMITTED. A contradictory PREPARED journal must
    // be rejected without rolling disks back or deleting recovery material.
    const auto rollbackDir = fs::path(snapshotDir.string() + ".rollback");
    const auto coordinator = rollbackDir / "transaction.journal";
    const auto rollbackDisk = rollbackDir / "device-0.disk";
    const auto committedMarker = fs::path(snapshotDir.string() + ".nexa-committed");
    fs::create_directories(rollbackDir);
    if (!fs::exists(disk)) {
        std::cerr << "disk fixture missing before commit-marker consistency test\n";
        return 8;
    }
    try {
        (void)nexa::snapshot::prepare(coordinator, {{disk, rollbackDisk}});
    } catch (const std::exception& e) {
        std::cerr << "could not prepare marker mismatch fixture: " << e.what() << '\n';
        return 8;
    }
    fillFile(disk, 0x43);
    {
        std::ofstream marker(committedMarker, std::ios::trunc);
        marker << "NEXA_BUNDLE_COMMITTED 1\n";
        marker.flush();
        if (!marker) {
            std::cerr << "could not write VM commit marker fixture\n";
            return 8;
        }
    }

    NexaContext* mismatch = nexa_context_create();
    if (!mismatch) return 8;
    uint64_t mismatchSession = 0;
    const int mismatchStatus = nexa_session_create_recovering(
        mismatch, "marker-mismatch-session", 1024, vmState.string().c_str(),
        snapshotDir.string().c_str(), &mismatchSession);
    NexaRecoveryReport mismatchReport{};
    const int reportStatus = nexa_snapshot_recovery_report_get(mismatch, &mismatchReport);
    nexa_context_destroy(mismatch);

    {
        // Keep the stream lifetime inside this scope. Windows does not permit
        // removing an open file on all CRT/filesystem paths; letting this
        // stream survive into remove_all(root) turned cleanup into a fail-fast
        // after every recovery assertion had already passed.
        std::ifstream diskAfterMismatch(disk, std::ios::binary);
        unsigned char diskByte = 0;
        diskAfterMismatch.read(reinterpret_cast<char*>(&diskByte), 1);
        if (mismatchStatus == 0 || mismatchSession != 0 || reportStatus != 0 ||
            mismatchReport.attempted != 1 || mismatchReport.success != 0 ||
            std::string(mismatchReport.phase) != "PREPARED" ||
            diskByte != 0x43 || !fs::exists(rollbackDisk) ||
            !fs::exists(coordinator) || !fs::exists(committedMarker)) {
            std::cerr << "PREPARED journal plus committed VM marker was not safely rejected\n";
            return 9;
        }
    } // Close diskAfterMismatch before removing the fixture directory.
    std::cerr << "[TRACE] commit-marker mismatch rejected safely; disk stream closed" << std::endl;

    fs::remove_all(root);
    std::cerr << "[TRACE] temporary recovery fixture cleanup completed" << std::endl;
    std::cout << "C API restore_bundle process-crash and session recovery tests passed\n";
    return 0;
}
