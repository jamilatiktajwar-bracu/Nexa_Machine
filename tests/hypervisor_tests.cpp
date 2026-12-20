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

    // A fake QEMU executable exercises fork/exec, pause, resume and reap paths
    // without requiring a privileged KVM host or a real guest OS.
    const auto temp = std::filesystem::temp_directory_path() / "nexa-hypervisor-lifecycle";
    std::filesystem::create_directories(temp);
    const auto fakeQemu = temp / "fake-qemu";
    const auto fakeIso = temp / "boot.iso";
    { std::ofstream iso(fakeIso); iso << "test"; }
    { std::ofstream script(fakeQemu);
      script << "#!/bin/sh\ntrap 'exit 0' TERM\nwhile :; do sleep 0.1; done\n"; }
    std::filesystem::permissions(fakeQemu,
        std::filesystem::perms::owner_read | std::filesystem::perms::owner_write | std::filesystem::perms::owner_exec);
    ::setenv("NEXA_QEMU_SYSTEM", fakeQemu.c_str(), 1);
    auto lifecycle = createLinuxKvmBackend();
    VmConfig live;
    live.name = "lifecycle-test";
    live.bootImagePath = fakeIso.string();
    auto launched = lifecycle->start(live);
    assert(launched.success);
    assert(lifecycle->state() == RuntimeState::Running);
    assert(lifecycle->pause().success);
    assert(lifecycle->state() == RuntimeState::Paused);
    assert(lifecycle->resume().success);
    assert(lifecycle->state() == RuntimeState::Running);
    assert(lifecycle->stop().success);
    assert(lifecycle->state() == RuntimeState::Stopped);
    ::unsetenv("NEXA_QEMU_SYSTEM");
    std::error_code cleanup;
    std::filesystem::remove_all(temp, cleanup);
    std::cout<<"Hypervisor backend validation and lifecycle tests passed\n";
#endif
}
