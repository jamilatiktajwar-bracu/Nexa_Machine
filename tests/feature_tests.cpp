#include "nexa/config.hpp"
#include "nexa/virtual_disk.hpp"

#include <cassert>
#include <cstdio>
#include <fstream>
#include <stdexcept>
#include <vector>

int main() {
    const char* configPath = "nexa_test_config.json";
    const char* diskPath = "nexa_test.disk";
    const char* malformedPath = "nexa_test_malformed.disk";

    nexa::MachineConfig config;
    config.name = "TestVM";
    config.ramBytes = 512;
    config.diskPath = diskPath;
    config.diskBytes = 128;
    config.save(configPath);

    const auto loaded = nexa::MachineConfig::load(configPath);
    assert(loaded.name == "TestVM");
    assert(loaded.ramBytes == 512);
    assert(loaded.diskBytes == 128);

    // Config strings must remain valid JSON and round-trip quotes, slashes,
    // backslashes and control characters without truncating values.
    nexa::MachineConfig escapedConfig;
    escapedConfig.name = "VM \"quoted\" \\ path\nline";
    escapedConfig.diskPath = "disk \"image\" \\backup";
    escapedConfig.ramBytes = 1024;
    escapedConfig.diskBytes = 2048;
    const char* escapedConfigPath = "nexa_test_config_escaped.json";
    escapedConfig.save(escapedConfigPath);
    const auto escapedLoaded = nexa::MachineConfig::load(escapedConfigPath);
    assert(escapedLoaded.name == escapedConfig.name);
    assert(escapedLoaded.diskPath == escapedConfig.diskPath);
    assert(escapedLoaded.ramBytes == escapedConfig.ramBytes);
    assert(escapedLoaded.diskBytes == escapedConfig.diskBytes);
    std::remove(escapedConfigPath);

    const char* invalidConfigPath = "nexa_test_config_invalid.json";
    { std::ofstream invalid(invalidConfigPath); invalid << R"({"name":"bad\q escape"})"; }
    bool invalidConfigRejected = false;
    try { (void)nexa::MachineConfig::load(invalidConfigPath); }
    catch (const std::runtime_error&) { invalidConfigRejected = true; }
    assert(invalidConfigRejected);
    std::remove(invalidConfigPath);

    const char* invalidSizeConfigPath = "nexa_test_config_invalid_size.json";
    { std::ofstream invalid(invalidSizeConfigPath); invalid << R"({"disk_bytes":-1})"; }
    bool negativeSizeRejected = false;
    try { (void)nexa::MachineConfig::load(invalidSizeConfigPath); }
    catch (const std::runtime_error&) { negativeSizeRejected = true; }
    assert(negativeSizeRejected);
    { std::ofstream invalid(invalidSizeConfigPath); invalid << R"({"disk_bytes":134217729})"; }
    bool excessiveSizeRejected = false;
    try { (void)nexa::MachineConfig::load(invalidSizeConfigPath); }
    catch (const std::runtime_error&) { excessiveSizeRejected = true; }
    assert(excessiveSizeRejected);
    std::remove(invalidSizeConfigPath);

    const char* unicodeConfigPath = "nexa_test_config_unicode.json";
    { std::ofstream unicode(unicodeConfigPath); unicode << R"({"name":"caf\u00e9","disk_path":"\uD83C\uDF0D","ram_bytes":256,"disk_bytes":1})"; }
    const auto unicodeConfig = nexa::MachineConfig::load(unicodeConfigPath);
    assert(unicodeConfig.name == "caf\xC3\xA9");
    assert(unicodeConfig.diskPath == "\xF0\x9F\x8C\x8D");
    std::remove(unicodeConfigPath);

    nexa::VirtualDisk disk(diskPath, 128);
    disk.write(5, {1, 2, 3, 4});
    assert((disk.read(5, 4) == std::vector<unsigned char>{1, 2, 3, 4}));
    disk.flush();

    nexa::VirtualDisk reloaded(diskPath, 128);
    reloaded.load();
    assert((reloaded.read(5, 4) == std::vector<unsigned char>{1, 2, 3, 4}));

    bool outOfRange = false;
    try {
        reloaded.read(127, 2);
    } catch (const std::out_of_range&) {
        outOfRange = true;
    }
    assert(outOfRange);

    // A missing image represents a new, zero-filled disk.
    std::remove(malformedPath);
    nexa::VirtualDisk blank(malformedPath, 512);
    blank.load();
    assert((blank.read(0, 4) == std::vector<unsigned char>{0, 0, 0, 0}));

    // Existing images must match the configured capacity exactly.
    {
        std::ofstream malformed(malformedPath, std::ios::binary);
        malformed.put('x');
    }
    bool invalidSize = false;
    try {
        blank.load();
    } catch (const std::runtime_error&) {
        invalidSize = true;
    }
    assert(invalidSize);

    bool invalidCapacity = false;
    try {
        nexa::VirtualDisk invalid("", 0);
    } catch (const std::invalid_argument&) {
        invalidCapacity = true;
    }
    assert(invalidCapacity);

    std::remove(configPath);
    std::remove(diskPath);
    std::remove(malformedPath);
}
