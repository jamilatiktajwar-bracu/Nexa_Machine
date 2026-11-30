#include "nexa/c_api.h"
#include "nexa/disk_scheduler.hpp"
#include "nexa/session_manager.hpp"
#include "nexa/virtual_disk.hpp"
#include "nexa/snapshot_journal.hpp"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <cstdlib>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <sstream>
#include <string>
#include <vector>
using DiskRequest=nexa::GuestDiskRequest;
struct NexaContext {std::recursive_mutex apiMutex;std::recursive_mutex snapshotMutex;nexa::GuestDiskQueue diskQueue;std::map<uint64_t,DiskRequest> diskRequests;std::deque<uint64_t> diskRequestOrder;nexa::SessionManager sessions;std::map<uint64_t,std::string> ids;std::map<uint64_t,std::map<uint32_t,std::unique_ptr<nexa::VirtualDisk>>> disks;std::map<uint64_t,std::map<uint32_t,std::string>> diskPaths;uint64_t next{1};std::string error;NexaRecoveryReport recoveryReport{};};
namespace {
#ifdef NEXA_ENABLE_TEST_HOOKS
int snapshotRestoreFailpoint = 0;
int snapshotSaveFailpoint = 0;
#endif

#ifdef NEXA_ENABLE_TEST_HOOKS
[[noreturn]] void terminateSnapshotProcess(unsigned int exitCode) noexcept {
#ifdef _WIN32
    // ExitProcess bypasses C/C++ exit handlers and returns the exact status
    // code while terminating immediately at the Win32 process boundary.
    ::ExitProcess(static_cast<UINT>(exitCode));
#else
    std::_Exit(static_cast<int>(exitCode));
#endif
    std::abort();
}
#endif
constexpr size_t MaxDiskRequestHistory = 4096;
void rememberDiskRequest(NexaContext* c, const DiskRequest& request) {
    auto [it, inserted] = c->diskRequests.emplace(request.requestId, request);
    if (!inserted) {
        it->second = request;
        return;
    }
    c->diskRequestOrder.push_back(request.requestId);
    while (c->diskRequestOrder.size() > MaxDiskRequestHistory) {
        const auto oldest = c->diskRequestOrder.front();
        c->diskRequestOrder.pop_front();
        auto entry = c->diskRequests.find(oldest);
        if (entry != c->diskRequests.end() && entry->second.status == 0)
            c->diskRequestOrder.push_back(oldest);
        else if (entry != c->diskRequests.end())
            c->diskRequests.erase(entry);
    }
}
template<class F>int guard(NexaContext*c,F&&fn){if(!c)return -1;std::lock_guard<std::recursive_mutex> apiLock(c->apiMutex);try{fn();c->error.clear();return 0;}catch(const std::exception&e){c->error=e.what();return -1;}catch(...){c->error="Unknown Nexa error";return -1;}}
std::string session(NexaContext*c,uint64_t id){auto it=c->ids.find(id);if(it==c->ids.end())throw std::out_of_range("Unknown C API session handle");return it->second;}
uint64_t checksumFile(const std::filesystem::path& path){std::ifstream in(path,std::ios::binary);if(!in)throw std::runtime_error("Cannot open snapshot file for checksum: "+path.string());uint64_t hash=14695981039346656037ull;char buffer[8192];while(in){in.read(buffer,sizeof(buffer));for(std::streamsize i=0;i<in.gcount();++i){hash^=static_cast<unsigned char>(buffer[i]);hash*=1099511628211ull;}}if(!in.eof())throw std::runtime_error("Snapshot checksum read failed");return hash;}
struct SnapshotDiskRecord {
    std::filesystem::path file;
    std::uintmax_t size{};
    std::uint64_t checksum{};
};
struct SnapshotBundleRecord {
    unsigned version{};
    std::filesystem::path vmFile;
    std::uintmax_t vmSize{};
    std::uint64_t vmChecksum{};
    std::map<std::uint32_t, SnapshotDiskRecord> disks;
};

std::filesystem::path resolveGenerationPayload(const std::filesystem::path& directory,
                                               const std::string& relativeText) {
    const std::filesystem::path relative(relativeText);
    if (relative.empty() || relative.is_absolute() || relative.has_root_path() ||
        relative.lexically_normal() != relative)
        throw std::runtime_error("Snapshot manifest contains an unsafe payload path");
    auto component = relative.begin();
    if (component == relative.end() || *component != "generations")
        throw std::runtime_error("Snapshot payload is outside the generations directory");
    ++component;
    if (component == relative.end() || !component->string().starts_with("gen-"))
        throw std::runtime_error("Snapshot generation identifier is invalid");
    ++component;
    if (component == relative.end()) throw std::runtime_error("Snapshot payload filename is missing");
    ++component;
    if (component != relative.end()) throw std::runtime_error("Snapshot payload path has unexpected components");

    const auto canonicalRoot = std::filesystem::weakly_canonical(directory);
    const auto resolved = std::filesystem::weakly_canonical(directory / relative);
    const auto beneathRoot = resolved.lexically_relative(canonicalRoot);
    if (beneathRoot.empty() || beneathRoot.is_absolute() ||
        *beneathRoot.begin() == "..")
        throw std::runtime_error("Snapshot payload resolves outside its bundle directory");
    return resolved;
}

SnapshotBundleRecord readSnapshotBundleManifest(const std::filesystem::path& directory,
                                                const std::filesystem::path& legacyVmPath) {
    std::ifstream manifest(directory / "manifest.txt");
    std::string magic, kind;
    SnapshotBundleRecord result;
    manifest >> magic >> result.version;
    if (!manifest || magic != "NEXA_BUNDLE" ||
        (result.version != 1 && result.version != 2))
        throw std::runtime_error("Invalid snapshot manifest header");

    manifest >> kind;
    if (!manifest || kind != "VM") throw std::runtime_error("Invalid VM snapshot manifest record");
    if (result.version == 1) {
        manifest >> result.vmSize >> result.vmChecksum;
        result.vmFile = legacyVmPath;
    } else {
        std::string vmRelative;
        manifest >> std::quoted(vmRelative) >> result.vmSize >> result.vmChecksum;
        if (manifest) result.vmFile = resolveGenerationPayload(directory, vmRelative);
    }
    if (!manifest) throw std::runtime_error("Invalid VM snapshot manifest record");

    while (manifest >> kind) {
        if (kind != "DISK") throw std::runtime_error("Unknown snapshot manifest record");
        std::uint32_t device = 0;
        SnapshotDiskRecord entry;
        manifest >> device;
        if (result.version == 1) {
            manifest >> entry.size >> entry.checksum;
            entry.file = directory / (std::string("device-") + std::to_string(device) + ".disk");
        } else {
            std::string diskRelative;
            manifest >> std::quoted(diskRelative) >> entry.size >> entry.checksum;
            if (manifest) entry.file = resolveGenerationPayload(directory, diskRelative);
        }
        if (!manifest || result.disks.contains(device))
            throw std::runtime_error("Invalid or duplicate disk manifest entry");
        result.disks.emplace(device, std::move(entry));
    }
    if (manifest.bad()) throw std::runtime_error("Failed reading snapshot manifest");
    return result;
}

std::string createSnapshotGenerationId() {
    static std::atomic<std::uint64_t> sequence{0};
    const auto ticks = std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    std::ostringstream value;
    value << "gen-" << std::setw(20) << std::setfill('0') << ticks
          << "-" << sequence.fetch_add(1, std::memory_order_relaxed);
    return value.str();
}

void pruneSnapshotGenerations(const std::filesystem::path& directory,
                              const std::filesystem::path& activeGeneration,
                              const std::filesystem::path& previousCommittedGeneration) noexcept {
    try {
        const auto root = directory / "generations";
        std::error_code rootError;
        if (!std::filesystem::exists(root, rootError) || rootError) return;

        // Generation directories are direct children of this root and carry
        // unique IDs. Compare IDs rather than full paths: Windows may expose
        // the same directory via a long path and an 8.3 alias, while macOS
        // may resolve /var through /private/var.
        const auto activeId = activeGeneration.filename();
        const auto previousId = previousCommittedGeneration.empty()
            ? std::filesystem::path{}
            : previousCommittedGeneration.filename();

        std::vector<std::filesystem::path> obsoleteGenerations;
        {
            // Keep enumeration and deletion separate. On Windows, removing a
            // directory while its parent FindFirstFile iterator is still open
            // can produce runner-specific filesystem failures.
            for (const auto& entry : std::filesystem::directory_iterator(root)) {
                std::error_code statusError;
                const auto status = entry.symlink_status(statusError);
                if (statusError || !std::filesystem::is_directory(status))
                    continue;

                const auto name = entry.path().filename();
                if (!name.string().starts_with("gen-"))
                    continue;
                if (name == activeId || (!previousId.empty() && name == previousId))
                    continue;
                obsoleteGenerations.push_back(entry.path());
            }
        }

        for (const auto& candidate : obsoleteGenerations) {
            std::error_code removeError;
            std::filesystem::remove_all(candidate, removeError);
        }
        nexa::snapshot::syncDirectory(root);
    } catch (...) {
        // Pruning is best-effort and happens only after the new manifest commits.
    }
}
NexaSessionState state(nexa::SessionState s){switch(s){case nexa::SessionState::Ready:return NEXA_READY;case nexa::SessionState::Running:return NEXA_RUNNING;case nexa::SessionState::Paused:return NEXA_PAUSED;case nexa::SessionState::Stopped:return NEXA_STOPPED;case nexa::SessionState::Halted:return NEXA_HALTED;case nexa::SessionState::Faulted:return NEXA_FAULTED;}return NEXA_FAULTED;}
void ensureSnapshotSessionNotRunning(NexaContext* context, const std::string& key) {
    if (context->sessions.info(key).state == nexa::SessionState::Running)
        throw std::logic_error("Pause the VM session before snapshot restore or recovery");
}
}
extern "C" {
NexaContext*nexa_context_create(void){try{return new NexaContext;}catch(...){return nullptr;}}
void nexa_context_destroy(NexaContext*c){delete c;}
const char*nexa_last_error(NexaContext*c){return c?c->error.c_str():"Invalid context";}
int nexa_session_create(NexaContext*c,const char*name,size_t ram,uint64_t*out){return guard(c,[&]{if(!out)throw std::invalid_argument("Output handle pointer is null");auto id=c->sessions.create(name?name:"Nexa session",ram);auto handle=c->next++;c->ids.emplace(handle,std::move(id));*out=handle;});}
int nexa_session_create_recovering(NexaContext*c,const char*name,size_t ram,const char*vmPath,const char*diskDirectory,uint64_t*outId){if(!outId)return -1;const int created=nexa_session_create(c,name,ram,outId);if(created!=0)return created;const int recovered=nexa_snapshot_recover_bundle(c,*outId,vmPath,diskDirectory);if(recovered!=0){nexa_session_remove(c,*outId);*outId=0;return recovered;}return 0;}
int nexa_session_remove(NexaContext*c,uint64_t id){return guard(c,[&]{auto key=session(c,id);auto diskIt=c->disks.find(id);if(diskIt!=c->disks.end())for(auto&[device,disk]:diskIt->second)disk->flush();c->diskQueue.clearSession(id);for(auto&[requestId,request]:c->diskRequests){if(request.session==id&&request.status==0){request.status=-1;request.error="Session removed before queued disk request completed";}}if(!c->sessions.remove(key))throw std::runtime_error("Session removal failed");c->ids.erase(id);c->disks.erase(id);c->diskPaths.erase(id);});}
int nexa_session_load_assembly(NexaContext*c,uint64_t id,const char*src){return guard(c,[&]{if(!src)throw std::invalid_argument("Assembly source is null");c->sessions.loadAssembly(session(c,id),src);});}
int nexa_session_start(NexaContext*c,uint64_t id){return guard(c,[&]{c->sessions.start(session(c,id));});}
int nexa_session_pause(NexaContext*c,uint64_t id){return guard(c,[&]{c->sessions.pause(session(c,id));});}
int nexa_session_resume(NexaContext*c,uint64_t id){return guard(c,[&]{c->sessions.resume(session(c,id));});}
int nexa_session_stop(NexaContext*c,uint64_t id){return guard(c,[&]{c->sessions.stop(session(c,id));});}
int nexa_session_reset(NexaContext*c,uint64_t id){return guard(c,[&]{c->sessions.reset(session(c,id));});}
int nexa_session_step(NexaContext*c,uint64_t id,int*alive){return guard(c,[&]{if(!alive)throw std::invalid_argument("Alive output pointer is null");*alive=c->sessions.step(session(c,id))?1:0;});}
int nexa_session_run(NexaContext*c,uint64_t id,size_t budget,NexaSessionState*out){return guard(c,[&]{auto result=c->sessions.run(session(c,id),budget);if(out)*out=state(result);});}
int nexa_session_list(NexaContext*c,NexaSessionInfo*out,size_t capacity,size_t*outCount){return guard(c,[&]{if(!outCount)throw std::invalid_argument("Session count output pointer is null");auto items=c->sessions.list();*outCount=items.size();if(!out&&capacity!=0)throw std::invalid_argument("Session output array is null");if(!out&&capacity==0)return;if(capacity<items.size())throw std::length_error("Session output capacity is too small; query required count first");size_t i=0;for(const auto&s:items){auto&v=out[i++];std::memset(&v,0,sizeof(v));for(const auto&[handle,key]:c->ids){if(key==s.id){v.id=handle;break;}}std::strncpy(v.name,s.name.c_str(),sizeof(v.name)-1);v.state=state(s.state);v.pc=s.pc;v.instructions=s.instructions;v.ram_bytes=s.ramBytes;v.halted=s.halted?1:0;}});}
int nexa_cpu_state_get(NexaContext*c,uint64_t id,NexaCpuState*out){return guard(c,[&]{if(!out)throw std::invalid_argument("CPU state output pointer is null");auto&vm=c->sessions.machine(session(c,id));out->pc=static_cast<uint16_t>(vm.programCounter());out->accumulator=vm.accumulator();out->second_register=vm.secondRegister();out->instructions=vm.instructionsExecuted();out->stack_depth=vm.stackDepth();out->halted=vm.halted()?1:0;});}
int nexa_session_info(NexaContext*c,uint64_t id,NexaSessionInfo*out){return guard(c,[&]{if(!out)throw std::invalid_argument("Info output pointer is null");auto s=c->sessions.info(session(c,id));std::memset(out,0,sizeof(*out));out->id=id;std::strncpy(out->name,s.name.c_str(),sizeof(out->name)-1);out->state=state(s.state);out->pc=s.pc;out->instructions=s.instructions;out->ram_bytes=s.ramBytes;out->halted=s.halted?1:0;});}
int nexa_memory_read(NexaContext*c,uint64_t id,uint16_t a,uint8_t*out){return guard(c,[&]{if(!out)throw std::invalid_argument("Memory output pointer is null");*out=c->sessions.machine(session(c,id)).readMemory(a);});}
int nexa_memory_write(NexaContext*c,uint64_t id,uint16_t a,uint8_t v){return guard(c,[&]{c->sessions.machine(session(c,id)).writeMemory(a,v);});}
int nexa_keyboard_input(NexaContext*c,uint64_t id,const char*text){return guard(c,[&]{if(!text)throw std::invalid_argument("Keyboard text is null");c->sessions.machine(session(c,id)).queueKeyboardInput(text);});}
int nexa_console_read(NexaContext*c,uint64_t id,char*out,size_t capacity,size_t*required){return guard(c,[&]{if(!required)throw std::invalid_argument("Console required-size pointer is null");const auto&text=c->sessions.machine(session(c,id)).deviceOutput();*required=text.size()+1;if(!out&&capacity==0)return;if(!out||capacity<*required)throw std::length_error("Console output buffer is too small");std::memcpy(out,text.c_str(),*required);});}
int nexa_breakpoint_set(NexaContext*c,uint64_t id,size_t a){return guard(c,[&]{c->sessions.machine(session(c,id)).setBreakpoint(a);});}
int nexa_breakpoint_clear(NexaContext*c,uint64_t id,size_t a){return guard(c,[&]{c->sessions.machine(session(c,id)).clearBreakpoint(a);});}
int nexa_interrupt_vector_set(NexaContext*c,uint64_t id,uint8_t vector,uint16_t address){return guard(c,[&]{c->sessions.machine(session(c,id)).setInterruptVector(vector,address);});}
int nexa_framebuffer_get(NexaContext*c,uint64_t id,size_t x,size_t y,int*out){return guard(c,[&]{if(!out)throw std::invalid_argument("Pixel output pointer is null");if(x>=nexa::VM::ScreenWidth||y>=nexa::VM::ScreenHeight)throw std::out_of_range("Pixel outside framebuffer");*out=c->sessions.machine(session(c,id)).pixel(x,y)?1:0;});}
int nexa_framebuffer_draw(NexaContext*c,uint64_t id,size_t x,size_t y,int white){return guard(c,[&]{if(x>=nexa::VM::ScreenWidth||y>=nexa::VM::ScreenHeight)throw std::out_of_range("Pixel outside framebuffer");c->sessions.machine(session(c,id)).drawPixel(x,y,white!=0);});}
int nexa_snapshot_save(NexaContext*c,uint64_t id,const char*path){return guard(c,[&]{if(!path)throw std::invalid_argument("Snapshot path is null");c->sessions.saveSnapshot(session(c,id),path);});}
int nexa_snapshot_load(NexaContext*c,uint64_t id,const char*path){return guard(c,[&]{if(!path)throw std::invalid_argument("Snapshot path is null");c->sessions.loadSnapshot(session(c,id),path);});}
int nexa_disk_attach_device(NexaContext*c,uint64_t id,uint32_t device,const char*path,size_t capacity){return guard(c,[&]{(void)session(c,id);if(!path||!*path)throw std::invalid_argument("Disk path is empty");if(capacity<512||capacity%512!=0)throw std::invalid_argument("Disk capacity must be a positive multiple of 512 bytes");auto&devices=c->disks[id];if(devices.contains(device))throw std::runtime_error("Block device ID is already attached");nexa::snapshot::recover(std::filesystem::path(std::string(path)+".nexa-journal"));auto disk=std::make_unique<nexa::VirtualDisk>(path,capacity);disk->load();devices.emplace(device,std::move(disk));c->diskPaths[id][device]=path;if(device==0){auto&vm=c->sessions.machine(session(c,id));vm.setBlockDeviceHandler([c,id,&vm](bool write,uint8_t sector){if(vm.ramSize()<512)throw std::runtime_error("Guest block I/O requires at least 512 bytes of RAM");auto di=c->disks.find(id);if(di==c->disks.end()||!di->second.contains(0))throw std::runtime_error("Default guest block device is detached");auto&d=*di->second.at(0);if(static_cast<size_t>(sector)>=d.size()/512)throw std::out_of_range("Guest disk sector outside image");if(write){std::vector<uint8_t>data(512);for(size_t i=0;i<data.size();++i)data[i]=vm.readMemory(static_cast<uint16_t>(i));d.write(static_cast<size_t>(sector)*512,data);}else{auto data=d.read(static_cast<size_t>(sector)*512,512);for(size_t i=0;i<data.size();++i)vm.writeMemory(static_cast<uint16_t>(i),data[i]);}});}});}
int nexa_disk_attach(NexaContext*c,uint64_t id,const char*path,size_t capacity){return nexa_disk_attach_device(c,id,0,path,capacity);}
int nexa_disk_detach(NexaContext*c,uint64_t id,uint32_t device,int flush){return guard(c,[&]{(void)session(c,id);auto si=c->disks.find(id);if(si==c->disks.end()||!si->second.contains(device))throw std::out_of_range("Block device is not attached");if(c->diskQueue.hasDevice(id,device))throw std::runtime_error("Cannot detach device with pending guest disk requests");if(flush)si->second.at(device)->flush();si->second.erase(device);if(si->second.empty())c->disks.erase(si);auto pi=c->diskPaths.find(id);if(pi!=c->diskPaths.end()){pi->second.erase(device);if(pi->second.empty())c->diskPaths.erase(pi);}if(device==0)c->sessions.machine(session(c,id)).setBlockDeviceHandler({});});}
int nexa_disk_device_count(NexaContext*c,uint64_t id,size_t*out){return guard(c,[&]{if(!out)throw std::invalid_argument("Device count output pointer is null");(void)session(c,id);auto it=c->disks.find(id);*out=it==c->disks.end()?0:it->second.size();});}
int nexa_disk_sector_count(NexaContext*c,uint64_t id,size_t*out){return nexa_disk_sector_count_device(c,id,0,out);}
int nexa_disk_sector_count_device(NexaContext*c,uint64_t id,uint32_t device,size_t*out){return guard(c,[&]{if(!out)throw std::invalid_argument("Sector count output pointer is null");auto si=c->disks.find(id);if(si==c->disks.end()||!si->second.contains(device))throw std::out_of_range("No such disk attached");*out=si->second.at(device)->size()/512;});}
int nexa_disk_read_sector_device(NexaContext*c,uint64_t id,uint32_t device,size_t sector,uint8_t*out){return guard(c,[&]{if(!out)throw std::invalid_argument("Sector output buffer is null");auto si=c->disks.find(id);if(si==c->disks.end()||!si->second.contains(device))throw std::out_of_range("No such disk attached");auto&d=*si->second.at(device);if(sector>=d.size()/512)throw std::out_of_range("Disk sector outside image");auto data=d.read(sector*512,512);std::memcpy(out,data.data(),512);});}
int nexa_disk_read_sector(NexaContext*c,uint64_t id,size_t sector,uint8_t*out){return nexa_disk_read_sector_device(c,id,0,sector,out);}
int nexa_disk_write_sector_device(NexaContext*c,uint64_t id,uint32_t device,size_t sector,const uint8_t*data){return guard(c,[&]{if(!data)throw std::invalid_argument("Sector input buffer is null");auto si=c->disks.find(id);if(si==c->disks.end()||!si->second.contains(device))throw std::out_of_range("No such disk attached");auto&d=*si->second.at(device);if(sector>=d.size()/512)throw std::out_of_range("Disk sector outside image");d.write(sector*512,std::vector<uint8_t>(data,data+512));});}
int nexa_disk_write_sector(NexaContext*c,uint64_t id,size_t sector,const uint8_t*data){return nexa_disk_write_sector_device(c,id,0,sector,data);}
int nexa_disk_read_to_guest(NexaContext*c,uint64_t id,uint32_t device,size_t sector,uint16_t address){return guard(c,[&]{auto&vm=c->sessions.machine(session(c,id));if(static_cast<size_t>(address)+512>vm.ramSize())throw std::out_of_range("Guest sector buffer exceeds RAM");auto si=c->disks.find(id);if(si==c->disks.end()||!si->second.contains(device))throw std::out_of_range("No such disk attached");auto&d=*si->second.at(device);if(sector>=d.size()/512)throw std::out_of_range("Disk sector outside image");auto data=d.read(sector*512,512);for(size_t i=0;i<512;++i)vm.writeMemory(static_cast<uint16_t>(address+i),data[i]);});}
int nexa_disk_write_from_guest(NexaContext*c,uint64_t id,uint32_t device,size_t sector,uint16_t address){return guard(c,[&]{auto&vm=c->sessions.machine(session(c,id));if(static_cast<size_t>(address)+512>vm.ramSize())throw std::out_of_range("Guest sector buffer exceeds RAM");auto si=c->disks.find(id);if(si==c->disks.end()||!si->second.contains(device))throw std::out_of_range("No such disk attached");auto&d=*si->second.at(device);if(sector>=d.size()/512)throw std::out_of_range("Disk sector outside image");std::vector<uint8_t>data(512);for(size_t i=0;i<512;++i)data[i]=vm.readMemory(static_cast<uint16_t>(address+i));d.write(sector*512,data);});}
int nexa_disk_flush_device(NexaContext*c,uint64_t id,uint32_t device){return guard(c,[&]{auto si=c->disks.find(id);if(si==c->disks.end()||!si->second.contains(device))throw std::out_of_range("No such disk attached");si->second.at(device)->flush();});}
int nexa_disk_flush(NexaContext*c,uint64_t id){return nexa_disk_flush_device(c,id,0);}int nexa_disk_submit_guest(NexaContext*c,uint64_t id,uint16_t descriptor,uint8_t vector,uint64_t*outRequest){return guard(c,[&]{if(!outRequest)throw std::invalid_argument("Request ID output pointer is null");auto&vm=c->sessions.machine(session(c,id));auto request=c->diskQueue.submit(vm,id,descriptor,vector);rememberDiskRequest(c,request);*outRequest=request.requestId;});}
int nexa_disk_process_one(NexaContext*c,uint64_t*outRequest){return guard(c,[&]{auto pending=c->diskQueue.pop();if(!pending)throw std::runtime_error("Disk request queue is empty");auto r=*pending;try{auto&vm=c->sessions.machine(session(c,r.session));auto si=c->disks.find(r.session);if(si==c->disks.end()||!si->second.contains(r.device))throw std::out_of_range("Disk device detached before request completion");auto&disk=*si->second.at(r.device);if(r.sector>=disk.size()/512)throw std::out_of_range("Disk request sector outside image");if(r.write){std::vector<uint8_t>data(512);for(size_t i=0;i<512;++i)data[i]=vm.readMemory(static_cast<uint16_t>(r.buffer+i));disk.write(static_cast<size_t>(r.sector)*512,data);}else{auto data=disk.read(static_cast<size_t>(r.sector)*512,512);for(size_t i=0;i<512;++i)vm.writeMemory(static_cast<uint16_t>(r.buffer+i),data[i]);}r.status=1;vm.triggerInterrupt(r.interruptVector);}catch(const std::exception&e){r.status=-1;r.error=e.what();}rememberDiskRequest(c,r);if(outRequest)*outRequest=r.requestId;});}
int nexa_disk_cancel_request(NexaContext*c,uint64_t request){return guard(c,[&]{auto it=c->diskRequests.find(request);if(it==c->diskRequests.end())throw std::out_of_range("Unknown disk request ID");if(it->second.status!=0)throw std::runtime_error("Disk request is no longer pending");if(!c->diskQueue.cancel(request))throw std::runtime_error("Disk request is already being processed");it->second.status=-2;it->second.error="Cancelled by host";});}
int nexa_disk_request_status(NexaContext*c,uint64_t request,int*outStatus){return guard(c,[&]{if(!outStatus)throw std::invalid_argument("Request status output pointer is null");auto it=c->diskRequests.find(request);if(it==c->diskRequests.end())throw std::out_of_range("Unknown disk request ID");*outStatus=it->second.status;});}
int nexa_disk_request_error(NexaContext*c,uint64_t request,char*out,size_t capacity){return guard(c,[&]{auto it=c->diskRequests.find(request);if(it==c->diskRequests.end())throw std::out_of_range("Unknown disk request ID");if(!out||capacity==0)throw std::invalid_argument("Error output buffer is empty");std::strncpy(out,it->second.error.c_str(),capacity-1);out[capacity-1]='\0';});}


#ifdef NEXA_ENABLE_TEST_HOOKS
void nexa_snapshot_test_set_failpoint(int failpoint){snapshotRestoreFailpoint=failpoint;}
void nexa_snapshot_test_set_save_failpoint(int failpoint){snapshotSaveFailpoint=failpoint;}
#endif

int nexa_snapshot_save_bundle(NexaContext*c,uint64_t id,const char*vmPath,const char*diskDirectory){
return guard(c,[&]{
    std::lock_guard<std::recursive_mutex> snapshotLock(c->snapshotMutex);
    if(!vmPath||!*vmPath||!diskDirectory||!*diskDirectory)
        throw std::invalid_argument("Snapshot paths must not be empty");
    auto key=session(c,id);
    auto&vm=c->sessions.machine(key);
    auto pi=c->diskPaths.find(id);
    if(pi!=c->diskPaths.end())
        for(const auto&[device,path]:pi->second) c->disks.at(id).at(device)->flush();

    const auto dir=std::filesystem::path(diskDirectory);
    std::filesystem::create_directories(dir);
    const auto vmFile=std::filesystem::path(vmPath);
    // Remember the generation currently selected by the manifest. Failed
    // saves can leave newer orphan directories, so timestamps are not a
    // reliable way to identify the previous committed recovery point.
    std::filesystem::path previousCommittedGeneration;
    if (std::filesystem::exists(dir/"manifest.txt")) {
        try {
            const auto previous = readSnapshotBundleManifest(dir, vmFile);
            if (previous.version == 2)
                previousCommittedGeneration = previous.vmFile.parent_path();
        } catch (...) {
            // A new complete generation may repair an unreadable old manifest.
        }
    }
    const auto generations=dir/"generations";
    std::filesystem::create_directories(generations);
    nexa::snapshot::syncDirectory(dir);
    const auto generationId=createSnapshotGenerationId();
    const auto generationDir=generations/generationId;
    if(!std::filesystem::create_directory(generationDir))
        throw std::runtime_error("Cannot create unique snapshot generation directory");
    nexa::snapshot::syncDirectory(generations);

    const auto vmRelative=std::filesystem::path("generations")/generationId/"session.vm";
    const auto vmPayloadFile=dir/vmRelative;
    const auto tempVm=std::filesystem::path(vmPayloadFile.string()+".tmp");
    vm.saveState(tempVm.string());
    nexa::snapshot::syncFile(tempVm);
    nexa::snapshot::publishFileAtomically(tempVm,vmPayloadFile);

    struct PendingDisk {
        std::filesystem::path relative;
        std::filesystem::path file;
    };
    std::map<std::uint32_t,PendingDisk> diskFiles;
    if(pi!=c->diskPaths.end()) {
        for(const auto&[device,path]:pi->second) {
            const auto relative=std::filesystem::path("generations")/generationId/
                (std::string("device-")+std::to_string(device)+".disk");
            const auto target=dir/relative;
            const auto temp=std::filesystem::path(target.string()+".tmp");
            std::filesystem::copy_file(path,temp,std::filesystem::copy_options::overwrite_existing);
            nexa::snapshot::syncFile(temp);
            nexa::snapshot::publishFileAtomically(temp,target);
            diskFiles.emplace(device,PendingDisk{relative,target});
        }
    }
    nexa::snapshot::syncDirectory(generationDir);

#ifdef NEXA_ENABLE_TEST_HOOKS
    if(snapshotSaveFailpoint==1)
        throw std::runtime_error("Injected snapshot save failure before manifest publication");
#endif

    const auto manifestTemp=dir/(std::string("manifest.txt.tmp.")+generationId);
    std::ofstream manifest(manifestTemp,std::ios::trunc);
    if(!manifest) throw std::runtime_error("Cannot create snapshot manifest");
    manifest<<"NEXA_BUNDLE 2\nVM "<<std::quoted(vmRelative.generic_string())<<" "
            <<std::filesystem::file_size(vmPayloadFile)<<" "<<checksumFile(vmPayloadFile)<<"\n";
    for(const auto&[device,disk]:diskFiles)
        manifest<<"DISK "<<device<<" "<<std::quoted(disk.relative.generic_string())<<" "
                <<std::filesystem::file_size(disk.file)<<" "<<checksumFile(disk.file)<<"\n";
    manifest.flush();
    if(!manifest) throw std::runtime_error("Failed writing snapshot manifest");
    manifest.close();
    if(!manifest) throw std::runtime_error("Failed closing snapshot manifest");
    nexa::snapshot::syncFile(manifestTemp);

#ifdef NEXA_ENABLE_TEST_HOOKS
    if(snapshotSaveFailpoint==2)
        throw std::runtime_error("Injected snapshot save failure after staging manifest");
#endif

    // The manifest rename is the single commit point. Before it, the old
    // manifest still references its immutable generation; after it, every
    // referenced payload has already been flushed and published.
    nexa::snapshot::publishFileAtomically(manifestTemp,dir/"manifest.txt");
    nexa::snapshot::syncDirectory(dir);
    pruneSnapshotGenerations(dir,generationDir,previousCommittedGeneration);
});
}
int nexa_snapshot_recover_bundle(NexaContext*c,uint64_t id,const char*vmPath,const char*diskDirectory){
if(!c)return -1;
std::lock_guard<std::recursive_mutex> apiLock(c->apiMutex);
std::memset(&c->recoveryReport,0,sizeof(c->recoveryReport));
c->recoveryReport.attempted=1;
std::string phase="UNKNOWN", affected=vmPath?vmPath:"";
if(diskDirectory&&*diskDirectory){const auto rollback=std::filesystem::path(std::string(diskDirectory)+".rollback");const auto journal=rollback/"transaction.journal";if(std::filesystem::exists(journal)){try{nexa::snapshot::JournalPhase p{};auto entries=nexa::snapshot::readJournal(journal,p);phase=p==nexa::snapshot::JournalPhase::Prepared?"PREPARED":"COMMITTED";if(!entries.empty())affected=entries.front().target.string();}catch(...){phase="CORRUPT";affected=journal.string();}}}
const int result=guard(c,[&]{std::lock_guard<std::recursive_mutex> snapshotLock(c->snapshotMutex);if(!vmPath||!*vmPath||!diskDirectory||!*diskDirectory)throw std::invalid_argument("Recovery paths must not be empty");auto key=session(c,id);ensureSnapshotSessionNotRunning(c,key);auto&vm=c->sessions.machine(key);const auto rollbackDir=std::filesystem::path(std::string(diskDirectory)+".rollback");const auto coordinator=rollbackDir/"transaction.journal";const auto committedMarker=std::filesystem::path(std::string(diskDirectory)+".nexa-committed");if(std::filesystem::exists(committedMarker)){std::ifstream marker(committedMarker);std::string magic;unsigned version=0;marker>>magic>>version;if(!marker||magic!="NEXA_BUNDLE_COMMITTED"||version!=1)throw std::runtime_error("Invalid VM snapshot commit marker");if(std::filesystem::exists(coordinator)){nexa::snapshot::JournalPhase coordinatorPhase{};nexa::snapshot::readJournal(coordinator,coordinatorPhase);if(coordinatorPhase!=nexa::snapshot::JournalPhase::Committed)throw std::runtime_error("VM snapshot commit marker conflicts with a PREPARED disk transaction");nexa::snapshot::recoverCoordinator(coordinator);}const auto committedVm=std::filesystem::exists(std::filesystem::path(diskDirectory)/"manifest.txt")?readSnapshotBundleManifest(diskDirectory,vmPath).vmFile:std::filesystem::path(vmPath);vm.loadState(committedVm.string());c->sessions.adoptRestoredVmState(key);std::filesystem::remove_all(rollbackDir);std::filesystem::remove(committedMarker);nexa::snapshot::syncDirectory(committedMarker.parent_path());return;}if(std::filesystem::exists(coordinator)){nexa::snapshot::JournalPhase phase{};nexa::snapshot::readJournal(coordinator,phase);nexa::snapshot::recoverCoordinator(coordinator);if(phase==nexa::snapshot::JournalPhase::Prepared){const auto rollbackVm=rollbackDir/"current.vm";if(!std::filesystem::exists(rollbackVm))throw std::runtime_error("Interrupted snapshot transaction is missing its VM rollback image");vm.loadState(rollbackVm.string());c->sessions.adoptRestoredVmState(key);}else{const auto committedVm=std::filesystem::exists(std::filesystem::path(diskDirectory)/"manifest.txt")?readSnapshotBundleManifest(diskDirectory,vmPath).vmFile:std::filesystem::path(vmPath);vm.loadState(committedVm.string());c->sessions.adoptRestoredVmState(key);}}else{auto pi=c->diskPaths.find(id);if(pi!=c->diskPaths.end())for(const auto&[device,path]:pi->second){(void)device;nexa::snapshot::recover(std::filesystem::path(path+".nexa-journal"));}}auto di=c->disks.find(id);if(di!=c->disks.end())for(const auto&[device,disk]:di->second){(void)device;disk->load();}if(std::filesystem::exists(rollbackDir))std::filesystem::remove_all(rollbackDir);});
c->recoveryReport.success=result==0?1:0;
std::strncpy(c->recoveryReport.phase,phase.c_str(),sizeof(c->recoveryReport.phase)-1);
std::strncpy(c->recoveryReport.affected_path,affected.c_str(),sizeof(c->recoveryReport.affected_path)-1);
if(result!=0){std::strncpy(c->recoveryReport.reason,c->error.c_str(),sizeof(c->recoveryReport.reason)-1);const std::string action=(phase=="PREPARED"||phase=="CORRUPT")?"Keep disk images unchanged; preserve rollback files and retry recovery after backup/journal repair.":"Verify the VM snapshot and disk manifest, then restore from a known-good snapshot.";std::strncpy(c->recoveryReport.recommended_action,action.c_str(),sizeof(c->recoveryReport.recommended_action)-1);}else{const char* action=phase=="PREPARED"?"Interrupted transaction rolled back; verify workspace before continuing.":"No pending transaction; workspace is ready.";std::strncpy(c->recoveryReport.recommended_action,action,sizeof(c->recoveryReport.recommended_action)-1);}
return result;
}
int nexa_snapshot_recovery_report_get(NexaContext*c,NexaRecoveryReport*out){return guard(c,[&]{if(!out)throw std::invalid_argument("Recovery report output pointer is null");*out=c->recoveryReport;});}
int nexa_snapshot_restore_bundle(NexaContext*c,uint64_t id,const char*vmPath,const char*diskDirectory){
if(!c)return -1;
std::lock_guard<std::recursive_mutex> apiLock(c->apiMutex);
std::memset(&c->recoveryReport,0,sizeof(c->recoveryReport));
const int result=guard(c,[&]{std::lock_guard<std::recursive_mutex> snapshotLock(c->snapshotMutex);if(!vmPath||!*vmPath||!diskDirectory||!*diskDirectory)throw std::invalid_argument("Snapshot paths must not be empty");auto key=session(c,id);ensureSnapshotSessionNotRunning(c,key);if(nexa_snapshot_recover_bundle(c,id,vmPath,diskDirectory)!=0)throw std::runtime_error("Unable to recover pending snapshot transaction before restore: "+std::string(nexa_last_error(c)));const auto dir=std::filesystem::path(diskDirectory);const auto manifest=readSnapshotBundleManifest(dir,vmPath);const auto vmFile=manifest.vmFile;if(!std::filesystem::exists(vmFile)||std::filesystem::file_size(vmFile)!=manifest.vmSize||checksumFile(vmFile)!=manifest.vmChecksum)throw std::runtime_error("VM snapshot size or checksum mismatch");auto pi=c->diskPaths.find(id);const size_t attached=pi==c->diskPaths.end()?0:pi->second.size();if(manifest.disks.size()!=attached)throw std::runtime_error("Snapshot disk set does not match attached devices");if(pi!=c->diskPaths.end())for(const auto&[device,path]:pi->second){auto entry=manifest.disks.find(device);if(entry==manifest.disks.end()||!std::filesystem::exists(entry->second.file)||std::filesystem::file_size(entry->second.file)!=entry->second.size||checksumFile(entry->second.file)!=entry->second.checksum)throw std::runtime_error("Disk snapshot size or checksum mismatch for device "+std::to_string(device));}// Recover pending disk journals before reusing the rollback directory; otherwise an interrupted restore backup could be deleted.
bool recoveredPending=false;if(pi!=c->diskPaths.end())for(const auto&[device,path]:pi->second){(void)device;const auto pending=std::filesystem::path(path+".nexa-journal");if(std::filesystem::exists(pending)){nexa::snapshot::recover(pending);recoveredPending=true;}}if(recoveredPending){auto di=c->disks.find(id);if(di!=c->disks.end())for(const auto&[device,disk]:di->second){(void)device;disk->load();}}
const auto rollbackDir=std::filesystem::path(std::string(diskDirectory)+".rollback");std::filesystem::remove_all(rollbackDir);std::filesystem::create_directories(rollbackDir);const auto rollbackVm=rollbackDir/"current.vm";auto&vm=c->sessions.machine(key);vm.saveState(rollbackVm.string());nexa::snapshot::syncFile(rollbackVm);nexa::snapshot::syncDirectory(rollbackDir);const auto coordinator=rollbackDir/"transaction.journal";std::vector<std::pair<std::filesystem::path,std::pair<std::filesystem::path,std::filesystem::path>>> groupFiles;if(pi!=c->diskPaths.end())for(const auto&[device,path]:pi->second){auto sidecar=std::filesystem::path(path+".nexa-journal");auto backup=rollbackDir/(std::string("device-")+std::to_string(device)+".disk");groupFiles.push_back({sidecar,{path,backup}});}nexa::snapshot::prepareGroup(coordinator,groupFiles);try{if(pi!=c->diskPaths.end()){for(const auto&[device,path]:pi->second){std::filesystem::copy_file(manifest.disks.at(device).file,path,std::filesystem::copy_options::overwrite_existing);nexa::snapshot::syncFile(path);nexa::snapshot::syncDirectory(std::filesystem::path(path).parent_path());}}
#ifdef NEXA_ENABLE_TEST_HOOKS
if(snapshotRestoreFailpoint==1)throw std::runtime_error("Injected snapshot restore failure after disk replacement");if(snapshotRestoreFailpoint==3)terminateSnapshotProcess(83);
#endif
auto di=c->disks.find(id);if(di!=c->disks.end())for(const auto&[device,disk]:di->second)disk->load();vm.loadState(vmFile.string());c->sessions.adoptRestoredVmState(key);
#ifdef NEXA_ENABLE_TEST_HOOKS
if(snapshotRestoreFailpoint==2)throw std::runtime_error("Injected snapshot restore failure after VM load");if(snapshotRestoreFailpoint==4)terminateSnapshotProcess(84);
#endif
}catch(...){
try { nexa::snapshot::recover(coordinator); }
catch (...) {
    // A Windows journal replacement can fail after every backup has already
    // been copied to its target. Only refresh live state when every target
    // matches its independently checksummed rollback image.
    bool rollbackFilesVerified = false;
    try {
        nexa::snapshot::JournalPhase rollbackPhase{};
        const auto rollbackEntries = nexa::snapshot::readJournal(coordinator, rollbackPhase);
        rollbackFilesVerified = rollbackPhase == nexa::snapshot::JournalPhase::Prepared;
        for (const auto& entry : rollbackEntries) {
            if (!std::filesystem::exists(entry.target) ||
                std::filesystem::file_size(entry.target) != entry.size ||
                checksumFile(entry.target) != entry.checksum) {
                rollbackFilesVerified = false;
                break;
            }
        }
    } catch (...) {
        rollbackFilesVerified = false;
    }
    if (rollbackFilesVerified) {
        auto refreshed = c->disks.find(id);
        if (refreshed != c->disks.end())
            for (const auto& [device, disk] : refreshed->second) {
                (void)device;
                disk->load();
            }
        vm.loadState(rollbackVm.string());c->sessions.adoptRestoredVmState(key);
    }
    throw;
}
auto di=c->disks.find(id);if(di!=c->disks.end())for(const auto&[device,disk]:di->second){(void)device;disk->load();}vm.loadState(rollbackVm.string());c->sessions.adoptRestoredVmState(key);throw;}nexa::snapshot::commitGroup(coordinator);const auto committedMarker=std::filesystem::path(std::string(diskDirectory)+".nexa-committed");{std::ofstream marker(committedMarker,std::ios::trunc);if(!marker)throw std::runtime_error("Cannot publish VM snapshot commit marker");marker<<"NEXA_BUNDLE_COMMITTED 1\n";marker.flush();if(!marker)throw std::runtime_error("Cannot write VM snapshot commit marker");}nexa::snapshot::syncFile(committedMarker);nexa::snapshot::syncDirectory(committedMarker.parent_path());std::filesystem::remove_all(rollbackDir);std::filesystem::remove(committedMarker);nexa::snapshot::syncDirectory(committedMarker.parent_path());});
if(result==0){
 c->recoveryReport.attempted=1;
 c->recoveryReport.success=1;
 std::strncpy(c->recoveryReport.phase,"RESTORED",sizeof(c->recoveryReport.phase)-1);
 if(vmPath)std::strncpy(c->recoveryReport.affected_path,vmPath,sizeof(c->recoveryReport.affected_path)-1);
 std::strncpy(c->recoveryReport.recommended_action,"Snapshot validated and restored; verify the session before continuing.",sizeof(c->recoveryReport.recommended_action)-1);
}else if(c->recoveryReport.attempted==0||c->recoveryReport.success!=0){
 c->recoveryReport.attempted=1;
 c->recoveryReport.success=0;
 std::strncpy(c->recoveryReport.phase,"RESTORE_FAILED",sizeof(c->recoveryReport.phase)-1);
 if(vmPath)std::strncpy(c->recoveryReport.affected_path,vmPath,sizeof(c->recoveryReport.affected_path)-1);
 std::strncpy(c->recoveryReport.reason,c->error.c_str(),sizeof(c->recoveryReport.reason)-1);
 std::strncpy(c->recoveryReport.recommended_action,"Restore failed. Preserve the bundle and inspect VM/disk state before retrying.",sizeof(c->recoveryReport.recommended_action)-1);
}
return result;
}

}
