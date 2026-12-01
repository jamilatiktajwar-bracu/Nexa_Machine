#include "nexa/hypervisor.hpp"
#include <cassert>
#include <iostream>

int main() {
    using namespace nexa::hypervisor;
    auto backend=createLinuxKvmBackend();
    assert(backend);
    const auto caps=backend->capabilities();
#if defined(__linux__)
    assert(caps.kind==BackendKind::LinuxKvm);
#else
    assert(caps.kind==BackendKind::None || caps.kind==BackendKind::LinuxKvm);
#endif
    assert(backend->state()==RuntimeState::Stopped);
    VmConfig bad;
    auto result=backend->start(bad);
    assert(!result.success);
    assert(result.message.find("name")!=std::string::npos);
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
    bad.memoryBytes=512ULL*1024*1024;
    bad.bootImagePath="/path/that/does/not/exist.iso";
    result=backend->start(bad);
    assert(!result.success);
    assert(result.message.find("Boot image")!=std::string::npos);
    assert(backend->state()==RuntimeState::Stopped);
    std::cout<<"Hypervisor backend validation tests passed\n";
}
