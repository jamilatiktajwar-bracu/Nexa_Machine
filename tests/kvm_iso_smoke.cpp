#include "nexa/hypervisor.hpp"

#if defined(__linux__)
#include <cerrno>
#include <chrono>
#include <cstring>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <string>
#include <thread>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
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
}

int main() {
    const char* isoEnv = std::getenv("NEXA_UBUNTU_ISO");
    if (!isoEnv || !*isoEnv) {
        std::cerr << "Set NEXA_UBUNTU_ISO to a local Ubuntu Server ISO path.\n";
        return 2;
    }
    const std::filesystem::path iso(isoEnv);
    if (!std::filesystem::is_regular_file(iso)) {
        std::cerr << "Ubuntu ISO does not exist: " << iso << '\n';
        return 2;
    }
    if (::access("/dev/kvm", R_OK | W_OK) != 0) {
        std::cerr << "KVM device is unavailable or not accessible at /dev/kvm.\n";
        return 2;
    }

    const auto monitor = (std::filesystem::temp_directory_path() /
        ("nexa-kvm-iso-smoke-" + std::to_string(::getpid()) + ".monitor")).string();
    (void)::unlink(monitor.c_str());
    nexa::hypervisor::VmConfig config;
    config.name = "nexa-ubuntu-iso-smoke";
    config.vcpuCount = 2;
    config.memoryBytes = 2ULL * 1024ULL * 1024ULL * 1024ULL;
    config.bootImagePath = iso.string();
    config.monitorSocketPath = monitor;
    auto backend = nexa::hypervisor::createLinuxKvmBackend();
    if (!backend) return 2;

    const auto started = backend->start(config);
    if (!started.success) {
        std::cerr << "QEMU/KVM start failed: " << started.message << '\n';
        return 1;
    }

    std::string status;
    bool monitorReady = false;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    while (std::chrono::steady_clock::now() < deadline) {
        if (monitorCommand(monitor, "info status", status)) { monitorReady = true; break; }
        std::this_thread::sleep_for(std::chrono::milliseconds(150));
    }
    bool lifecyclePassed = monitorReady && status.find("running") != std::string::npos;
    std::string pausedStatus, resumedStatus;
    if (lifecyclePassed) {
        const auto paused = backend->pause();
        lifecyclePassed = paused.success && backend->state() == nexa::hypervisor::RuntimeState::Paused;
        lifecyclePassed = lifecyclePassed && monitorCommand(monitor, "info status", pausedStatus) &&
                          pausedStatus.find("paused") != std::string::npos;
    }
    if (lifecyclePassed) {
        const auto resumed = backend->resume();
        lifecyclePassed = resumed.success && backend->state() == nexa::hypervisor::RuntimeState::Running;
        lifecyclePassed = lifecyclePassed && monitorCommand(monitor, "info status", resumedStatus) &&
                          resumedStatus.find("running") != std::string::npos;
    }
    if (lifecyclePassed) {
        const auto powerdown = backend->requestShutdown();
        lifecyclePassed = powerdown.success &&
                          powerdown.message.find("ACPI") != std::string::npos;
    }
    const auto stopResult = backend->stop();
    (void)::unlink(monitor.c_str());
    if (!lifecyclePassed) {
        std::cerr << "Real QEMU/KVM ISO lifecycle verification failed. Initial response: " << status
                  << "\nPaused response: " << pausedStatus
                  << "\nResumed response: " << resumedStatus << '\n';
        return 1;
    }
    if (!stopResult.success) {
        std::cerr << "QEMU cleanup failed: " << stopResult.message << '\n';
        return 1;
    }
    std::cout << "Real QEMU/KVM ISO lifecycle passed: start, pause, resume, guest ACPI powerdown request, and stop.\n"
              << "This confirms hypervisor/ISO lifecycle only; it does not prove Ubuntu installer or guest userspace boot.\n";
    return 0;
}
#else
int main() {
    std::cerr << "The KVM ISO smoke test is Linux-only.\n";
    return 2;
}
#endif
