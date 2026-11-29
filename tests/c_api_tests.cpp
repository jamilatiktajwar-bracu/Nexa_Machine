#include "nexa/c_api.h"
#include <cassert>
#include <cstring>
#include <iostream>
#include <array>
#include <cstdio>
#include <cstdint>
#include <fstream>
#include <filesystem>
#include <iomanip>
#include <stdexcept>
#include <thread>
int main(){auto*c=nexa_context_create();assert(c);uint64_t id=0;assert(nexa_session_create(c,"ffi-test",1024,&id)==0);assert(nexa_session_load_assembly(c,id,"LOAD A, 12\nHALT\n")==0);assert(nexa_session_start(c,id)==0);NexaSessionState state=NEXA_READY;assert(nexa_session_run(c,id,10,&state)==0&&state==NEXA_HALTED);NexaSessionInfo info{};assert(nexa_session_info(c,id,&info)==0);size_t sessionCount=0;assert(nexa_session_list(c,nullptr,0,&sessionCount)==0&&sessionCount==1);NexaSessionInfo listed{};assert(nexa_session_list(c,&listed,1,&sessionCount)==0&&listed.id==id);assert(nexa_session_list(c,&listed,0,&sessionCount)<0&&sessionCount==1);assert(info.ram_bytes==1024&&info.halted&&info.instructions==2);assert(nexa_session_reset(c,id)==0);assert(nexa_session_load_assembly(c,id,"LOAD A, 65\nOUT A, 1\nHALT\n")==0);assert(nexa_session_start(c,id)==0);assert(nexa_session_run(c,id,10,&state)==0&&state==NEXA_HALTED);size_t consoleBytes=0;assert(nexa_console_read(c,id,nullptr,0,&consoleBytes)==0&&consoleBytes==2);char console[2]{};assert(nexa_console_read(c,id,console,sizeof(console),&consoleBytes)==0&&console[0]=='A');uint8_t val=0;assert(nexa_memory_read(c,id,0,&val)==0);assert(nexa_memory_write(c,id,3,99)==0);assert(nexa_memory_read(c,id,3,&val)==0&&val==99);assert(nexa_keyboard_input(c,id,"hi\n")==0);assert(nexa_breakpoint_set(c,id,0)==0);assert(nexa_breakpoint_clear(c,id,0)==0);int pixel=0;assert(nexa_framebuffer_draw(c,id,4,5,1)==0);assert(nexa_framebuffer_get(c,id,4,5,&pixel)==0&&pixel==1);assert(nexa_framebuffer_draw(c,id,4,5,0)==0);assert(nexa_framebuffer_get(c,id,4,5,&pixel)==0&&pixel==0);auto noDiskBundleA=(std::filesystem::temp_directory_path()/"nexa-c-api-no-disk-bundle-a").string();auto noDiskBundleB=(std::filesystem::temp_directory_path()/"nexa-c-api-no-disk-bundle-b").string();auto noDiskVmA=(std::filesystem::temp_directory_path()/"nexa-c-api-no-disk-a.vm").string();auto noDiskVmB=(std::filesystem::temp_directory_path()/"nexa-c-api-no-disk-b.vm").string();std::filesystem::remove_all(noDiskBundleA);std::filesystem::remove_all(noDiskBundleB);std::remove(noDiskVmA.c_str());std::remove(noDiskVmB.c_str());int concurrentSaveA=-1,concurrentSaveB=-1;std::thread saveA([&]{concurrentSaveA=nexa_snapshot_save_bundle(c,id,noDiskVmA.c_str(),noDiskBundleA.c_str());});std::thread saveB([&]{concurrentSaveB=nexa_snapshot_save_bundle(c,id,noDiskVmB.c_str(),noDiskBundleB.c_str());});saveA.join();saveB.join();if(concurrentSaveA!=0||concurrentSaveB!=0)std::cerr<<"Concurrent no-disk snapshot saves failed: "<<nexa_last_error(c)<<"\\n";assert(concurrentSaveA==0&&concurrentSaveB==0);assert(nexa_snapshot_restore_bundle(c,id,noDiskVmA.c_str(),noDiskBundleA.c_str())==0);NexaSessionInfo restoredNoDiskInfo{};assert(nexa_session_info(c,id,&restoredNoDiskInfo)==0&&restoredNoDiskInfo.state==NEXA_HALTED&&restoredNoDiskInfo.halted);assert(nexa_snapshot_restore_bundle(c,id,noDiskVmB.c_str(),noDiskBundleB.c_str())==0);assert(nexa_session_info(c,id,&restoredNoDiskInfo)==0&&restoredNoDiskInfo.state==NEXA_HALTED&&restoredNoDiskInfo.halted);std::filesystem::remove_all(noDiskBundleA);std::filesystem::remove_all(noDiskBundleB);std::remove(noDiskVmA.c_str());std::remove(noDiskVmB.c_str());auto diskPath=(std::filesystem::temp_directory_path()/"nexa-c-api-test.disk").string();assert(nexa_disk_attach(c,id,diskPath.c_str(),1024)==0);size_t sectors=0;assert(nexa_disk_sector_count(c,id,&sectors)==0&&sectors==2);std::array<uint8_t,512> sector{};sector[0]=0x4e;assert(nexa_disk_write_sector(c,id,1,sector.data())==0);assert(nexa_disk_flush(c,id)==0);sector.fill(0);assert(nexa_disk_read_sector(c,id,1,sector.data())==0&&sector[0]==0x4e);assert(nexa_disk_read_sector(c,id,2,sector.data())<0);auto disk2=(std::filesystem::temp_directory_path()/"nexa-c-api-test-2.disk").string();assert(nexa_disk_attach_device(c,id,7,disk2.c_str(),1536)==0);size_t deviceCount=0;assert(nexa_disk_device_count(c,id,&deviceCount)==0&&deviceCount==2);size_t secondSectors=0;assert(nexa_disk_sector_count_device(c,id,7,&secondSectors)==0&&secondSectors==3);assert(nexa_memory_write(c,id,128,0x6b)==0);assert(nexa_disk_write_from_guest(c,id,7,2,128)==0);assert(nexa_disk_flush_device(c,id,7)==0);assert(nexa_memory_write(c,id,128,0)==0);assert(nexa_disk_read_to_guest(c,id,7,2,128)==0);assert(nexa_memory_read(c,id,128,&val)==0&&val==0x6b);assert(nexa_disk_detach(c,id,7,1)==0);assert(nexa_disk_device_count(c,id,&deviceCount)==0&&deviceCount==1);assert(nexa_disk_sector_count_device(c,id,7,&secondSectors)<0);std::remove(disk2.c_str());assert(nexa_session_remove(c,id)==0);uint64_t guestId=0;assert(nexa_session_create(c,"guest-disk",2048,&guestId)==0);auto guestDiskPath=(std::filesystem::temp_directory_path()/"nexa-guest-disk-test.disk").string();assert(nexa_disk_attach(c,guestId,guestDiskPath.c_str(),1024)==0);assert(nexa_session_load_assembly(c,guestId,"HALT\n")==0);assert(nexa_interrupt_vector_set(c,guestId,9,0)==0);uint8_t desc[11]={1,0,0,0,0,1,0,0,0,0,2};for(size_t i=0;i<11;++i)assert(nexa_memory_write(c,guestId,600+static_cast<uint16_t>(i),desc[i])==0);assert(nexa_memory_write(c,guestId,512,0x7c)==0);uint64_t request=0;assert(nexa_disk_submit_guest(c,guestId,600,9,&request)==0&&request!=0);int requestStatus=-1;assert(nexa_disk_request_status(c,request,&requestStatus)==0&&requestStatus==0);uint64_t completed=0;assert(nexa_disk_process_one(c,&completed)==0&&completed==request);assert(nexa_disk_request_status(c,request,&requestStatus)==0&&requestStatus==1);for(size_t i=0;i<4100;++i){uint64_t transient=0;assert(nexa_disk_submit_guest(c,guestId,600,9,&transient)==0);assert(nexa_disk_process_one(c,nullptr)==0);}assert(nexa_disk_request_status(c,request,&requestStatus)<0);uint64_t cancelledRequest=0;assert(nexa_disk_submit_guest(c,guestId,600,9,&cancelledRequest)==0);assert(nexa_disk_cancel_request(c,cancelledRequest)==0);assert(nexa_disk_request_status(c,cancelledRequest,&requestStatus)==0&&requestStatus==-2);char cancelledError[80]{};assert(nexa_disk_request_error(c,cancelledRequest,cancelledError,sizeof(cancelledError))==0&&std::strstr(cancelledError,"Cancelled")!=nullptr);assert(nexa_disk_flush(c,guestId)==0);sector.fill(0);assert(nexa_disk_read_sector(c,guestId,1,sector.data())==0&&sector[0]==0x7c);auto bundleDir=(std::filesystem::temp_directory_path()/"nexa-snapshot-bundle").string();auto vmSnapshot=(std::filesystem::temp_directory_path()/"nexa-snapshot-bundle.vm").string();std::filesystem::remove_all(bundleDir);std::remove(vmSnapshot.c_str());std::cerr<<"[CAPI] initial bundle save\\n";assert(nexa_snapshot_save_bundle(c,guestId,vmSnapshot.c_str(),bundleDir.c_str())==0);sector.fill(0x33);assert(nexa_disk_write_sector(c,guestId,1,sector.data())==0);assert(nexa_disk_flush(c,guestId)==0);nexa_snapshot_test_set_save_failpoint(1);assert(nexa_snapshot_save_bundle(c,guestId,vmSnapshot.c_str(),bundleDir.c_str())<0);nexa_snapshot_test_set_save_failpoint(0);std::cerr<<"[CAPI] generation-backed restore begin\\n";const int v1RestoreResult=nexa_snapshot_restore_bundle(c,guestId,vmSnapshot.c_str(),bundleDir.c_str());std::cerr<<"[CAPI] generation-backed restore result="<<v1RestoreResult<<" error="<<nexa_last_error(c)<<"\\n";assert(v1RestoreResult==0);std::cerr<<"[CAPI] save failpoint 1 and restore passed\\n";
std::filesystem::path committedGeneration,orphanGeneration;
{
    std::ifstream activeManifest(std::filesystem::path(bundleDir)/"manifest.txt");
    std::string magic,kind,relative;
    unsigned version=0;
    uintmax_t size=0;
    uint64_t hash=0;
    activeManifest>>magic>>version>>kind>>std::quoted(relative)>>size>>hash;
    if(!activeManifest||magic!="NEXA_BUNDLE"||version!=2||kind!="VM") {
        std::cerr<<"active snapshot manifest parse failed: open="<<static_cast<bool>(activeManifest)
                 <<" magic="<<magic<<" version="<<version<<" kind="<<kind
                 <<" relative="<<relative<<"\\n";
        return 21;
    }
    committedGeneration=(std::filesystem::path(bundleDir)/relative).parent_path();
    std::error_code canonicalError;
    const auto committedCanonical=std::filesystem::weakly_canonical(committedGeneration,canonicalError);
    if(canonicalError) {
        std::cerr<<"cannot canonicalize committed generation: "<<canonicalError.message()<<"\\n";
        return 22;
    }
    for(const auto& entry:std::filesystem::directory_iterator(std::filesystem::path(bundleDir)/"generations")) {
        if(!entry.is_directory()) continue;
        canonicalError.clear();
        const auto candidate=std::filesystem::weakly_canonical(entry.path(),canonicalError);
        if(canonicalError) {
            std::cerr<<"cannot canonicalize generation candidate "<<entry.path().string()
                     <<": "<<canonicalError.message()<<"\\n";
            return 23;
        }
        std::cerr<<"snapshot generation candidate="<<candidate.string()
                 <<" active="<<committedCanonical.string()<<"\\n";
        if(candidate!=committedCanonical) orphanGeneration=entry.path();
    }
}
if(!std::filesystem::exists(committedGeneration)||orphanGeneration.empty()||
   !std::filesystem::exists(orphanGeneration)) {
    std::cerr<<"generation retention assertion failed: active="<<committedGeneration.string()
             <<" active_exists="<<std::filesystem::exists(committedGeneration)
             <<" orphan="<<orphanGeneration.string()
             <<" orphan_exists="<<(!orphanGeneration.empty()&&std::filesystem::exists(orphanGeneration))
             <<"\\n";
    return 24;
}
std::cerr<<"[CAPI] generation cleanup save begin\\n";
const int cleanupSaveResult=nexa_snapshot_save_bundle(c,guestId,vmSnapshot.c_str(),bundleDir.c_str());
std::cerr<<"[CAPI] generation cleanup save result="<<cleanupSaveResult<<"\\n";
if(cleanupSaveResult!=0){
    std::cerr<<"snapshot generation cleanup save failed: "<<nexa_last_error(c)<<"\\n";
    return 25;
}
const bool committedStillExists=std::filesystem::exists(committedGeneration);
const bool orphanStillExists=std::filesystem::exists(orphanGeneration);
if(!committedStillExists||orphanStillExists){
    std::cerr<<"snapshot generation prune mismatch: committed="<<committedGeneration.string()
             <<" committed_exists="<<committedStillExists
             <<" orphan="<<orphanGeneration.string()
             <<" orphan_exists="<<orphanStillExists<<"\\n";
    for(const auto& entry:std::filesystem::directory_iterator(std::filesystem::path(bundleDir)/"generations"))
        if(entry.is_directory()) std::cerr<<"remaining generation="<<entry.path().string()<<"\\n";
    return 26;
}
{std::size_t generations=0;for(const auto& entry:std::filesystem::directory_iterator(std::filesystem::path(bundleDir)/"generations"))if(entry.is_directory())++generations;
 if(generations!=2){std::cerr<<"expected two retained generations, found "<<generations<<"\\n";return 27;}}std::cerr<<"[CAPI] generation retention checks complete\\n";
std::cerr<<"[CAPI] failpoint2 disk mutation begin\\n";sector.fill(0x55);assert(nexa_disk_write_sector(c,guestId,1,sector.data())==0);assert(nexa_disk_flush(c,guestId)==0);std::cerr<<"[CAPI] failpoint2 disk mutation complete\\n";
std::cerr<<"[CAPI] save failpoint2 begin\\n";const int saveFailpointTwoResult=nexa_snapshot_save_bundle(c,guestId,vmSnapshot.c_str(),bundleDir.c_str());std::cerr<<"[CAPI] save failpoint2 result="<<saveFailpointTwoResult<<" error="<<nexa_last_error(c)<<"\\n";assert(saveFailpointTwoResult<0);nexa_snapshot_test_set_save_failpoint(0);
{
    std::ifstream manifest(std::filesystem::path(bundleDir)/"manifest.txt");
    std::string magic,kind,vmRelative,diskRelative;
    unsigned version=0;
    uintmax_t vmSize=0,diskSize=0;
    uint64_t vmHash=0,diskHash=0;
    std::uint32_t device=0;
    manifest>>magic>>version>>kind>>std::quoted(vmRelative)>>vmSize>>vmHash;
    assert(manifest&&magic=="NEXA_BUNDLE"&&version==2&&kind=="VM");
    manifest>>kind>>device>>std::quoted(diskRelative)>>diskSize>>diskHash;std::cerr<<"[CAPI] legacy manifest disk parse kind="<<kind<<" device="<<device<<"\\n";
    assert(manifest&&kind=="DISK"&&device==0);
    // Windows cannot replace or delete this manifest while the reader handle is open.
    manifest.close();
    if (manifest.fail()) { std::cerr<<"[CAPI] failed closing legacy manifest input\\n"; return 28; }
    std::cerr<<"[CAPI] legacy manifest input closed before replacement\\n";
    std::cerr<<"[CAPI] v1 compatibility VM copy begin\\n";std::filesystem::copy_file(std::filesystem::path(bundleDir)/vmRelative,vmSnapshot,std::filesystem::copy_options::overwrite_existing);std::cerr<<"[CAPI] v1 compatibility VM copy done\\n";
    std::filesystem::copy_file(std::filesystem::path(bundleDir)/diskRelative,std::filesystem::path(bundleDir)/"device-0.disk",std::filesystem::copy_options::overwrite_existing);std::cerr<<"[CAPI] v1 compatibility disk copy done\\n";
    auto manifestTemp=std::filesystem::path(bundleDir)/"manifest.txt";manifestTemp += ".tmp";
    {std::ofstream legacy(manifestTemp,std::ios::trunc);assert(legacy);legacy<<"NEXA_BUNDLE 1\nVM "<<vmSize<<" "<<vmHash<<"\nDISK "<<device<<" "<<diskSize<<" "<<diskHash<<"\n";legacy.flush();assert(legacy);}
    std::filesystem::remove(std::filesystem::path(bundleDir)/"manifest.txt");
    std::filesystem::rename(manifestTemp,std::filesystem::path(bundleDir)/"manifest.txt");std::cerr<<"[CAPI] v1 manifest published\\n";
}
std::cerr<<"[CAPI] v1 restore after legacy manifest begin\\n";const int restoreV1AfterRewrite=nexa_snapshot_restore_bundle(c,guestId,vmSnapshot.c_str(),bundleDir.c_str());std::cerr<<"[CAPI] v1 restore after legacy manifest result="<<restoreV1AfterRewrite<<" error="<<nexa_last_error(c)<<"\\n";assert(restoreV1AfterRewrite==0);
NexaRecoveryReport restoreReport{};assert(nexa_snapshot_recovery_report_get(c,&restoreReport)==0&&restoreReport.attempted==1&&restoreReport.success==1&&std::strcmp(restoreReport.phase,"RESTORED")==0);std::cerr<<"[CAPI] v1 restore report verified\\n";sector.fill(0);assert(nexa_disk_read_sector(c,guestId,1,sector.data())==0&&sector[0]==0x7c);
/* Inject failures at both restore commit boundaries and verify live state rollback. */
std::cerr<<"[CAPI] rollback state mutation begin\\n";sector.fill(0x44);assert(nexa_disk_write_sector(c,guestId,1,sector.data())==0);assert(nexa_disk_flush(c,guestId)==0);std::cerr<<"[CAPI] rollback state mutation complete\\n";
uint8_t rollbackMemory=0;assert(nexa_memory_read(c,guestId,0,&rollbackMemory)==0);std::cerr<<"[CAPI] rollback memory captured\\n";
std::cerr<<"[CAPI] rollback failpoint 1\\n";nexa_snapshot_test_set_failpoint(1);assert(nexa_snapshot_restore_bundle(c,guestId,vmSnapshot.c_str(),bundleDir.c_str())<0);assert(nexa_snapshot_recovery_report_get(c,&restoreReport)==0&&restoreReport.attempted==1&&restoreReport.success==0&&std::strcmp(restoreReport.phase,"RESTORE_FAILED")==0&&std::strlen(restoreReport.reason)>0&&std::strlen(restoreReport.recommended_action)>0&&std::strcmp(restoreReport.affected_path,vmSnapshot.c_str())==0);
sector.fill(0);assert(nexa_disk_read_sector(c,guestId,1,sector.data())==0&&sector[0]==0x44);std::cerr<<"[CAPI] rollback failpoint1 disk verified\\n";uint8_t afterRollback=0;assert(nexa_memory_read(c,guestId,0,&afterRollback)==0&&afterRollback==rollbackMemory);
std::cerr<<"[CAPI] rollback failpoint 2\\n";nexa_snapshot_test_set_failpoint(2);assert(nexa_snapshot_restore_bundle(c,guestId,vmSnapshot.c_str(),bundleDir.c_str())<0);assert(nexa_snapshot_recovery_report_get(c,&restoreReport)==0&&restoreReport.attempted==1&&restoreReport.success==0&&std::strcmp(restoreReport.phase,"RESTORE_FAILED")==0&&std::strlen(restoreReport.reason)>0&&std::strlen(restoreReport.recommended_action)>0&&std::strcmp(restoreReport.affected_path,vmSnapshot.c_str())==0);
sector.fill(0);
const int secondRollbackRead = nexa_disk_read_sector(c,guestId,1,sector.data());
if (secondRollbackRead != 0 || sector[0] != 0x44) {
    std::ifstream rollbackDisk(guestDiskPath, std::ios::binary);
    rollbackDisk.seekg(512);
    unsigned char diskByte = 0;
    rollbackDisk.read(reinterpret_cast<char*>(&diskByte), 1);
    std::cerr << "second rollback disk mismatch: status=" << secondRollbackRead
              << " cached_byte=" << static_cast<unsigned>(sector[0])
              << " file_byte=" << static_cast<unsigned>(diskByte)
              << " file_read=" << static_cast<bool>(rollbackDisk)
              << " error=" << nexa_last_error(c) << '\\n';
    return 20;
}
assert(nexa_memory_read(c,guestId,0,&afterRollback)==0&&afterRollback==rollbackMemory);
nexa_snapshot_test_set_failpoint(0);
assert(std::filesystem::exists(std::filesystem::path(bundleDir)/"manifest.txt"));{std::ofstream interrupted(std::filesystem::path(bundleDir)/"manifest.txt.tmp",std::ios::trunc);interrupted<<"NEXA_BUNDLE 1\\nVM partial";}assert(nexa_snapshot_restore_bundle(c,guestId,vmSnapshot.c_str(),bundleDir.c_str())==0);std::filesystem::remove(std::filesystem::path(bundleDir)/"manifest.txt.tmp");{std::ifstream input(std::filesystem::path(bundleDir)/"manifest.txt");std::string magic,kind,vmRelative;unsigned version=0;uintmax_t vmSize=0;uint64_t vmHash=0;input>>magic>>version>>kind;if(version==1){input>>vmSize>>vmHash;}else{input>>std::quoted(vmRelative)>>vmSize>>vmHash;}std::uint32_t device=0;std::filesystem::path diskFile;uintmax_t diskSize=0;uint64_t diskHash=0;while(input>>kind){if(kind=="DISK"){if(version==1){input>>device>>diskSize>>diskHash;if(device==0){diskFile=std::filesystem::path(bundleDir)/"device-0.disk";break;}}else{std::string relative;input>>device>>std::quoted(relative)>>diskSize>>diskHash;if(device==0){diskFile=std::filesystem::path(bundleDir)/relative;break;}}}}assert(!diskFile.empty());std::fstream corrupt(diskFile,std::ios::in|std::ios::out|std::ios::binary);assert(corrupt);corrupt.seekp(0);corrupt.put(static_cast<char>(0x22));}assert(nexa_snapshot_restore_bundle(c,guestId,vmSnapshot.c_str(),bundleDir.c_str())<0);assert(nexa_snapshot_recovery_report_get(c,&restoreReport)==0&&restoreReport.attempted==1&&restoreReport.success==0&&std::strcmp(restoreReport.phase,"RESTORE_FAILED")==0);sector.fill(0);assert(nexa_disk_read_sector(c,guestId,1,sector.data())==0&&sector[0]==0x7c);std::filesystem::remove_all(bundleDir);std::remove(vmSnapshot.c_str());assert(nexa_memory_write(c,guestId,0,0x5a)==0);assert(nexa_session_load_assembly(c,guestId,"LOAD A, 90\nSTORE [0]\nLOAD A, 5\nLOAD B, 1\nSYS\nHALT\n")==0);assert(nexa_session_start(c,guestId)==0);assert(nexa_session_run(c,guestId,10,&state)==0&&state==NEXA_HALTED);assert(nexa_disk_flush(c,guestId)==0);sector.fill(0);assert(nexa_disk_read_sector(c,guestId,1,sector.data())==0&&sector[0]==0x5a);assert(nexa_session_reset(c,guestId)==0);assert(nexa_session_load_assembly(c,guestId,"LOAD A, 4\nLOAD B, 1\nSYS\nHALT\n")==0);assert(nexa_session_start(c,guestId)==0);assert(nexa_session_run(c,guestId,10,&state)==0&&state==NEXA_HALTED);assert(nexa_memory_read(c,guestId,0,&val)==0&&val==0x5a);uint64_t abandonedRequest=0;assert(nexa_disk_submit_guest(c,guestId,600,9,&abandonedRequest)==0);assert(nexa_session_remove(c,guestId)==0);assert(nexa_disk_request_status(c,abandonedRequest,&requestStatus)==0&&requestStatus==-1);char requestError[160]{};assert(nexa_disk_request_error(c,abandonedRequest,requestError,sizeof(requestError))==0&&std::strstr(requestError,"Session removed")!=nullptr);std::remove(guestDiskPath.c_str());std::remove(diskPath.c_str());assert(nexa_session_info(c,id,&info)<0);assert(std::strlen(nexa_last_error(c))>0);nexa_context_destroy(c);std::cout<<"C API tests passed\n";}
