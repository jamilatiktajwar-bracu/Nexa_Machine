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
    bad.sshHostForwardPort=2222;
    result=backend->start(bad);
    assert(!result.success);
    assert(result.message.find("SSH host forwarding")!=std::string::npos);
    bad.sshHostForwardPort=0;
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
    const auto fakeDisk = temp / "guest.qcow2";
    const auto fakeSeed = temp / "seed.iso";
    const auto argsLog = temp / "qemu.args";
    { std::ofstream iso(fakeIso); iso << "test"; }
    { std::ofstream disk(fakeDisk); disk << "fake qcow2"; }
    { std::ofstream seed(fakeSeed); seed << "fake cloud-init seed"; }
    VmConfig invalidDiskFormat;
    invalidDiskFormat.name = "invalid-disk-format";
    invalidDiskFormat.diskImagePath = fakeDisk.string();
    invalidDiskFormat.diskImageFormat = "vdi";
    auto invalidDiskFormatResult = createLinuxKvmBackend()->start(invalidDiskFormat);
    assert(!invalidDiskFormatResult.success);
    assert(invalidDiskFormatResult.message.find("qcow2 or raw") != std::string::npos);

    VmConfig missingSeed;
    missingSeed.name = "missing-seed";
    missingSeed.diskImagePath = fakeDisk.string();
    missingSeed.cloudInitSeedPath = (temp / "absent-seed.iso").string();
    auto missingSeedResult = createLinuxKvmBackend()->start(missingSeed);
    assert(!missingSeedResult.success);
    assert(missingSeedResult.message.find("Cloud-init seed image") != std::string::npos);
    {
        std::ofstream script(fakeQemu);
        script << R"SH(#!/bin/sh
exec python3 - "$@" <<'PYTHON'
import os, pty, signal, socket, sys, time
args = sys.argv[1:]
with open(os.environ["NEXA_FAKE_QEMU_ARGS_LOG"], "w", encoding="utf-8") as captured:
    captured.write("\n".join(args))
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
    ::setenv("NEXA_FAKE_QEMU_ARGS_LOG", argsLog.c_str(), 1);

    const auto fakeQemuImg = temp / "fake-qemu-img";
    const auto qemuImgArgsLog = temp / "qemu-img.args";
    {
        std::ofstream script(fakeQemuImg);
        script << R"PY(#!/usr/bin/env python3
import json, os, pathlib, sys
args = sys.argv[1:]
with open(os.environ["NEXA_FAKE_QEMU_IMG_ARGS_LOG"], "a", encoding="utf-8") as log:
    log.write(json.dumps(args) + "\n")
if not args:
    sys.exit(2)
command = args[0]
if command == "create":
    destination = args[-1] if "-b" in args else args[-2]
    pathlib.Path(destination).touch()
elif command == "convert":
    pathlib.Path(args[-1]).touch()
elif command == "resize":
    pass
elif command == "info":
    print(json.dumps({"filename": args[-1], "format": "qcow2", "virtual-size": 4096}))
else:
    sys.exit(2)
)PY";
    }
    std::filesystem::permissions(fakeQemuImg,
        std::filesystem::perms::owner_read | std::filesystem::perms::owner_write | std::filesystem::perms::owner_exec);
    ::setenv("NEXA_QEMU_IMG", fakeQemuImg.c_str(), 1);
    ::setenv("NEXA_FAKE_QEMU_IMG_ARGS_LOG", qemuImgArgsLog.c_str(), 1);
    const auto rawDisk = temp / "raw-disk.img";
    const auto overlayDisk = temp / "overlay-disk.qcow2";
    const auto flatDisk = temp / "flat-disk.qcow2";
    assert(createVirtualDiskImage(rawDisk.string(), 1024 * 1024, "raw").success);
    assert(std::filesystem::exists(rawDisk));
    assert(!createVirtualDiskImage(rawDisk.string(), 1024, "raw").success);
    assert(createVirtualDiskOverlay(rawDisk.string(), "raw", overlayDisk.string()).success);
    assert(std::filesystem::exists(overlayDisk));
    assert(!createVirtualDiskOverlay((temp / "missing.img").string(), "raw",
                                     (temp / "missing-overlay.qcow2").string()).success);
    assert(!createVirtualDiskOverlay(rawDisk.string(), "vdi",
                                     (temp / "invalid-overlay.qcow2").string()).success);
    assert(resizeVirtualDiskImage(overlayDisk.string(), 8192, "qcow2").success);
    assert(!resizeVirtualDiskImage(overlayDisk.string(), 8192, "vdi").success);
    assert(!resizeVirtualDiskImage(overlayDisk.string(), 4096, "qcow2").success);
    const auto rawDiskSymlink = temp / "raw-disk-link.img";
    std::filesystem::create_symlink(rawDisk, rawDiskSymlink);
    assert(!inspectVirtualDiskImage(rawDiskSymlink.string()).success);
    assert(flattenVirtualDiskImage(overlayDisk.string(), "qcow2", flatDisk.string()).success);
    assert(std::filesystem::exists(flatDisk));
    const auto imageInfo = inspectVirtualDiskImage(overlayDisk.string());
    assert(imageInfo.success && imageInfo.message.find("\"virtual-size\"") != std::string::npos);
    std::ifstream qemuImgArgsInput(qemuImgArgsLog);
    const std::string qemuImgArgs((std::istreambuf_iterator<char>(qemuImgArgsInput)), std::istreambuf_iterator<char>());
    assert(qemuImgArgs.find("\"-F\", \"raw\"") != std::string::npos);
    assert(qemuImgArgs.find("\"resize\"") != std::string::npos);
    assert(qemuImgArgs.find("\"convert\"") != std::string::npos);
    assert(qemuImgArgs.find("\"--backing-chain\"") != std::string::npos);

    auto lifecycle = createLinuxKvmBackend();
    VmConfig live;
    live.name = "lifecycle-test";
    live.bootImagePath = fakeIso.string();
    live.diskImagePath = fakeDisk.string();
    live.diskImageFormat = "raw";
    live.cloudInitSeedPath = fakeSeed.string();
    live.sshHostForwardPort = 2222;
    live.monitorSocketPath = monitor.string();
    live.serialPtyPathFile = ptyMetadata.string();
    live.qemuLogPath = qemuLog.string();
    auto launched = lifecycle->start(live);
    assert(launched.success);
    assert(lifecycle->state() == RuntimeState::Running);
    assert(std::filesystem::exists(monitor));
    std::ifstream capturedArgs(argsLog);
    const std::string qemuArgs((std::istreambuf_iterator<char>(capturedArgs)), std::istreambuf_iterator<char>());
    assert(qemuArgs.find("hostfwd=tcp:127.0.0.1:2222-:22") != std::string::npos);
    assert(qemuArgs.find(fakeSeed.string()) != std::string::npos);
    assert(qemuArgs.find("format=raw,if=virtio") != std::string::npos);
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
    ::unsetenv("NEXA_FAKE_QEMU_ARGS_LOG");
    ::unsetenv("NEXA_QEMU_IMG");
    ::unsetenv("NEXA_FAKE_QEMU_IMG_ARGS_LOG");
    std::error_code cleanup;
    std::filesystem::remove_all(temp, cleanup);
    std::cout<<"Hypervisor backend validation and lifecycle tests passed\n";
#endif
}
