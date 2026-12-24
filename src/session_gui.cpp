#include "nexa/session_gui.hpp"
#include "nexa/session_manager.hpp"
#include "nexa/disk_scheduler.hpp"
#include "nexa/virtual_disk.hpp"
#include "nexa/workspace.hpp"
#include <QTabWidget>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QPlainTextEdit>
#include <QTextEdit>
#include <QPushButton>
#include <QLineEdit>
#include <QLabel>
#include <QTimer>
#include <QFileDialog>
#include <QInputDialog>
#include <QMessageBox>
#include <QFileInfo>
#include <QDateTime>
#include <QGroupBox>
#include <QTableWidget>
#include <QAbstractItemView>
#include <QHeaderView>
#include <QDir>
#include <filesystem>
#include <map>
#include <memory>
#include <deque>
#include <functional>
#include <sstream>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <stdexcept>
#include <algorithm>
#include <cctype>
#include <cstdint>
#include <chrono>
#include <cmath>
#include <vector>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif
#include <QStringList>
namespace nexa {
namespace {
uint64_t fileChecksum(const std::filesystem::path& path){std::ifstream in(path,std::ios::binary);if(!in)throw std::runtime_error("Cannot checksum file: "+path.string());uint64_t hash=14695981039346656037ull;char buffer[8192];while(in){in.read(buffer,sizeof(buffer));for(std::streamsize i=0;i<in.gcount();++i){hash^=static_cast<unsigned char>(buffer[i]);hash*=1099511628211ull;}}if(!in.eof())throw std::runtime_error("Failed reading checksum file");return hash;}
void atomicReplaceFile(const std::filesystem::path& from,const std::filesystem::path& to){
#ifdef _WIN32
 if(!MoveFileExW(from.c_str(),to.c_str(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH))throw std::runtime_error("Atomic session pointer replacement failed");
#else
 std::filesystem::rename(from,to);
#endif
}
QString makeSparkline(const std::deque<double>& values,double fixedMaximum=0.0){
 if(values.empty())return QStringLiteral("waiting for samples");
 double maximum=fixedMaximum;
 if(maximum<=0.0)maximum=*std::max_element(values.begin(),values.end());
 QString result;result.reserve(static_cast<int>(values.size()));
 for(double value:values){
  const int level=maximum>0.0?std::clamp(static_cast<int>(std::round((value/maximum)*7.0)),0,7):0;
  result.append(QChar(static_cast<ushort>(0x2581+level)));
 }
 return result;
}
}

namespace {
struct DiskEntry { std::unique_ptr<VirtualDisk> disk; QString path; };
class SessionPage final : public QWidget {
public:
 explicit SessionPage(QString name,QWidget* parent=nullptr):QWidget(parent),name_(std::move(name)),id_(manager_.create(name_.toStdString(),1024)) {
  auto* root=new QVBoxLayout(this); auto* controls=new QHBoxLayout;
  auto* start=new QPushButton("Start");auto* pause=new QPushButton("Pause");auto* resume=new QPushButton("Resume");auto* step=new QPushButton("Step");auto* reset=new QPushButton("Reset");auto* stop=new QPushButton("Stop");
  auto* attach=new QPushButton("Attach disk");auto* detach=new QPushButton("Detach disk");auto* flush=new QPushButton("Flush disk");auto* statusDisk=new QPushButton("Device status");
  auto* save=new QPushButton("Save VM + disk snapshot");auto* restore=new QPushButton("Restore VM + disk snapshot");auto* reload=new QPushButton("Reload source");auto* setBreakpoint=new QPushButton("Set breakpoint");auto* clearBreakpoints=new QPushButton("Clear breakpoints");auto* breakpointAddress=new QLineEdit;breakpointAddress->setPlaceholderText("PC address");breakpointAddress->setMaximumWidth(90);auto* guestInput=new QLineEdit;guestInput->setPlaceholderText("Guest keyboard input");guestInput->setMaximumWidth(150);auto* sendInput=new QPushButton("Send input");auto* submitDisk=new QPushButton("Submit guest disk I/O");
  QWidget* controlsWidgets[]={start,pause,resume,step,reset,stop,reload,breakpointAddress,setBreakpoint,clearBreakpoints,guestInput,sendInput,submitDisk,attach,detach,flush,statusDisk,save,restore};for(auto*w:controlsWidgets)controls->addWidget(w);
  root->addLayout(controls);
  auto* split=new QHBoxLayout; editor_=new QPlainTextEdit;editor_->setPlainText("LOAD A, 19\nLOAD B, 23\nADD A, B\nOUT A, 1\nHALT\n");
  output_=new QTextEdit;output_->setReadOnly(true);memory_=new QTextEdit;memory_->setReadOnly(true);memory_->setMaximumWidth(260);
  auto* right=new QVBoxLayout;right->addWidget(new QLabel("Console"));right->addWidget(output_);right->addWidget(new QLabel("RAM preview"));right->addWidget(memory_);
  split->addWidget(editor_,2);split->addLayout(right,1);root->addLayout(split,1);
  diskTable_=new QTableWidget(0,4);diskTable_->setHorizontalHeaderLabels({"Device","Image","Capacity","State"});diskTable_->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);diskTable_->setMaximumHeight(150);root->addWidget(diskTable_);
  status_=new QLabel("Ready");root->addWidget(status_);
  timer_.setInterval(15);connect(&timer_,&QTimer::timeout,this,[this]{tick();});
  connect(start,&QPushButton::clicked,this,[this]{try{if(!loaded_){manager_.loadAssembly(id_,editor_->toPlainText().toStdString());loaded_=true;}manager_.start(id_);autoRun_=true;timer_.start();status_->setText("Running");}catch(const std::exception&e){error(e.what());}});
  connect(pause,&QPushButton::clicked,this,[this]{try{controlPause();}catch(const std::exception&e){error(e.what());}});
  connect(resume,&QPushButton::clicked,this,[this]{try{manager_.resume(id_);autoRun_=true;timer_.start();status_->setText("Resumed");}catch(const std::exception&e){error(e.what());}});
  connect(step,&QPushButton::clicked,this,[this]{try{if(!loaded_){manager_.loadAssembly(id_,editor_->toPlainText().toStdString());loaded_=true;}std::ostringstream capture;auto*old=std::cout.rdbuf(capture.rdbuf());try{manager_.step(id_);}catch(...){std::cout.rdbuf(old);throw;}std::cout.rdbuf(old);if(!capture.str().empty())output_->append(QString::fromStdString(capture.str()));refresh();}catch(const std::exception&e){error(e.what());}});
  connect(reset,&QPushButton::clicked,this,[this]{try{controlReset();}catch(const std::exception&e){error(e.what());}});
  connect(stop,&QPushButton::clicked,this,[this]{try{autoRun_=false;timer_.stop();manager_.stop(id_);refresh();status_->setText("Stopped — reset before restarting");}catch(const std::exception&e){error(e.what());}});
  connect(attach,&QPushButton::clicked,this,[this]{attachDisk();});connect(detach,&QPushButton::clicked,this,[this]{detachDisk();});connect(flush,&QPushButton::clicked,this,[this]{enqueue([this]{for(auto&[id,d]:disks_)d.disk->flush();status_->setText("All attached disks flushed");});});
  connect(statusDisk,&QPushButton::clicked,this,[this]{refreshDisks();QMessageBox::information(this,"Device status",QString("%1 disk device(s) attached. Queued host tasks: %2, guest disk requests: %3").arg(disks_.size()).arg(ioQueue_.size()).arg(guestDiskQueue_.size()));});
  connect(save,&QPushButton::clicked,this,[this]{snapshot(true);});connect(restore,&QPushButton::clicked,this,[this]{snapshot(false);});
  connect(reload,&QPushButton::clicked,this,[this]{try{autoRun_=false;timer_.stop();if(manager_.info(id_).state==SessionState::Running)manager_.pause(id_);manager_.loadAssembly(id_,editor_->toPlainText().toStdString());loaded_=true;output_->clear();refresh();status_->setText("Source reloaded");}catch(const std::exception&e){error(e.what());}});
  connect(setBreakpoint,&QPushButton::clicked,this,[this,breakpointAddress]{bool ok=false;auto address=breakpointAddress->text().toULongLong(&ok);if(!ok){error("Invalid breakpoint address");return;}try{manager_.machine(id_).setBreakpoint(static_cast<std::size_t>(address));status_->setText(QString("Breakpoint set at %1").arg(address));}catch(const std::exception&e){error(e.what());}});
  connect(clearBreakpoints,&QPushButton::clicked,this,[this]{manager_.machine(id_).clearBreakpoints();status_->setText("Breakpoints cleared");});
  auto submitInput=[this,guestInput]{manager_.machine(id_).queueKeyboardInput(guestInput->text().toStdString()+"\n");guestInput->clear();status_->setText("Guest input queued");};connect(sendInput,&QPushButton::clicked,this,submitInput);connect(guestInput,&QLineEdit::returnPressed,this,submitInput);
  connect(submitDisk,&QPushButton::clicked,this,[this]{submitGuestDiskRequest();});
  restoreSession();
  persistenceTimer_.setInterval(5000);
  connect(&persistenceTimer_,&QTimer::timeout,this,[this]{try{persistSession();}catch(const std::exception&e){status_->setText(QString("Workspace autosave warning: %1").arg(e.what()));}});
  persistenceTimer_.start();
 }
 ~SessionPage() override {timer_.stop();persistenceTimer_.stop();try{for(auto&[id,d]:disks_)d.disk->flush();persistSession();}catch(...){ }}
 const QString& displayName() const noexcept { return name_; }
 SessionInfo overviewInfo() const {
  auto info=manager_.info(id_);
  if(autoRun_&&info.state==SessionState::Paused)info.state=SessionState::Running;
  return info;
 }
 std::size_t attachedDiskCount() const noexcept { return disks_.size(); }
 std::size_t attachedDiskCapacityBytes() const noexcept { std::size_t total=0;for(const auto&[device,disk]:disks_)total+=disk.disk->size();return total; }
 void samplePerformance(){
  const auto now=std::chrono::steady_clock::now();
  const auto instructions=manager_.info(id_).instructions;
  const auto&vm=manager_.machine(id_);
  std::size_t nonZero=0;
  const auto scanBytes=std::min<std::size_t>(vm.ramSize(),65536);
  for(std::size_t address=0;address<scanBytes;++address)
   if(vm.readMemory(static_cast<std::uint16_t>(address))!=0)++nonZero;
  currentNonZeroRamBytes_=nonZero;
  const double ramPercent=vm.ramSize()?100.0*static_cast<double>(nonZero)/static_cast<double>(vm.ramSize()):0.0;
  if(!performanceInitialized_){
   performanceInitialized_=true;lastPerformanceSample_=now;lastPerformanceInstructions_=instructions;
   ramContentHistory_.push_back(ramPercent);return;
  }
  const double elapsed=std::chrono::duration<double>(now-lastPerformanceSample_).count();
  if(elapsed<0.45)return;
  if(instructions<lastPerformanceInstructions_){
   guestInstructionsPerSecond_=0.0;peakGuestInstructionsPerSecond_=0.0;
   guestRateHistory_.clear();ramContentHistory_.clear();
  }else{
   guestInstructionsPerSecond_=static_cast<double>(instructions-lastPerformanceInstructions_)/elapsed;
  }
  peakGuestInstructionsPerSecond_=std::max(peakGuestInstructionsPerSecond_,guestInstructionsPerSecond_);
  guestRateHistory_.push_back(guestInstructionsPerSecond_);
  ramContentHistory_.push_back(ramPercent);
  while(guestRateHistory_.size()>60)guestRateHistory_.pop_front();
  while(ramContentHistory_.size()>60)ramContentHistory_.pop_front();
  lastPerformanceSample_=now;lastPerformanceInstructions_=instructions;
 }
 double guestInstructionsPerSecond()const noexcept{return guestInstructionsPerSecond_;}
 double peakGuestInstructionsPerSecond()const noexcept{return peakGuestInstructionsPerSecond_;}
 std::size_t nonZeroRamContentBytes()const noexcept{return currentNonZeroRamBytes_;}
 QString guestRateTrend()const{return makeSparkline(guestRateHistory_);}
 QString ramContentTrend()const{return makeSparkline(ramContentHistory_,100.0);}
 QString faultDetail()const{
  return lastFault_.empty()?QStringLiteral("No exception message was captured for this fault."):QString::fromStdString(lastFault_);
 }
 void controlStart() {
  if(!loaded_){manager_.loadAssembly(id_,editor_->toPlainText().toStdString());loaded_=true;}
  const auto state=manager_.info(id_).state;
  if(state==SessionState::Ready)manager_.start(id_);
  else if(state==SessionState::Paused)manager_.resume(id_);
  else if(state!=SessionState::Running)throw std::logic_error("Reset the stopped, halted, or faulted session before starting it");
  autoRun_=true;timer_.start();status_->setText("Running");
 }
 void controlPause() {
  const auto state=manager_.info(id_).state;
  if(state==SessionState::Running)manager_.pause(id_);
  else if(state!=SessionState::Paused)throw std::logic_error("Only a running session can be paused");
  autoRun_=false;timer_.stop();status_->setText("Paused");
 }
 void controlStop() {
  autoRun_=false;timer_.stop();manager_.stop(id_);refresh();status_->setText("Stopped — reset before restarting");
 }
 void controlReset() {
  autoRun_=false;timer_.stop();manager_.reset(id_);lastFault_.clear();resetPerformanceHistory();
  output_->clear();refresh();status_->setText("Reset");
 }
 void resetPerformanceHistory(){
  guestInstructionsPerSecond_=0.0;peakGuestInstructionsPerSecond_=0.0;currentNonZeroRamBytes_=0;
  guestRateHistory_.clear();ramContentHistory_.clear();
  lastPerformanceInstructions_=manager_.info(id_).instructions;
  lastPerformanceSample_=std::chrono::steady_clock::now();performanceInitialized_=true;
 }
private:
 std::filesystem::path sessionDirectory()const{auto safe=name_;safe.replace(QChar('/'),QChar('_'));safe.replace(QChar('\\'),QChar('_'));return WorkspacePaths::discover().root/"sessions"/safe.toStdString();}
 void restoreSession(){try{auto dir=sessionDirectory();std::filesystem::path generation;auto valid=[&](const std::filesystem::path&candidate){try{std::ifstream m(candidate/"manifest.txt");std::string magic,kind;int version=0;m>>magic>>version;if(!m||magic!="NEXA_SESSION"||version!=1)return false;std::map<std::string,std::pair<uintmax_t,uint64_t>>expected;while(m>>kind){if(kind!="FILE")return false;std::string name;uintmax_t size;uint64_t hash;m>>std::quoted(name)>>size>>hash;if(!m||(name!="session.vm"&&name!="session.asm"&&name!="devices.txt")||expected.contains(name))return false;expected.emplace(name,std::make_pair(size,hash));}if(expected.size()!=3)return false;for(const auto&[name,meta]:expected){auto file=candidate/name;if(!std::filesystem::exists(file)||std::filesystem::file_size(file)!=meta.first||fileChecksum(file)!=meta.second)return false;}return true;}catch(...){return false;}};std::ifstream pointer(dir/"CURRENT");std::string current;if(pointer>>current&&current.rfind("generation-",0)==0){auto candidate=dir/current;if(valid(candidate))generation=candidate;}if(std::filesystem::exists(dir)){std::vector<std::filesystem::path>candidates;for(const auto&e:std::filesystem::directory_iterator(dir))if(e.is_directory()&&e.path().filename().string().rfind("generation-",0)==0)candidates.push_back(e.path());std::sort(candidates.rbegin(),candidates.rend());for(const auto&candidate:candidates)if(valid(candidate)){generation=candidate;break;}}if(!generation.empty()){manager_.loadSnapshot(id_,(generation/"session.vm").string());loaded_=true;std::ifstream source(generation/"session.asm");std::ostringstream sourceText;sourceText<<source.rdbuf();editor_->setPlainText(QString::fromStdString(sourceText.str()));std::ifstream devices(generation/"devices.txt");uint32_t device;std::size_t capacity;std::string path;while(devices>>device>>capacity>>std::quoted(path)){if(!std::filesystem::exists(path))continue;auto disk=std::make_unique<VirtualDisk>(path,capacity);disk->load();disks_.emplace(device,DiskEntry{std::move(disk),QString::fromStdString(path)});}status_->setText("Session recovered from verified generation");}else{auto state=dir/"session.vm";if(std::filesystem::exists(state)){manager_.loadSnapshot(id_,state.string());loaded_=true;}auto source=dir/"session.asm";if(std::filesystem::exists(source)){std::ifstream in(source);std::ostringstream text;text<<in.rdbuf();editor_->setPlainText(QString::fromStdString(text.str()));}auto devices=dir/"devices.txt";if(std::filesystem::exists(devices)){std::ifstream in(devices);uint32_t device;std::size_t capacity;std::string path;while(in>>device>>capacity>>std::quoted(path)){if(!std::filesystem::exists(path))continue;auto disk=std::make_unique<VirtualDisk>(path,capacity);disk->load();disks_.emplace(device,DiskEntry{std::move(disk),QString::fromStdString(path)});}}status_->setText("Session restored from legacy workspace");}refreshDisks();refresh();}catch(const std::exception&e){status_->setText(QString("Session recovery warning: %1").arg(e.what()));}}
 void persistSession(){for(auto&[id,d]:disks_)d.disk->flush();auto dir=sessionDirectory();std::filesystem::create_directories(dir);auto stamp=std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::system_clock::now().time_since_epoch()).count();std::string name="generation-"+std::to_string(stamp);auto staging=dir/(name+".tmp");auto generation=dir/name;std::filesystem::create_directories(staging);try{manager_.saveSnapshot(id_,(staging/"session.vm").string());{std::ofstream out(staging/"session.asm",std::ios::binary|std::ios::trunc);out<<editor_->toPlainText().toStdString();out.flush();if(!out)throw std::runtime_error("Cannot persist session source");}{std::ofstream out(staging/"devices.txt",std::ios::trunc);for(const auto&[device,d]:disks_)out<<device<<" "<<d.disk->size()<<" "<<std::quoted(d.path.toStdString())<<"\n";out.flush();if(!out)throw std::runtime_error("Cannot persist session device registry");}{std::ofstream m(staging/"manifest.txt",std::ios::trunc);m<<"NEXA_SESSION 1\n";for(const auto*fileName:{"session.vm","session.asm","devices.txt"}){auto file=staging/fileName;m<<"FILE "<<std::quoted(std::string(fileName))<<" "<<std::filesystem::file_size(file)<<" "<<fileChecksum(file)<<"\n";}m.flush();if(!m)throw std::runtime_error("Cannot persist session manifest");}std::filesystem::rename(staging,generation);auto temp=dir/"CURRENT.tmp";{std::ofstream pointer(temp,std::ios::trunc);pointer<<name<<"\n";pointer.flush();if(!pointer)throw std::runtime_error("Cannot write session generation pointer");}atomicReplaceFile(temp,dir/"CURRENT");}catch(...){std::error_code ignored;std::filesystem::remove_all(staging,ignored);throw;}}
 void error(const std::string&s){lastFault_=s;status_->setText("Error");QMessageBox::warning(this,"Nexa session",QString::fromStdString(s));}
 void enqueue(std::function<void()> task){ioQueue_.push_back(std::move(task));if(!timer_.isActive())timer_.start();}
 void submitGuestDiskRequest(){bool ok=false;int descriptor=QInputDialog::getInt(this,"Guest disk request","11-byte descriptor address:",0,0,65525,1,&ok);if(!ok)return;int vector=QInputDialog::getInt(this,"Guest disk request","Completion interrupt vector:",9,0,255,1,&ok);if(!ok)return;int handler=QInputDialog::getInt(this,"Guest disk request","Guest interrupt handler PC:",0,0,65535,1,&ok);if(!ok)return;try{auto&vm=manager_.machine(id_);vm.setInterruptVector(static_cast<uint8_t>(vector),static_cast<uint16_t>(handler));auto request=guestDiskQueue_.submit(vm,0,static_cast<uint16_t>(descriptor),static_cast<uint8_t>(vector));status_->setText(QString("Guest disk request %1 queued").arg(request.requestId));if(!timer_.isActive())timer_.start();}catch(const std::exception&e){error(e.what());}}
 void processGuestDiskRequest(){auto pending=guestDiskQueue_.pop();if(!pending)return;const auto&r=*pending;auto&vm=manager_.machine(id_);auto it=disks_.find(r.device);if(it==disks_.end())throw std::runtime_error("Guest request references an unattached disk");auto&disk=*it->second.disk;if(r.sector>=disk.size()/512)throw std::out_of_range("Guest disk sector outside image");if(r.write){std::vector<uint8_t>data(512);for(std::size_t i=0;i<512;++i)data[i]=vm.readMemory(static_cast<uint16_t>(r.buffer+i));disk.write(static_cast<std::size_t>(r.sector)*512,data);}else{auto data=disk.read(static_cast<std::size_t>(r.sector)*512,512);for(std::size_t i=0;i<512;++i)vm.writeMemory(static_cast<uint16_t>(r.buffer+i),data[i]);}vm.triggerInterrupt(r.interruptVector);status_->setText(QString("Guest disk request %1 completed").arg(r.requestId));}
 void attachDisk(){QString path=QFileDialog::getSaveFileName(this,"Attach or create disk image",QString(),"Disk images (*.disk *.img);;All files (*)");if(path.isEmpty())return;bool ok=false;int mib=QInputDialog::getInt(this,"Disk capacity","Capacity (MiB):",16,1,128,1,&ok);if(!ok)return;uint32_t device=0;while(disks_.contains(device))++device;const auto capacity=static_cast<std::size_t>(mib)*1024*1024;enqueue([this,path,capacity,device]{auto disk=std::make_unique<VirtualDisk>(path.toStdString(),capacity);disk->load();disk->flush();disks_.emplace(device,DiskEntry{std::move(disk),path});refreshDisks();status_->setText(QString("Device %1 attached").arg(device));});}
 void detachDisk(){if(disks_.empty())return;QStringList options;for(const auto&[id,d]:disks_)options<<QString::number(id)+" — "+d.path;bool ok=false;QString choice=QInputDialog::getItem(this,"Detach disk","Device:",options,0,false,&ok);if(!ok)return;bool flushFirst=QMessageBox::question(this,"Detach disk","Flush pending image changes before detaching?")==QMessageBox::Yes;uint32_t id=choice.section(' ',0,0).toUInt();if(guestDiskQueue_.hasDevice(0,id)){error("Cannot detach a disk while guest requests for that device are pending");return;}enqueue([this,id,flushFirst]{auto it=disks_.find(id);if(it==disks_.end())return;if(flushFirst)it->second.disk->flush();disks_.erase(it);refreshDisks();status_->setText(QString("Device %1 detached").arg(id));});}
 void refreshDisks(){diskTable_->setRowCount(static_cast<int>(disks_.size()));int row=0;for(const auto&[id,d]:disks_){diskTable_->setItem(row,0,new QTableWidgetItem(QString::number(id)));diskTable_->setItem(row,1,new QTableWidgetItem(QFileInfo(d.path).fileName()));diskTable_->setItem(row,2,new QTableWidgetItem(QString::number(d.disk->size())+" bytes"));diskTable_->setItem(row,3,new QTableWidgetItem("Attached"));++row;}}
 void snapshot(bool save){QString base=QFileDialog::getExistingDirectory(this,save?"Snapshot destination":"Snapshot directory");if(base.isEmpty())return;QString safeName=name_;safeName.replace('/','_');const QString stem=QDir(base).filePath(safeName);enqueue([this,stem,save]{const auto bundle=std::filesystem::path(stem.toStdString());const auto vmFile=std::filesystem::path((stem+".vm").toStdString());const auto manifest=bundle/"manifest.txt";const auto rollback=bundle.string()+".rollback";try{if(save){for(const auto&[id,d]:disks_)d.disk->flush();manager_.saveSnapshot(id_,vmFile.string());std::filesystem::create_directories(bundle);for(const auto&[id,d]:disks_)std::filesystem::copy_file(d.path.toStdString(),bundle/("device-"+std::to_string(id)+".disk"),std::filesystem::copy_options::overwrite_existing);std::ofstream out(manifest,std::ios::trunc);if(!out)throw std::runtime_error("Cannot create snapshot manifest");out<<"NEXA_BUNDLE 1\nVM "<<std::filesystem::file_size(vmFile)<<" "<<fileChecksum(vmFile)<<"\n";for(const auto&[id,d]:disks_){auto path=bundle/("device-"+std::to_string(id)+".disk");out<<"DISK "<<id<<" "<<std::filesystem::file_size(path)<<" "<<fileChecksum(path)<<"\n";}out.close();if(!out)throw std::runtime_error("Failed writing snapshot manifest");}else{std::ifstream in(manifest);std::string magic;int version=0;in>>magic>>version;if(!in||magic!="NEXA_BUNDLE"||version!=1)throw std::runtime_error("Invalid or unsupported snapshot manifest");std::map<uint32_t,std::pair<uintmax_t,uint64_t>> expected;std::string kind;uintmax_t vmSize=0;uint64_t vmHash=0;in>>kind>>vmSize>>vmHash;if(!in||kind!="VM"||!std::filesystem::exists(vmFile)||std::filesystem::file_size(vmFile)!=vmSize||fileChecksum(vmFile)!=vmHash)throw std::runtime_error("VM snapshot checksum or size mismatch");while(in>>kind){if(kind!="DISK")throw std::runtime_error("Unknown snapshot manifest record");uint32_t device;uintmax_t size;uint64_t hash;in>>device>>size>>hash;if(!in||expected.contains(device))throw std::runtime_error("Invalid disk manifest record");expected.emplace(device,std::make_pair(size,hash));}if(expected.size()!=disks_.size())throw std::runtime_error("Attached disk set does not match snapshot");for(const auto&[id,d]:disks_){auto it=expected.find(id);auto path=bundle/("device-"+std::to_string(id)+".disk");if(it==expected.end()||!std::filesystem::exists(path)||std::filesystem::file_size(path)!=it->second.first||fileChecksum(path)!=it->second.second)throw std::runtime_error("Disk snapshot checksum or size mismatch for device "+std::to_string(id));}std::filesystem::remove_all(rollback);std::filesystem::create_directories(rollback);auto rollbackVm=std::filesystem::path(rollback)/"current.vm";manager_.saveSnapshot(id_,rollbackVm.string());for(const auto&[id,d]:disks_)std::filesystem::copy_file(d.path.toStdString(),std::filesystem::path(rollback)/("device-"+std::to_string(id)+".disk"),std::filesystem::copy_options::overwrite_existing);try{for(auto&[id,d]:disks_){auto source=bundle/("device-"+std::to_string(id)+".disk");std::filesystem::copy_file(source,d.path.toStdString(),std::filesystem::copy_options::overwrite_existing);d.disk->load();}manager_.loadSnapshot(id_,vmFile.string());loaded_=true;refresh();}catch(...){for(auto&[id,d]:disks_){auto backup=std::filesystem::path(rollback)/("device-"+std::to_string(id)+".disk");std::filesystem::copy_file(backup,d.path.toStdString(),std::filesystem::copy_options::overwrite_existing);d.disk->load();}manager_.loadSnapshot(id_,rollbackVm.string());throw;}std::filesystem::remove_all(rollback);}status_->setText(save?"VM + disk snapshot saved and verified":"VM + disk snapshot restored with checksum validation");}catch(const std::exception&e){error(e.what());}});}
 void tick(){try{if(!ioQueue_.empty()){auto task=std::move(ioQueue_.front());ioQueue_.pop_front();task();}else if(!guestDiskQueue_.empty()){try{processGuestDiskRequest();}catch(const std::exception&e){status_->setText(QString("Guest disk request failed: %1").arg(e.what()));}}if(autoRun_){auto info=manager_.info(id_);if(info.state==SessionState::Paused)manager_.resume(id_);std::ostringstream capture;auto*old=std::cout.rdbuf(capture.rdbuf());try{manager_.run(id_,1);}catch(...){std::cout.rdbuf(old);throw;}std::cout.rdbuf(old);auto produced=capture.str();if(!produced.empty())output_->append(QString::fromStdString(produced));refresh();if(manager_.info(id_).state==SessionState::Halted){autoRun_=false;status_->setText("Halted");}else if(manager_.machine(id_).hasBreakpoint(manager_.info(id_).pc)){autoRun_=false;status_->setText(QString("Breakpoint at %1").arg(manager_.info(id_).pc));}}if(ioQueue_.empty()&&guestDiskQueue_.empty()&&!autoRun_)timer_.stop();}catch(const std::exception&e){autoRun_=false;timer_.stop();error(e.what());}}
 void refresh(){const auto&vm=manager_.machine(id_);QString text;for(std::size_t a=0;a<std::min<std::size_t>(128,vm.ramSize());a+=16){text+=QString("%1: ").arg(a,4,16,QChar('0'));for(std::size_t j=0;j<16&&a+j<vm.ramSize();++j)text+=QString("%1 ").arg(vm.readMemory(static_cast<uint16_t>(a+j)),2,16,QChar('0'));text+='\n';}memory_->setPlainText(text.toUpper());status_->setText(QString("PC=%1  A=%2  B=%3  Instructions=%4").arg(vm.programCounter()).arg(vm.accumulator()).arg(vm.secondRegister()).arg(vm.instructionsExecuted()));}
 SessionManager manager_;QString name_;std::string id_;QTimer timer_,persistenceTimer_;QPlainTextEdit*editor_{};QTextEdit*output_{};QTextEdit*memory_{};QLabel*status_{};QTableWidget*diskTable_{};std::map<uint32_t,DiskEntry>disks_;std::deque<std::function<void()>>ioQueue_;GuestDiskQueue guestDiskQueue_;bool loaded_{false},autoRun_{false},performanceInitialized_{false};
 std::chrono::steady_clock::time_point lastPerformanceSample_{};
 std::size_t lastPerformanceInstructions_{0},currentNonZeroRamBytes_{0};
 double guestInstructionsPerSecond_{0.0},peakGuestInstructionsPerSecond_{0.0};
 std::deque<double> guestRateHistory_,ramContentHistory_;
 std::string lastFault_;
};
}
SessionWorkspace::SessionWorkspace(QWidget*parent):QWidget(parent){
 auto*layout=new QVBoxLayout(this);auto*bar=new QHBoxLayout;auto*tabs=new QTabWidget;
 auto*add=new QPushButton("New VM session");auto*remove=new QPushButton("Close session");
 bar->addWidget(add);bar->addWidget(remove);bar->addStretch();layout->addLayout(bar);

 auto*center=new QGroupBox("VM control center");auto*centerLayout=new QVBoxLayout(center);
 auto*summary=new QLabel("No VM sessions");auto*alert=new QLabel;auto*faultDetails=new QLabel;
 faultDetails->setWordWrap(true);faultDetails->setTextInteractionFlags(Qt::TextSelectableByMouse);
 auto*performanceSummary=new QLabel("Select a VM session to inspect its performance.");auto*performanceTrend=new QLabel;
 performanceTrend->setTextInteractionFlags(Qt::TextSelectableByMouse);
 performanceTrend->setStyleSheet("font-family: monospace;");
 centerLayout->addWidget(summary);centerLayout->addWidget(alert);centerLayout->addWidget(faultDetails);
 centerLayout->addWidget(performanceSummary);centerLayout->addWidget(performanceTrend);
 auto*overview=new QTableWidget(0,10);
 overview->setHorizontalHeaderLabels({"VM session","State","PC","Instructions","Guest IPS","Peak IPS","Non-zero RAM","RAM capacity","Disk devices","Disk capacity"});
 overview->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
 overview->verticalHeader()->setVisible(false);
 overview->setSelectionBehavior(QAbstractItemView::SelectRows);
 overview->setSelectionMode(QAbstractItemView::SingleSelection);
 overview->setEditTriggers(QAbstractItemView::NoEditTriggers);
 overview->setMinimumHeight(145);overview->setMaximumHeight(230);
 centerLayout->addWidget(overview);
 auto*actions=new QHBoxLayout;
 auto*startButton=new QPushButton("Start / Resume");
 auto*pauseButton=new QPushButton("Pause");
 auto*stopButton=new QPushButton("Stop");
 auto*resetButton=new QPushButton("Reset");
 actions->addWidget(startButton);actions->addWidget(pauseButton);actions->addWidget(stopButton);actions->addWidget(resetButton);actions->addStretch();
 centerLayout->addLayout(actions);layout->addWidget(center);layout->addWidget(tabs,1);

 auto createNamed=[tabs](const QString&name){tabs->addTab(new SessionPage(name),name);tabs->setCurrentIndex(tabs->count()-1);};
 auto findPage=[tabs](const QString&name)->SessionPage*{
  for(int i=0;i<tabs->count();++i){auto*page=static_cast<SessionPage*>(tabs->widget(i));if(page->displayName()==name)return page;}
  return nullptr;
 };
 auto refreshOverview=std::make_shared<std::function<void()>>();
 *refreshOverview=[tabs,overview,summary,alert,faultDetails,performanceSummary,performanceTrend]{
  int running=0,paused=0,halted=0,faulted=0,stopped=0;std::size_t totalRam=0,totalDisk=0;
  QStringList faultLines;
  overview->setRowCount(tabs->count());
  for(int row=0;row<tabs->count();++row){
   auto*page=static_cast<SessionPage*>(tabs->widget(row));
   page->samplePerformance();
   const auto info=page->overviewInfo();
   QString state;
   switch(info.state){
    case SessionState::Ready:state="Ready";break;
    case SessionState::Running:state="Running";++running;break;
    case SessionState::Paused:state="Paused";++paused;break;
    case SessionState::Stopped:state="Stopped";++stopped;break;
    case SessionState::Halted:state="Halted";++halted;break;
    case SessionState::Faulted:state="Faulted";++faulted;faultLines<<QString("%1: %2").arg(page->displayName()).arg(page->faultDetail());break;
   }
   totalRam+=info.ramBytes;totalDisk+=page->attachedDiskCapacityBytes();
   const QString values[]={page->displayName(),state,QString::number(info.pc),QString::number(info.instructions),
    QString::number(page->guestInstructionsPerSecond(),'f',1),
    QString::number(page->peakGuestInstructionsPerSecond(),'f',1),
    QString("%1 B").arg(page->nonZeroRamContentBytes()),
    QString::number(static_cast<double>(info.ramBytes)/1024.0,'f',1)+" KiB",
    QString::number(page->attachedDiskCount()),
    QString::number(static_cast<double>(page->attachedDiskCapacityBytes())/(1024.0*1024.0),'f',1)+" MiB"};
   for(int col=0;col<10;++col)overview->setItem(row,col,new QTableWidgetItem(values[col]));
  }
  summary->setText(QString("%1 session(s)  |  %2 running  |  %3 paused  |  %4 halted  |  %5 stopped  |  RAM capacity %6 KiB  |  disk capacity %7 MiB")
   .arg(tabs->count()).arg(running).arg(paused).arg(halted).arg(stopped)
   .arg(QString::number(static_cast<double>(totalRam)/1024.0,'f',1))
   .arg(QString::number(static_cast<double>(totalDisk)/(1024.0*1024.0),'f',1)));
  if(faulted>0){
   alert->setText(QString("FAULT ALERT: %1 VM session(s) faulted. Inspect the details below before resetting.").arg(faulted));
   alert->setStyleSheet("color: #b00020; font-weight: bold;");
   faultDetails->setText("Fault details:\\n"+faultLines.join("\\n"));
  }else{
   alert->clear();alert->setStyleSheet(QString());faultDetails->clear();
  }
  if(tabs->currentIndex()>=0){
   overview->setCurrentCell(tabs->currentIndex(),0);
   auto*selected=static_cast<SessionPage*>(tabs->widget(tabs->currentIndex()));
   const auto selectedInfo=selected->overviewInfo();
   const double ramPercent=selectedInfo.ramBytes?100.0*static_cast<double>(selected->nonZeroRamContentBytes())/static_cast<double>(selectedInfo.ramBytes):0.0;
   performanceSummary->setText(QString("%1  |  Guest throughput: %2 instructions/s  |  Peak: %3 instructions/s  |  Non-zero RAM content: %4 / %5 bytes (%6%)")
    .arg(selected->displayName())
    .arg(QString::number(selected->guestInstructionsPerSecond(),'f',1))
    .arg(QString::number(selected->peakGuestInstructionsPerSecond(),'f',1))
    .arg(selected->nonZeroRamContentBytes()).arg(selectedInfo.ramBytes)
    .arg(QString::number(ramPercent,'f',1)));
   performanceTrend->setText(QString("Guest instruction throughput history  (oldest → newest): %1\\nNon-zero RAM content history  (percent of RAM capacity; not allocator usage): %2")
    .arg(selected->guestRateTrend()).arg(selected->ramContentTrend()));
  }else{
   performanceSummary->setText("No VM session selected.");performanceTrend->clear();
  }
 };
 auto invokeSelected=[this,overview,findPage,refreshOverview](auto action){
  const int row=overview->currentRow();
  if(row<0){QMessageBox::information(this,"VM control center","Select a VM session first.");return;}
  auto*item=overview->item(row,0);auto*page=item?findPage(item->text()):nullptr;
  if(!page){QMessageBox::warning(this,"VM control center","The selected VM session is no longer available.");return;}
  try{action(*page);(*refreshOverview)();}
  catch(const std::exception&e){QMessageBox::warning(this,"VM control center",QString::fromStdString(e.what()));}
 };
 connect(startButton,&QPushButton::clicked,this,[invokeSelected]{invokeSelected([](SessionPage&page){page.controlStart();});});
 connect(pauseButton,&QPushButton::clicked,this,[invokeSelected]{invokeSelected([](SessionPage&page){page.controlPause();});});
 connect(stopButton,&QPushButton::clicked,this,[invokeSelected]{invokeSelected([](SessionPage&page){page.controlStop();});});
 connect(resetButton,&QPushButton::clicked,this,[invokeSelected]{invokeSelected([](SessionPage&page){page.controlReset();});});
 connect(overview,&QTableWidget::cellClicked,this,[tabs](int row,int){if(row>=0&&row<tabs->count())tabs->setCurrentIndex(row);});
 connect(tabs,&QTabWidget::currentChanged,this,[refreshOverview](int){(*refreshOverview)();});
 auto*poll=new QTimer(this);poll->setInterval(500);connect(poll,&QTimer::timeout,this,[refreshOverview]{(*refreshOverview)();});poll->start();

 auto nextId=std::make_shared<int>(1);auto sessionsRoot=WorkspacePaths::discover().root/"sessions";std::vector<std::string> savedNames;
 if(std::filesystem::exists(sessionsRoot)){for(const auto&entry:std::filesystem::directory_iterator(sessionsRoot)){
  if(!entry.is_directory())continue;auto name=entry.path().filename().string();
  if(!name.empty()&&std::all_of(name.begin(),name.end(),[](unsigned char c){return std::isalnum(c)||c==' '||c=='-'||c=='_';}))savedNames.push_back(name);
 }}
 std::sort(savedNames.begin(),savedNames.end());
 for(const auto&name:savedNames){createNamed(QString::fromStdString(name));
  if(name.rfind("VM ",0)==0){try{*nextId=std::max(*nextId,std::stoi(name.substr(3))+1);}catch(...){}}
 }
 if(savedNames.empty())createNamed("VM 1");
 connect(add,&QPushButton::clicked,this,[createNamed,nextId]{createNamed(QString("VM %1").arg((*nextId)++));});
 connect(remove,&QPushButton::clicked,this,[tabs,refreshOverview]{if(tabs->count()){auto*w=tabs->currentWidget();tabs->removeTab(tabs->currentIndex());w->deleteLater();(*refreshOverview)();}});
 (*refreshOverview)();
}
}
