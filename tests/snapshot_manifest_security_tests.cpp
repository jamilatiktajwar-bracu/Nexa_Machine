#include "nexa/c_api.h"
#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <string>

namespace fs = std::filesystem;

static bool writeText(const fs::path& path, const std::string& value) {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    output << value;
    output.flush();
    return static_cast<bool>(output);
}

static bool readLiveState(NexaContext* context, std::uint64_t session,
                          std::uint16_t address, std::uint8_t expectedRam,
                          std::uint8_t expectedDiskByte) {
    std::uint8_t ram = 0;
    std::array<std::uint8_t, 512> sector{};
    return nexa_memory_read(context, session, address, &ram) == 0 &&
        ram == expectedRam &&
        nexa_disk_read_sector(context, session, 0, sector.data()) == 0 &&
        sector[0] == expectedDiskByte;
}

int main() {
    const auto suffix = std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count());
    const auto root = fs::temp_directory_path() /
        ("nexa-snapshot-manifest-security-" + suffix);
    const auto vmPath = root / "guest.vm";
    const auto bundlePath = root / "bundle";
    const auto diskPath = root / "guest.disk";

    fs::remove_all(root);
    fs::create_directories(root);
    {
        std::ofstream disk(diskPath, std::ios::binary | std::ios::trunc);
        std::array<std::uint8_t, 512> zeroSector{};
        disk.write(reinterpret_cast<const char*>(zeroSector.data()),
                   static_cast<std::streamsize>(zeroSector.size()));
        if (!disk) return 1;
    }

    NexaContext* context = nexa_context_create();
    if (!context) {
        fs::remove_all(root);
        return 1;
    }

    const auto fail = [&](const char* message) {
        std::cerr << message << ": " << nexa_last_error(context) << '\n';
        nexa_context_destroy(context);
        fs::remove_all(root);
        return 2;
    };

    std::uint64_t session = 0;
    constexpr std::uint16_t ramAddress = 37;
    if (nexa_session_create(context, "manifest-security", 1024, &session) != 0)
        return fail("session creation failed");
    if (nexa_disk_attach(context, session, diskPath.string().c_str(), 512) != 0)
        return fail("disk attachment failed");
    if (nexa_session_load_assembly(context, session, "LOAD A, 17\nHALT\n") != 0)
        return fail("guest program load failed");
    if (nexa_memory_write(context, session, ramAddress, 0x11) != 0)
        return fail("baseline RAM write failed");
    if (nexa_snapshot_save_bundle(context, session, vmPath.string().c_str(),
                                  bundlePath.string().c_str()) != 0)
        return fail("baseline bundle save failed");

    std::array<std::uint8_t, 512> changedSector{};
    changedSector[0] = 0x44;
    if (nexa_memory_write(context, session, ramAddress, 0x22) != 0 ||
        nexa_disk_write_sector(context, session, 0, changedSector.data()) != 0 ||
        nexa_disk_flush(context, session) != 0)
        return fail("live state mutation failed");

    const auto manifestPath = bundlePath / "manifest.txt";
    std::ifstream manifestInput(manifestPath, std::ios::binary);
    std::string original((std::istreambuf_iterator<char>(manifestInput)),
                         std::istreambuf_iterator<char>());
    if (manifestInput.bad() || original.empty())
        return fail("could not read the valid snapshot manifest");
    // Close the Windows file handle before malformed fixtures replace manifest.txt.
    manifestInput.close();
    if (manifestInput.fail())
        return fail("could not close the valid snapshot manifest before replacement");

    std::istringstream records(original);
    std::string header, vmRecord, diskRecord;
    std::getline(records, header);
    std::getline(records, vmRecord);
    std::getline(records, diskRecord);
    // Text manifests may use CRLF on Windows; normalize line endings before
    // validating individual records while leaving the serialized fixture intact.
    const auto stripCarriageReturn = [](std::string& line) {
        if (!line.empty() && line.back() == '\\r') line.pop_back();
    };
    stripCarriageReturn(header);
    stripCarriageReturn(vmRecord);
    stripCarriageReturn(diskRecord);
    if (header != "NEXA_BUNDLE 2" ||
        vmRecord.rfind("VM ", 0) != 0 ||
        diskRecord.rfind("DISK 0 ", 0) != 0)
        return fail("unexpected baseline manifest layout");

    std::istringstream vmFields(vmRecord);
    std::string kind, vmRelative;
    std::uintmax_t vmSize = 0;
    std::uint64_t vmChecksum = 0;
    vmFields >> kind >> std::quoted(vmRelative) >> vmSize >> vmChecksum;
    if (!vmFields || kind != "VM")
        return fail("could not parse VM manifest record");

    std::ostringstream unsafeManifest;
    unsafeManifest << header << '\n'
                   << "VM " << std::quoted(std::string("generations/../escape.vm"))
                   << ' ' << vmSize << ' ' << vmChecksum << '\n'
                   << diskRecord << '\n';
    if (!writeText(manifestPath, unsafeManifest.str()))
        return fail("could not write path-traversal manifest fixture");

    if (nexa_snapshot_restore_bundle(context, session, vmPath.string().c_str(),
                                      bundlePath.string().c_str()) == 0 ||
        std::string(nexa_last_error(context)).find("unsafe payload path") == std::string::npos)
        return fail("path-traversal manifest was not rejected");
    if (!readLiveState(context, session, ramAddress, 0x22, 0x44))
        return fail("path-traversal rejection modified the live VM or disk");

    const auto duplicateManifest =
        header + '\n' + vmRecord + '\n' + diskRecord + '\n' + diskRecord + '\n';
    if (!writeText(manifestPath, duplicateManifest))
        return fail("could not write duplicate-device manifest fixture");
    if (nexa_snapshot_restore_bundle(context, session, vmPath.string().c_str(),
                                      bundlePath.string().c_str()) == 0 ||
        std::string(nexa_last_error(context)).find("duplicate disk manifest entry") == std::string::npos)
        return fail("duplicate disk entry was not rejected");
    if (!readLiveState(context, session, ramAddress, 0x22, 0x44))
        return fail("duplicate-entry rejection modified the live VM or disk");

    if (!writeText(manifestPath, original))
        return fail("could not restore valid manifest fixture");
    if (nexa_snapshot_restore_bundle(context, session, vmPath.string().c_str(),
                                     bundlePath.string().c_str()) != 0)
        return fail("valid bundle failed after malformed-manifest checks");
    if (!readLiveState(context, session, ramAddress, 0x11, 0x00))
        return fail("valid bundle did not restore the expected VM and disk data");

    nexa_context_destroy(context);
    fs::remove_all(root);
    std::cout << "Snapshot manifest path and duplicate-device security tests passed\n";
    return 0;
}
