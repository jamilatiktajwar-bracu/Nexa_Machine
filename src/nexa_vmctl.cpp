#include "nexa/hypervisor.hpp"

#include <charconv>
#include <cstdlib>
#include <stdexcept>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace fs = std::filesystem;
using nexa::hypervisor::VmConfig;

namespace {
fs::path configRoot() {
    if (const char* value = std::getenv("NEXA_VM_HOME"); value && *value)
        return fs::path(value) / "machines";
    if (const char* home = std::getenv("HOME"); home && *home)
        return fs::path(home) / ".nexa" / "machines";
#ifdef _WIN32
    if (const char* profile = std::getenv("USERPROFILE"); profile && *profile)
        return fs::path(profile) / ".nexa" / "machines";
#endif
    return fs::current_path() / ".nexa-machines";
}

bool validName(std::string_view name) {
    if (name.empty() || name.size() > 48 || name == "." || name == "..") return false;
    for (unsigned char c : name)
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') || c == '-' || c == '_')) return false;
    return true;
}

bool parseUnsigned(std::string_view text, std::uint64_t& value) {
    if (text.empty()) return false;
    const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
    return result.ec == std::errc{} && result.ptr == text.data() + text.size();
}

bool readConfig(const fs::path& path, VmConfig& config) {
    std::ifstream input(path);
    if (!input) return false;
    std::string line;
    unsigned version = 0;
    while (std::getline(input, line)) {
        const auto split = line.find('=');
        if (split == std::string::npos) return false;
        const auto key = line.substr(0, split);
        const auto value = line.substr(split + 1);
        if (key == "version") {
            std::uint64_t parsed{};
            if (!parseUnsigned(value, parsed) || parsed != 1) return false;
            version = static_cast<unsigned>(parsed);
        } else if (key == "name") config.name = value;
        else if (key == "vcpu") {
            std::uint64_t parsed{};
            if (!parseUnsigned(value, parsed) || parsed == 0 ||
                parsed > std::numeric_limits<std::uint32_t>::max()) return false;
            config.vcpuCount = static_cast<std::uint32_t>(parsed);
        } else if (key == "memory_bytes") {
            if (!parseUnsigned(value, config.memoryBytes)) return false;
        } else if (key == "boot_iso") config.bootImagePath = value;
        else if (key == "disk_image") config.diskImagePath = value;
        else if (key == "disk_bytes") {
            if (!parseUnsigned(value, config.diskBytes)) return false;
        } else return false;
    }
    return input.eof() && version == 1 && validName(config.name) &&
           config.memoryBytes >= 128ULL * 1024ULL * 1024ULL &&
           config.vcpuCount > 0;
}

bool writeConfig(const fs::path& path, const VmConfig& config) {
    // Paths are stored one per line; reject line breaks to keep the format unambiguous.
    const auto safe = [](const std::string& value) {
        return value.find_first_of("\r\n") == std::string::npos;
    };
    if (!safe(config.bootImagePath) || !safe(config.diskImagePath)) return false;
    const fs::path temporary = path.string() + ".tmp";
    {
        std::ofstream out(temporary, std::ios::out | std::ios::trunc);
        if (!out) return false;
        out << "version=1\nname=" << config.name
            << "\nvcpu=" << config.vcpuCount
            << "\nmemory_bytes=" << config.memoryBytes
            << "\nboot_iso=" << config.bootImagePath
            << "\ndisk_image=" << config.diskImagePath
            << "\ndisk_bytes=" << config.diskBytes << '\n';
        out.flush();
        if (!out) { out.close(); std::error_code ignored; fs::remove(temporary, ignored); return false; }
    }
    std::error_code ec;
    fs::rename(temporary, path, ec);
    if (ec) { fs::remove(temporary, ec); return false; }
    return true;
}

void usage() {
    std::cout <<
        "Nexa real VM manager (Linux KVM/QEMU backend)\n"
        "  nexa-vm create NAME MEMORY_MB VCPUS ISO_PATH DISK_PATH DISK_SIZE_GB\n"
        "  nexa-vm list\n"
        "  nexa-vm show NAME\n"
        "  nexa-vm delete NAME\n"
        "  nexa-vm run NAME   (foreground interactive monitor session)\n"
        "Environment: NEXA_VM_HOME overrides the VM data directory.\n";
}
}

