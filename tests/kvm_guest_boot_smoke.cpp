#include "nexa/hypervisor.hpp"

#if defined(__linux__)
#include <charconv>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <csignal>
#include <fcntl.h>
#include <filesystem>
#include <iostream>
#include <string>
#include <thread>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

namespace {
bool monitorCommand(const std::string& path, const std::string& command, std::string& response) {
    const int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return false;
    timeval timeout{3, 0};
    (void)::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    if (path.size() >= sizeof(address.sun_path)) { ::close(fd); return false; }
    std::memcpy(address.sun_path, path.c_str(), path.size() + 1);
    if (::connect(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0) {
        ::close(fd);
        return false;
    }
    char greeting[512]{};
    if (::recv(fd, greeting, sizeof(greeting) - 1, 0) <= 0) { ::close(fd); return false; }
    const std::string request = command + "\n";
    const auto sent = ::send(fd, request.data(), request.size(), MSG_NOSIGNAL);
    if (sent != static_cast<ssize_t>(request.size())) { ::close(fd); return false; }
    char buffer[4096]{};
    const auto received = ::recv(fd, buffer, sizeof(buffer) - 1, 0);
    if (received > 0) response.assign(buffer, static_cast<std::size_t>(received));
    ::close(fd);
    return received > 0;
}

int runSshProbe(const std::string& key, const std::string& port, const std::string& command) {
    const pid_t child = ::fork();
    if (child < 0) return -1;
    if (child == 0) {
        const int nullfd = ::open("/dev/null", O_WRONLY | O_CLOEXEC);
        if (nullfd >= 0) {
            // Keep successful guest health output visible in the CI log while
            // suppressing repeated SSH connection-refused messages during boot.
            (void)::dup2(nullfd, STDERR_FILENO);
            ::close(nullfd);
        }
        ::execlp("ssh", "ssh",
            "-i", key.c_str(),
            "-p", port.c_str(),
            "-o", "BatchMode=yes",
            "-o", "StrictHostKeyChecking=no",
            "-o", "UserKnownHostsFile=/dev/null",
            "-o", "ConnectTimeout=3",
            "-o", "ConnectionAttempts=1",
            "-o", "ServerAliveInterval=2",
            "-o", "ServerAliveCountMax=2",
            "-o", "LogLevel=ERROR",
            "nexa-ci@127.0.0.1", command.c_str(),
            static_cast<char*>(nullptr));
        _exit(127);
    }
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(8);
    int status = 0;
    while (std::chrono::steady_clock::now() < deadline) {
        const auto result = ::waitpid(child, &status, WNOHANG);
        if (result == child) return WIFEXITED(status) ? WEXITSTATUS(status) : 128;
        if (result < 0 && errno != EINTR) return -1;
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    (void)::kill(child, SIGTERM);
    while (::waitpid(child, &status, 0) < 0 && errno == EINTR) {}
    return 124;
}

bool guestBootProbe(const std::string& key, const std::string& port,
                    const std::string& command,
                    nexa::hypervisor::Backend& backend) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::minutes(4);
    unsigned attempts = 0;
    while (std::chrono::steady_clock::now() < deadline) {
        if (backend.state() != nexa::hypervisor::RuntimeState::Running) {
            std::cerr << "QEMU stopped before the Ubuntu guest health probe succeeded.\n";
            return false;
        }
        const int result = runSshProbe(key, port, command);
        if (result == 0) {
            std::cout << "Ubuntu guest health probe succeeded after " << attempts + 1
                      << " SSH attempt(s).\n";
            return true;
        }
        ++attempts;
        std::this_thread::sleep_for(std::chrono::seconds(2));
    }
    std::cerr << "Ubuntu guest did not become SSH/health-probe ready within four minutes ("
              << attempts << " attempts).\n";
    return false;
}
}

int main() {
    const char* diskEnv = std::getenv("NEXA_UBUNTU_GUEST_DISK");
    const char* seedEnv = std::getenv("NEXA_CLOUD_INIT_SEED");
    const char* keyEnv = std::getenv("NEXA_GUEST_SSH_KEY");
    const char* portEnv = std::getenv("NEXA_GUEST_SSH_PORT");
    if (!diskEnv || !seedEnv || !keyEnv || !portEnv) {
        std::cerr << "Required: NEXA_UBUNTU_GUEST_DISK, NEXA_CLOUD_INIT_SEED, "
                     "NEXA_GUEST_SSH_KEY, NEXA_GUEST_SSH_PORT.\n";
        return 2;
    }
    std::uint64_t portValue = 0;
    const std::string portText(portEnv);
    const auto parsed = std::from_chars(portText.data(), portText.data() + portText.size(), portValue);
    if (parsed.ec != std::errc{} || parsed.ptr != portText.data() + portText.size() ||
        portValue == 0 || portValue > 65535) {
        std::cerr << "NEXA_GUEST_SSH_PORT must be between 1 and 65535.\n";
        return 2;
    }
    const std::filesystem::path disk(diskEnv), seed(seedEnv), key(keyEnv);
    if (!std::filesystem::is_regular_file(disk) ||
        !std::filesystem::is_regular_file(seed) ||
        !std::filesystem::is_regular_file(key)) {
        std::cerr << "Ubuntu guest disk, cloud-init seed, and SSH private key must exist.\n";
        return 2;
    }
    if (::access("/dev/kvm", R_OK | W_OK) != 0) {
        std::cerr << "KVM device is unavailable or not accessible at /dev/kvm.\n";
        return 2;
    }
    if (::access("/usr/bin/ssh", X_OK) != 0 && ::access("/bin/ssh", X_OK) != 0) {
        std::cerr << "OpenSSH client is required for the in-guest health probe.\n";
        return 2;
    }

    const auto root = std::filesystem::temp_directory_path() /
        ("nexa-ubuntu-guest-boot-" + std::to_string(::getpid()));
    std::filesystem::create_directories(root);
    const auto monitor = (root / "qemu.monitor").string();
    const auto ptyMetadata = (root / "serial.pty").string();
    const auto qemuLog = (root / "qemu.stderr.log").string();

    nexa::hypervisor::VmConfig config;
    config.name = "nexa-ubuntu-guest-health";
    config.vcpuCount = 2;
    config.memoryBytes = 2ULL * 1024ULL * 1024ULL * 1024ULL;
    config.diskImagePath = disk.string();
    config.cloudInitSeedPath = seed.string();
    config.sshHostForwardPort = static_cast<std::uint16_t>(portValue);
    config.monitorSocketPath = monitor;
    config.serialPtyPathFile = ptyMetadata;
    config.qemuLogPath = qemuLog;

    auto backend = nexa::hypervisor::createLinuxKvmBackend();
    if (!backend) {
        std::cerr << "Linux KVM backend is unavailable.\n";
        return 2;
    }
    const auto started = backend->start(config);
    if (!started.success) {
        std::cerr << "Ubuntu guest QEMU/KVM start failed: " << started.message
                  << "\nQEMU log: " << qemuLog << '\n';
        return 1;
    }
    std::cout << "QEMU/KVM launched the Ubuntu cloud disk; waiting for cloud-init and SSH health probe.\n";

    const std::string guestCommand =
        "set -eu; . /etc/os-release; test \"$ID\" = ubuntu; "
        "cloud-init status --wait; test -f /var/lib/nexa-guest-boot-ok; "
        "printf 'NEXA_UBUNTU_GUEST_BOOT_OK '; uname -r";
    bool passed = guestBootProbe(key.string(), portText, guestCommand, *backend);

    std::string initialStatus, pausedStatus, resumedStatus;
    if (passed) {
        passed = monitorCommand(monitor, "info status", initialStatus) &&
                 initialStatus.find("running") != std::string::npos;
    }
    if (passed) {
        const auto paused = backend->pause();
        passed = paused.success &&
                 backend->state() == nexa::hypervisor::RuntimeState::Paused &&
                 monitorCommand(monitor, "info status", pausedStatus) &&
                 pausedStatus.find("paused") != std::string::npos;
    }
    if (passed) {
        const auto resumed = backend->resume();
        passed = resumed.success &&
                 backend->state() == nexa::hypervisor::RuntimeState::Running &&
                 monitorCommand(monitor, "info status", resumedStatus) &&
                 resumedStatus.find("running") != std::string::npos;
    }
    if (passed) passed = guestBootProbe(key.string(), portText, guestCommand, *backend);

    bool gracefulShutdown = false;
    if (passed) {
        const auto shutdown = backend->requestShutdown();
        passed = shutdown.success &&
                 shutdown.message.find("ACPI") != std::string::npos;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
        while (passed && std::chrono::steady_clock::now() < deadline) {
            const auto state = backend->state();
            if (state == nexa::hypervisor::RuntimeState::Stopped) {
                gracefulShutdown = true;
                break;
            }
            if (state == nexa::hypervisor::RuntimeState::Failed) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(250));
        }
        passed = passed && gracefulShutdown;
    }

    const auto stopped = backend->stop();
    (void)::unlink(monitor.c_str());
    (void)::unlink(ptyMetadata.c_str());
    if (!passed || !stopped.success) {
        std::cerr << "Ubuntu guest boot/lifecycle verification FAILED.\n"
                  << "Initial HMP: " << initialStatus
                  << "\nPaused HMP: " << pausedStatus
                  << "\nResumed HMP: " << resumedStatus
                  << "\nGraceful ACPI shutdown: " << (gracefulShutdown ? "yes" : "no")
                  << "\nQEMU diagnostics: " << qemuLog << '\n';
        return 1;
    }
    std::cout << "PASS: real Ubuntu cloud guest boot, cloud-init health marker, SSH probe, "
                 "QEMU pause/resume, post-resume guest probe, graceful ACPI shutdown, and cleanup.\n";
    std::cout << "QEMU diagnostics: " << qemuLog << '\n';
    return 0;
}
#else
int main() {
    std::cerr << "The real Ubuntu guest boot test is Linux-only.\n";
    return 2;
}
#endif
