#include "nexa/hypervisor.hpp"
#include <cassert>
#include <iostream>
#include <filesystem>
#include <fstream>
#if defined(__linux__)
#include <cstdlib>
#include <unistd.h>
#endif

int main() {
    using namespace nexa::hypervisor;
    auto backend=createLinuxKvmBackend();
    assert(!createVirtualDiskImage("", 1024).success);
    assert(!createVirtualDiskImage("/tmp/nexa-test.img", 0).success);
    assert(!createVirtualDiskImage("/tmp/nexa-test.img", 1024, "vdi").success);
#if !defined(__linux__)
    assert(!backend);
    std::cout<<"Linux KVM backend unavailable on this platform; factory stub verified\n";
    return 0;
#else
    assert(backend);
    const auto caps=backend->capabilities();
    assert(caps.kind==BackendKind::LinuxKvm);
    assert(backend->state()==RuntimeState::Stopped);
    VmConfig bad;
    auto result=backend->start(bad);
    assert(!result.success);
    assert(result.message.find("name")!=std::string::npos);
    bad.name="invalid name";
    result=backend->start(bad);
    assert(!result.success);
    assert(result.message.find("VM name")!=std::string::npos);
    bad.name="testvm";
    bad.vcpuCount=0;
    result=backend->start(bad);
    assert(!result.success);
    assert(result.message.find("vCPU")!=std::string::npos);
    bad.vcpuCount=1;
    bad.memoryBytes=64ULL*1024*1024;
    result=backend->start(bad);
    assert(!result.success);
    assert(result.message.find("RAM")!=std::string::npos);
    bad.memoryBytes=512ULL*1024*1024+1;
    result=backend->start(bad);
    assert(!result.success);
    assert(result.message.find("whole number of MiB")!=std::string::npos);
    bad.memoryBytes=512ULL*1024*1024;
    bad.monitorSocketPath=std::string(200, 'x');
    result=backend->start(bad);
    assert(!result.success);
    assert(result.message.find("monitor socket path is too long")!=std::string::npos);
    bad.monitorSocketPath.clear();
    bad.diskImagePath="/tmp/disk,image.raw";
    result=backend->start(bad);
    assert(!result.success);
    assert(result.message.find("commas")!=std::string::npos);
    bad.diskImagePath.clear();
    bad.bootImagePath="/path/that/does/not/exist.iso";
    result=backend->start(bad);
    assert(!result.success);
    assert(result.message.find("Boot image")!=std::string::npos);
    assert(backend->state()==RuntimeState::Stopped);

    // The fake QEMU process implements a small HMP server and emits the
    // standard QEMU PTY discovery message. This exercises the real Unix-socket
    // monitor client and PTY metadata path without requiring /dev/kvm.
    const auto temp = std::filesystem::temp_directory_path() / "nexa-hypervisor-lifecycle";
    std::filesystem::remove_all(temp);
    std::filesystem::create_directories(temp);
    const auto fakeQemu = temp / "fake-qemu";
    const auto fakeIso = temp / "boot.iso";
    const auto monitor = temp / "qemu.monitor";
    const auto ptyMetadata = temp / "serial.pty";
    const auto qemuLog = temp / "qemu.stderr.log";
    { std::ofstream iso(fakeIso); iso << "test"; }
    {
        std::ofstream script(fakeQemu);
        script << R"SH(#!/bin/sh
exec python3 - "$@" <<'PYTHON'
import os, pty, signal, socket, sys, time
args = sys.argv[1:]
monitor = None
for index, argument in enumerate(args[:-1]):
    if argument == "-monitor" and args[index + 1].startswith("unix:"):
        monitor = args[index + 1][5:].split(",", 1)[0]
master, slave = pty.openpty()
pty_path = os.ttyname(slave)
os.close(slave)
server = None
if monitor:
    server = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    server.bind(monitor)
    os.chmod(monitor, 0o600)
    server.listen(4)
    server.settimeout(0.2)
print("char device redirected to " + pty_path + " (label serial0)", file=sys.stderr, flush=True)
if server:
    running = True
    while running:
        try:
            connection, _ = server.accept()
        except socket.timeout:
            continue
        with connection:
            connection.sendall(b"QEMU monitor ready\r\n(qemu) ")
            command = connection.recv(4096).decode("utf-8", "replace").strip()
            connection.sendall(("OK: " + command + "\r\n(qemu) ").encode())
        if command == "quit":
            running = False
    server.close()
else:
    while True:
        time.sleep(0.2)
PYTHON
)SH";
    }
    std::filesystem::permissions(fakeQemu,
        std::filesystem::perms::owner_read | std::filesystem::perms::owner_write | std::filesystem::perms::owner_exec);
    ::setenv("NEXA_QEMU_SYSTEM", fakeQemu.c_str(), 1);
    auto lifecycle = createLinuxKvmBackend();
    VmConfig live;
    live.name = "lifecycle-test";
    live.bootImagePath = fakeIso.string();
    live.monitorSocketPath = monitor.string();
    live.serialPtyPathFile = ptyMetadata.string();
    live.qemuLogPath = qemuLog.string();
    auto launched = lifecycle->start(live);
    assert(launched.success);
    assert(lifecycle->state() == RuntimeState::Running);
    assert(std::filesystem::exists(monitor));
    std::ifstream ptyInput(ptyMetadata);
    std::string ptyPath;
    assert(std::getline(ptyInput, ptyPath));
    assert(ptyPath.rfind("/dev/pts/", 0) == 0);
    const auto paused = lifecycle->pause();
    assert(paused.success && paused.message.find("OK: stop") != std::string::npos);
    assert(lifecycle->state() == RuntimeState::Paused);
    const auto resumed = lifecycle->resume();
    assert(resumed.success && resumed.message.find("OK: cont") != std::string::npos);
    assert(lifecycle->state() == RuntimeState::Running);
    const auto powerdown = lifecycle->requestShutdown();
    assert(powerdown.success);
    assert(powerdown.message.find("ACPI") != std::string::npos);
    assert(lifecycle->stop().success);
    assert(lifecycle->state() == RuntimeState::Stopped);
    ::unsetenv("NEXA_QEMU_SYSTEM");
    std::error_code cleanup;
    std::filesystem::remove_all(temp, cleanup);
    std::cout<<"Hypervisor backend validation and lifecycle tests passed\n";
#endif
}