int main(int argc, char** argv) {
    try {
        if (argc < 2) { usage(); return 2; }
        const std::string command = argv[1];
        const fs::path root = configRoot();
        std::error_code ec;

        if (command == "create") {
            if (argc != 8 || !validName(argv[2])) { usage(); return 2; }
            std::uint64_t memoryMb{}, vcpus{}, diskSizeGb{};
            if (!parseUnsigned(argv[3], memoryMb) || memoryMb < 128 ||
                memoryMb > (std::numeric_limits<std::uint64_t>::max() / (1024ULL * 1024ULL)) ||
                !parseUnsigned(argv[4], vcpus) || vcpus == 0 ||
                vcpus > std::numeric_limits<std::uint32_t>::max() ||
                !parseUnsigned(argv[7], diskSizeGb) || diskSizeGb == 0 ||
                diskSizeGb > std::numeric_limits<std::uint64_t>::max() / (1024ULL * 1024ULL * 1024ULL)) {
                std::cerr << "Invalid memory, vCPU count, or disk size (minimum memory: 128 MiB; disk size must be positive GiB).\n";
                return 2;
            }
            VmConfig config;
            config.name = argv[2];
            config.memoryBytes = memoryMb * 1024ULL * 1024ULL;
            config.vcpuCount = static_cast<std::uint32_t>(vcpus);
            config.bootImagePath = argv[5];
            config.diskImagePath = argv[6];
            config.diskBytes = diskSizeGb * 1024ULL * 1024ULL * 1024ULL;
            if (config.bootImagePath.empty() || config.diskImagePath.empty()) {
                std::cerr << "ISO and disk paths are required.\n";
                return 2;
            }
            fs::create_directories(root, ec);
            if (ec) throw std::runtime_error("Cannot create VM directory: " + ec.message());
            const auto file = root / (config.name + ".nvm");
            if (fs::exists(file, ec) || ec) {
                std::cerr << "VM already exists or its config cannot be inspected.\n";
                return 1;
            }
            const auto disk = nexa::hypervisor::createVirtualDiskImage(config.diskImagePath, config.diskBytes, "qcow2");
            if (!disk.success) throw std::runtime_error("Virtual disk creation failed: " + disk.message);
            if (!writeConfig(file, config)) {
                std::error_code cleanupError;
                fs::remove(config.diskImagePath, cleanupError);
                throw std::runtime_error("Could not persist VM configuration; newly created disk cleanup " +
                    std::string(cleanupError ? "also failed: " + cleanupError.message() : "completed"));
            }
            std::cout << "Created VM " << config.name << " at " << file
                      << "\nDisk: " << config.diskImagePath << " (" << diskSizeGb << " GiB, qcow2)\n";
            return 0;
        }

        if (command == "list") {
            if (!fs::exists(root, ec)) { std::cout << "No VMs configured.\n"; return 0; }
            if (ec) throw std::runtime_error("Cannot inspect VM directory: " + ec.message());
            for (fs::directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
                if (!it->is_regular_file(ec) || it->path().extension() != ".nvm") continue;
                VmConfig config;
                if (readConfig(it->path(), config)) std::cout << config.name << '\n';
                else std::cerr << "Skipping invalid config: " << it->path() << '\n';
            }
            if (ec) throw std::runtime_error("Cannot enumerate VM directory: " + ec.message());
            return 0;
        }

        if ((command == "show" || command == "delete" || command == "run") &&
            argc == 3 && validName(argv[2])) {
            const auto file = root / (std::string(argv[2]) + ".nvm");
            if (command == "delete") {
                if (!fs::remove(file, ec) || ec) throw std::runtime_error("VM not found or cannot be deleted");
                std::cout << "Deleted VM definition; disk image was retained.\n";
                return 0;
            }
            VmConfig config;
            if (!readConfig(file, config)) throw std::runtime_error("VM config missing, invalid, or unsupported");
            if (command == "show") {
                std::cout << "Name: " << config.name << "\nvCPU: " << config.vcpuCount
                          << "\nMemory: " << config.memoryBytes << " bytes\nISO: "
                          << config.bootImagePath << "\nDisk: " << config.diskImagePath << '\n';
                return 0;
            }
            auto backend = nexa::hypervisor::createLinuxKvmBackend();
            if (!backend) throw std::runtime_error("Linux KVM backend is unavailable on this platform");
            config.monitorSocketPath = (root / (config.name + ".monitor")).string();
            config.serialLogPath = (root / (config.name + ".serial.log")).string();
            const auto started = backend->start(config);
            if (!started.success) throw std::runtime_error(started.message);
            std::cout << "QEMU started. Commands: status, pause, resume, shutdown, stop\\n";
            std::string line;
            while (std::cout << "nexa-vm> " && std::getline(std::cin, line)) {
                if (line == "status") {
                    std::cout << "State: " << static_cast<int>(backend->state()) << '\\n';
                } else if (line == "pause") {
                    const auto result = backend->pause(); std::cout << result.message << '\\n';
                } else if (line == "resume") {
                    const auto result = backend->resume(); std::cout << result.message << '\\n';
                } else if (line == "shutdown") {
                    const auto result = backend->requestShutdown(); std::cout << result.message << '\\n';
                } else if (line == "stop" || line == "quit") {
                    break;
                } else if (!line.empty()) {
                    std::cout << "Unknown command. Use status, pause, resume, shutdown, or stop.\\n";
                }
            }
            const auto stopped = backend->stop();
            if (!stopped.success) throw std::runtime_error(stopped.message);
            std::cout << stopped.message << '\\n';
            return 0;
        }
        usage();
        return 2;
    } catch (const std::exception& error) {
        std::cerr << "nexa-vm: " << error.what() << '\n';
        return 1;
    }
}
