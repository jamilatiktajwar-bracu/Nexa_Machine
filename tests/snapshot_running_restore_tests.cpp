#include "nexa/c_api.h"
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <string>

namespace fs = std::filesystem;

int main() {
    const auto suffix = std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count());
    const auto root = fs::temp_directory_path() /
        ("nexa-running-restore-preflight-" + suffix);
    const auto vmPath = root / "guest.vm";
    const auto bundlePath = root / "bundle";

    fs::remove_all(root);
    fs::create_directories(root);

    NexaContext* context = nexa_context_create();
    if (!context) return 1;

    const auto fail = [&](const char* message) {
        std::cerr << message << ": " << nexa_last_error(context) << '\n';
        nexa_context_destroy(context);
        fs::remove_all(root);
        return 2;
    };

    std::uint64_t session = 0;
    if (nexa_session_create(context, "running-restore-preflight", 1024, &session) != 0)
        return fail("session creation failed");
    if (nexa_session_load_assembly(context, session,
            "loop:\nJMP loop\n") != 0)
        return fail("guest program load failed");
    if (nexa_snapshot_save_bundle(context, session, vmPath.string().c_str(),
                                  bundlePath.string().c_str()) != 0)
        return fail("baseline snapshot save failed");
    if (nexa_session_start(context, session) != 0)
        return fail("guest session start failed");

    constexpr std::uint16_t address = 42;
    constexpr std::uint8_t liveValue = 0xa5;
    if (nexa_memory_write(context, session, address, liveValue) != 0)
        return fail("live RAM mutation failed");

    NexaSessionInfo before{};
    if (nexa_session_info(context, session, &before) != 0 ||
        before.state != NEXA_RUNNING)
        return fail("session did not enter the running state");

    const int recoveryResult = nexa_snapshot_recover_bundle(
        context, session, vmPath.string().c_str(), bundlePath.string().c_str());
    if (recoveryResult == 0 ||
        std::string(nexa_last_error(context)).find("Pause the VM session") == std::string::npos)
        return fail("recovery did not reject the running session");

    std::uint8_t observed = 0;
    NexaSessionInfo afterRecovery{};
    if (nexa_memory_read(context, session, address, &observed) != 0 ||
        observed != liveValue ||
        nexa_session_info(context, session, &afterRecovery) != 0 ||
        afterRecovery.state != NEXA_RUNNING)
        return fail("recovery changed the live running VM");

    const int restoreResult = nexa_snapshot_restore_bundle(
        context, session, vmPath.string().c_str(), bundlePath.string().c_str());
    if (restoreResult == 0 ||
        std::string(nexa_last_error(context)).find("Pause the VM session") == std::string::npos)
        return fail("restore did not reject the running session");

    observed = 0;
    NexaSessionInfo afterRestore{};
    if (nexa_memory_read(context, session, address, &observed) != 0 ||
        observed != liveValue ||
        nexa_session_info(context, session, &afterRestore) != 0 ||
        afterRestore.state != NEXA_RUNNING)
        return fail("restore changed the live running VM");

    nexa_context_destroy(context);
    fs::remove_all(root);
    std::cout << "Running-session snapshot restore/recovery preflight tests passed\n";
    return 0;
}
