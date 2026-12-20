#include "nexa/hypervisor.hpp"
#include <cassert>
#include <iostream>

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
    std::cout<<"Hypervisor backend validation tests passed\n";
#endif
}
