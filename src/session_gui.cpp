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
#include <QFormLayout>
#include <QProgressBar>
#include <QTableWidget>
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
  auto* telemetry=new QGroupBox("Live session telemetry");auto* telemetryLayout=new QHBoxLayout(telemetry);
  auto* execution=new QGroupBox("Execution");auto* executionForm=new QFormLayout(execution);stateLabel_=new QLabel("Ready");pcLabel_=new QLabel("0");instructionLabel_=new QLabel("0");registerLabel_=new QLabel("A 0 | B 0");executionForm->addRow("State",stateLabel_);executionForm->addRow("Program counter",pcLabel_);executionForm->addRow("Instructions",instructionLabel_);executionForm->addRow("Registers",registerLabel_);
  auto* throughput=new QGroupBox("Guest CPU");auto* throughputForm=new QFormLayout(throughput);rateLabel_=new QLabel("0 instr/s");stackLabel_=new QLabel("0");throughputForm->addRow("Observed throughput",rateLabel_);throughputForm->addRow("Stack depth",stackLabel_);
  auto* ram=new QGroupBox("RAM contents");auto* ramLayout=new QVBoxLayout(ram);ramMeter_=new QProgressBar;ramMeter_->setRange(0,100);ramMeter_->setFormat("%p% non-zero");ramLabel_=new QLabel("0 non-zero bytes");ramLayout->addWidget(ramMeter_);ramLayout->addWidget(ramLabel_);
  telemetryLayout->addWidget(execution,2);telemetryLayout->addWidget(throughput,1);telemetryLayout->addWidget(ram,1);root->addWidget(telemetry);
  auto* split=new QHBoxLayout; editor_=new QPlainTextEdit;editor_->setPlainText("LOAD A, 19\nLOAD B, 23\nADD A, B\nOUT A, 1\nHALT\n");
  output_=new QTextEdit;output_->setReadOnly(true);memory_=new QTextEdit;memory_->setReadOnly(true);memory_->setMaximumWidth(260);
  auto* right=new QVBoxLayout;right->addWidget(new QLabel("Console"));right->addWidget(output_);right->addWidget(new QLabel("RAM preview"));right->addWidget(memory_);
  split->addWidget(editor_,2);split->addLayout(right,1);root->addLayout(split,1);
  diskTable_=new QTableWidget(0,4);diskTable_->setHorizontalHeaderLabels({"Device","Image","Capacity","State"});diskTable_->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);diskTable_->setMaximumHeight(150);root->addWidget(diskTable_);
  status_=new QLabel("Ready");root->addWidget(status_);
  timer_.setInterval(15);connect(&timer_,&QTimer::timeout,this,[this]{tick();});
  telemetryTimer_.setInterval(250);connect(&telemetryTimer_,&QTimer::timeout,this,[this]{sampleTelemetry();});telemetryTimer_.start();resetTelemetrySample();refreshTelemetry();
  connect(start,&QPushButton::clicked,this,[this]{try{if(!loaded_){manager_.loadAssembly(id_,editor_->toPlainText().toStdString());loaded_=true;}manager_.start(id_);autoRun_=true;timer_.start();resetTelemetrySample();refreshTelemetry();status_->setText("Running");}catch(const std::exception&e){error(e.what());}});
  connect(pause,&QPushButton::clicked,this,[this]{try{autoRun_=false;timer_.stop();manager_.pause(id_);refreshTelemetry();status_->setText("Paused");}catch(const std::exception&e){error(e.what());}});
  connect(resume,&QPushButton::clicked,this,[this]{try{manager_.resume(id_);autoRun_=true;timer_.start();resetTelemetrySample();refreshTelemetry();status_->setText("Resumed");}catch(const std::exception&e){error(e.what());}});
  connect(step,&QPushButton::clicked,this,[this]{try{if(!loaded_){manager_.loadAssembly(id_,editor_->toPlainText().toStdString());loaded_=true;}std::ostringstream capture;auto*old=std::cout.rdbuf(capture.rdbuf());try{manager_.step(id_);}catch(...){std::cout.rdbuf(old);throw;}std::cout.rdbuf(old);if(!capture.str().empty())output_->append(QString::fromStdString(capture.str()));refresh();}catch(const std::exception&e){error(e.what());}});
  connect(reset,&QPushButton::clicked,this,[this]{try{autoRun_=false;timer_.stop();manager_.reset(id_);loaded_=true;output_->clear();resetTelemetrySample();refresh();refreshTelemetry();status_->setText("Reset");}catch(const std::exception&e){error(e.what());}});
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
 ~SessionPage() override {timer_.stop();persistenceTimer_.stop();try{for(auto&[id,d]:disks_)d.disk->flush();persistSession();}catch(...){}}
private:
 std::filesystem::path sessionDirectory()const{auto safe=name_;safe.replace(QChar('/'),QChar('_'));safe.replace(QChar('\\'),QChar('_'));return WorkspacePaths::discover().root/"sessions"/safe.toStdString();}
 void restoreSession(){try{auto dir=sessionDirectory();std::filesystem::path generation;auto valid=[&](const std::filesystem::path&candidate){try{std::ifstream m(candidate/"manifest.txt");std::string magic,kind;int version=0;m>>magic>>version;if(!m||magic!="NEXA_SESSION"||version!=1)return false;std::map<std::string,std::pair<uintmax_t,uint64_t>>expected;while(m>>kind){if(kind!="FILE")return false;std::string name;uintmax_t size;uint64_t hash;m>>std::quoted(name)>>size>>hash;if(!m||(name!="session.vm"&&name!="session.asm"&&name!="devices.txt")||expected.contains(name))return false;expected.emplace(name,std::make_pair(size,hash));}if(expected.size()!=3)return false;for(const auto&[name,meta]:expected){auto file=candidate/name;if(!std::filesystem::exists(file)||std::filesystem::file_size(file)!=meta.first||fileChecksum(file)!=meta.second)return false;}return true;}catch(...){return false;}};std::ifstream pointer(dir/"CURRENT");std::string current;if(pointer>>current&&current.rfind("generation-",0)==0){auto candidate=dir/current;if(valid(candidate))generation=candidate;}if(std::filesystem::exists(dir)){std::vector<std::filesystem::path>candidates;for(const auto&e:std::filesystem::directory_iterator(dir))if(e.is_directory()&&e.path().filename().string().rfind("generation-",0)==0)candidates.push_back(e.path());std::sort(candidates.rbegin(),candidates.rend());for(const auto&candidate:candidates)if(valid(candidate)){generation=candidate;break;}}if(!generation.empty()){manager_.loadSnapshot(id_,(generation/"session.vm").string());loaded_=true;std::ifstream source(generation/"session.asm");std::ostringstream sourceText;sourceText<<source.rdbuf();editor_->setPlainText(QString::fromStdString(sourceText.str()));std::ifstream devices(generation/"devices.txt");uint32_t device;std::size_t capacity;std::string path;while(devices>>device>>capacity>>std::quoted(path)){if(!std::filesystem::exists(path))continue;auto disk=std::make_unique<VirtualDisk>(path,capacity);disk->load();disks_.emplace(device,DiskEntry{std::move(disk),QString::fromStdString(path)});}status_->setText("Session recovered from verified generation");}else{auto state=dir/"session.vm";if(std::filesystem::exists(state)){manager_.loadSnapshot(id_,state.string());loaded_=true;}auto source=dir/"session.asm";if(std::filesystem::exists(source)){std::ifstream in(source);std::ostringstream text;text<<in.rdbuf();editor_->setPlainText(QString::fromStdString(text.str()));}auto devices=dir/"devices.txt";if(std::filesystem::exists(devices)){std::ifstream in(devices);uint32_t device;std::size_t capacity;std::string path;while(in>>device>>capacity>>std::quoted(path)){if(!std::filesystem::exists(path))continue;auto disk=std::make_unique<VirtualDisk>(path,capacity);disk->load();disks_.emplace(device,DiskEntry{std::move(disk),QString::fromStdString(path)});}}status_->setText("Session restored from legacy workspace");}refreshDisks();refresh();}catch(const std::exception&e){status_->setText(QString("Session recovery warning: %1").arg(e.what()));}}
 void persistSession(){for(auto&[id,d]:disks_)d.disk->flush();auto dir=sessionDirectory();std::filesystem::create_directories(dir);auto stamp=std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::system_clock::now().time_since_epoch()).count();std::string name="generation-"+std::to_string(stamp);auto staging=dir/(name+".tmp");auto generation=dir/name;std::filesystem::create_directories(staging);try{manager_.saveSnapshot(id_,(staging/"session.vm").string());{std::ofstream out(staging/"session.asm",std::ios::binary|std::ios::trunc);out<<editor_->toPlainText().toStdString();out.flush();if(!out)throw std::runtime_error("Cannot persist session source");}{std::ofstream out(staging/"devices.txt",std::ios::trunc);for(const auto&[device,d]:disks_)out<<device<<" "<<d.disk->size()<<" "<<std::quoted(d.path.toStdString())<<"\n";out.flush();if(!out)throw std::runtime_error("Cannot persist session device registry");}{std::ofstream m(staging/"manifest.txt",std::ios::trunc);m<<"NEXA_SESSION 1\n";for(const auto*fileName:{"session.vm","session.asm","devices.txt"}){auto file=staging/fileName;m<<"FILE "<<std::quoted(std::string(fileName))<<" "<<std::filesystem::file_size(file)<<" "<<fileChecksum(file)<<"\n";}m.flush();if(!m)throw std::runtime_error("Cannot persist session manifest");}std::filesystem::rename(staging,generation);auto temp=dir/"CURRENT.tmp";{std::ofstream pointer(temp,std::ios::trunc);pointer<<name<<"\n";pointer.flush();if(!pointer)throw std::runtime_error("Cannot write session generation pointer");}atomicReplaceFile(temp,dir/"CURRENT");}catch(...){std::error_code ignored;std::filesystem::remove_all(staging,ignored);throw;}}
 void error(const std::string&s){status_->setText("Error");QMessageBox::warning(this,"Nexa session",QString::fromStdString(s));}
 void enqueue(std::function<void()> task){ioQueue_.push_back(std::move(task));if(!timer_.isActive())timer_.start();}
 void submitGuestDiskRequest(){bool ok=false;int descriptor=QInputDialog::getInt(this,"Guest disk request","11-byte descriptor address:",0,0,65525,1,&ok);if(!ok)return;int vector=QInputDialog::getInt(this,"Guest disk request","Completion interrupt vector:",9,0,255,1,&ok);if(!ok)return;int handler=QInputDialog::getInt(this,"Guest disk request","Guest interrupt handler PC:",0,0,65535,1,&ok);if(!ok)return;try{auto&vm=manager_.machine(id_);vm.setInterruptVector(static_cast<uint8_t>(vector),static_cast<uint16_t>(handler));auto request=guestDiskQueue_.submit(vm,0,static_cast<uint16_t>(descriptor),static_cast<uint8_t>(vector));status_->setText(QString("Guest disk request %1 queued").arg(request.requestId));if(!timer_.isActive())timer_.start();}catch(const std::exception&e){error(e.what());}}
 void processGuestDiskRequest(){auto pending=guestDiskQueue_.pop();if(!pending)return;const auto&r=*pending;auto&vm=manager_.machine(id_);auto it=disks_.find(r.device);if(it==disks_.end())throw std::runtime_error("Guest request references an unattached disk");auto&disk=*it->second.disk;if(r.sector>=disk.size()/512)throw std::out_of_range("Guest disk sector outside image");if(r.write){std::vector<uint8_t>data(512);for(std::size_t i=0;i<512;++i)data[i]=vm.readMemory(static_cast<uint16_t>(r.buffer+i));disk.write(static_cast<std::size_t>(r.sector)*512,data);}else{auto data=disk.read(static_cast<std::size_t>(r.sector)*512,512);for(std::size_t i=0;i<512;++i)vm.writeMemory(static_cast<uint16_t>(r.buffer+i),data[i]);}vm.triggerInterrupt(r.interruptVector);status_->setText(QString("Guest disk request %1 completed").arg(r.requestId));}
 void attachDisk(){QString path=QFileDialog::getSaveFileName(this,"Attach or create disk image",QString(),"Disk images (*.disk *.img);;All files (*)");if(path.isEmpty())return;bool ok=false;int mib=QInputDialog::getInt(this,"Disk capacity","Capacity (MiB):",16,1,128,1,&ok);if(!ok)return;uint32_t device=0;while(disks_.contains(device))++device;const auto capacity=static_cast<std::size_t>(mib)*1024*1024;enqueue([this,path,capacity,device]{auto disk=std::make_unique<VirtualDisk>(path.toStdString(),capacity);disk->load();disk->flush();disks_.emplace(device,DiskEntry{std::move(disk),path});refreshDisks();status_->setText(QString("Device %1 attached").arg(device));});}
 void detachDisk(){if(disks_.empty())return;QStringList options;for(const auto&[id,d]:disks_)options<<QString::number(id)+" — "+d.path;bool ok=false;QString choice=QInputDialog::getItem(this,"Detach disk","Device:",options,0,false,&ok);if(!ok)return;bool flushFirst=QMessageBox::question(this,"Detach disk","Flush pending image changes before detaching?")==QMessageBox::Yes;uint32_t id=choice.section(' ',0,0).toUInt();if(guestDiskQueue_.hasDevice(0,id)){error("Cannot detach a disk while guest requests for that device are pending");return;}enqueue([this,id,flushFirst]{auto it=disks_.find(id);if(it==disks_.end())return;if(flushFirst)it->second.disk->flush();disks_.erase(it);refreshDisks();status_->setText(QString("Device %1 detached").arg(id));});}
 void refreshDisks(){diskTable_->setRowCount(static_cast<int>(disks_.size()));int row=0;for(const auto&[id,d]:disks_){diskTable_->setItem(row,0,new QTableWidgetItem(QString::number(id)));diskTable_->setItem(row,1,new QTableWidgetItem(QFileInfo(d.path).fileName()));diskTable_->setItem(row,2,new QTableWidgetItem(QString::number(d.disk->size())+" bytes"));diskTable_->setItem(row,3,new QTableWidgetItem("Attached"));++row;}}
 void snapshot(bool save){QString base=QFileDialog::getExistingDirectory(this,save?"Snapshot destination":"Snapshot directory");if(base.isEmpty())return;QString safeName=name_;safeName.replace('/','_');const QString stem=QDir(base).filePath(safeName);enqueue([this,stem,save]{const auto bundle=std::filesystem::path(stem.toStdString());const auto vmFile=std::filesystem::path((stem+".vm").toStdString());const auto manifest=bundle/"manifest.txt";const auto rollback=bundle.string()+".rollback";try{if(save){for(const auto&[id,d]:disks_)d.disk->flush();manager_.saveSnapshot(id_,vmFile.string());std::filesystem::create_directories(bundle);for(const auto&[id,d]:disks_)std::filesystem::copy_file(d.path.toStdString(),bundle/("device-"+std::to_string(id)+".disk"),std::filesystem::copy_options::overwrite_existing);std::ofstream out(manifest,std::ios::trunc);if(!out)throw std::runtime_error("Cannot create snapshot manifest");out<<"NEXA_BUNDLE 1\nVM "<<std::filesystem::file_size(vmFile)<<" "<<fileChecksum(vmFile)<<"\n";for(const auto&[id,d]:disks_){auto path=bundle/("device-"+std::to_string(id)+".disk");out<<"DISK "<<id<<" "<<std::filesystem::file_size(path)<<" "<<fileChecksum(path)<<"\n";}out.close();if(!out)throw std::runtime_error("Failed writing snapshot manifest");}else{std::ifstream in(manifest);std::string magic;int version=0;in>>magic>>version;if(!in||magic!="NEXA_BUNDLE"||version!=1)throw std::runtime_error("Invalid or unsupported snapshot manifest");std::map<uint32_t,std::pair<uintmax_t,uint64_t>> expected;std::string kind;uintmax_t vmSize=0;uint64_t vmHash=0;in>>kind>>vmSize>>vmHash;if(!in||kind!="VM"||!std::filesystem::exists(vmFile)||std::filesystem::file_size(vmFile)!=vmSize||fileChecksum(vmFile)!=vmHash)throw std::runtime_error("VM snapshot checksum or size mismatch");while(in>>kind){if(kind!="DISK")throw std::runtime_error("Unknown snapshot manifest record");uint32_t device;uintmax_t size;uint64_t hash;in>>device>>size>>hash;if(!in||expected.contains(device))throw std::runtime_error("Invalid disk manifest record");expected.emplace(device,std::make_pair(size,hash));}if(expected.size()!=disks_.size())throw std::runtime_error("Attached disk set does not match snapshot");for(const auto&[id,d]:disks_){auto it=expected.find(id);auto path=bundle/("device-"+std::to_string(id)+".disk");if(it==expected.end()||!std::filesystem::exists(path)||std::filesystem::file_size(path)!=it->second.first||fileChecksum(path)!=it->second.second)throw std::runtime_error("Disk snapshot checksum or size mismatch for device "+std::to_string(id));}std::filesystem::remove_all(rollback);std::filesystem::create_directories(rollback);auto rollbackVm=std::filesystem::path(rollback)/"current.vm";manager_.saveSnapshot(id_,rollbackVm.string());for(const auto&[id,d]:disks_)std::filesystem::copy_file(d.path.toStdString(),std::filesystem::path(rollback)/("device-"+std::to_string(id)+".disk"),std::filesystem::copy_options::overwrite_existing);try{for(auto&[id,d]:disks_){auto source=bundle/("device-"+std::to_string(id)+".disk");std::filesystem::copy_file(source,d.path.toStdString(),std::filesystem::copy_options::overwrite_existing);d.disk->load();}manager_.loadSnapshot(id_,vmFile.string());loaded_=true;refresh();}catch(...){for(auto&[id,d]:disks_){auto backup=std::filesystem::path(rollback)/("device-"+std::to_string(id)+".disk");std::filesystem::copy_file(backup,d.path.toStdString(),std::filesystem::copy_options::overwrite_existing);d.disk->load();}manager_.loadSnapshot(id_,rollbackVm.string());throw;}std::filesystem::remove_all(rollback);}status_->setText(save?"VM + disk snapshot saved and verified":"VM + disk snapshot restored with checksum validation");}catch(const std::exception&e){error(e.what());}});}
 void tick(){try{if(!ioQueue_.empty()){auto task=std::move(ioQueue_.front());ioQueue_.pop_front();task();}else if(!guestDiskQueue_.empty()){try{processGuestDiskRequest();}catch(const std::exception&e){status_->setText(QString("Guest disk request failed: %1").arg(e.what()));}}if(autoRun_){auto info=manager_.info(id_);if(info.state==SessionState::Paused)manager_.resume(id_);std::ostringstream capture;auto*old=std::cout.rdbuf(capture.rdbuf());try{manager_.run(id_,1);}catch(...){std::cout.rdbuf(old);throw;}std::cout.rdbuf(old);auto produced=capture.str();if(!produced.empty())output_->append(QString::fromStdString(produced));refresh();if(manager_.info(id_).state==SessionState::Halted){autoRun_=false;status_->setText("Halted");}else if(manager_.machine(id_).hasBreakpoint(manager_.info(id_).pc)){autoRun_=false;status_->setText(QString("Breakpoint at %1").arg(manager_.info(id_).pc));}}if(ioQueue_.empty()&&guestDiskQueue_.empty()&&!autoRun_)timer_.stop();refreshTelemetry();}catch(const std::exception&e){autoRun_=false;timer_.stop();error(e.what());refreshTelemetry();}}
 void resetTelemetrySample(){const auto&vm=manager_.machine(id_);sampleInstructions_=vm.instructionsExecuted();sampleTime_=std::chrono::steady_clock::now();if(rateLabel_)rateLabel_->setText("0 instr/s");}
 void sampleTelemetry(){const auto&vm=manager_.machine(id_);const auto now=std::chrono::steady_clock::now();const auto count=vm.instructionsExecuted();const double seconds=std::chrono::duration<double>(now-sampleTime_).count();const auto delta=count>=sampleInstructions_?count-sampleInstructions_:0;if(rateLabel_&&seconds>0.0)rateLabel_->setText(QString("%1 instr/s").arg(static_cast<double>(delta)/seconds,0,'f',0));sampleInstructions_=count;sampleTime_=now;refreshTelemetry();}
 void refreshTelemetry(){if(!stateLabel_)return;const auto info=manager_.info(id_);const auto&vm=manager_.machine(id_);QString state;switch(info.state){case SessionState::Ready:state="Ready";break;case SessionState::Running:state="Running";break;case SessionState::Paused:state="Paused";break;case SessionState::Stopped:state="Stopped";break;case SessionState::Halted:state="Halted";break;case SessionState::Faulted:state="Faulted";break;}stateLabel_->setText(state);pcLabel_->setText(QString("%1 / %2").arg(info.pc).arg(vm.programSize()));instructionLabel_->setText(QString::number(info.instructions));registerLabel_->setText(QString("A %1 | B %2").arg(vm.accumulator()).arg(vm.secondRegister()));stackLabel_->setText(QString::number(vm.stackDepth()));std::size_t nonZero=0;for(std::size_t a=0;a<vm.ramSize();++a)if(vm.readMemory(static_cast<uint16_t>(a))!=0)++nonZero;const auto capacity=vm.ramSize();ramMeter_->setValue(capacity?static_cast<int>((nonZero*100)/capacity):0);ramLabel_->setText(QString("%1 non-zero / %2 bytes (content indicator)").arg(nonZero).arg(capacity));}
 void refresh(){const auto&vm=manager_.machine(id_);QString text;for(std::size_t a=0;a<std::min<std::size_t>(128,vm.ramSize());a+=16){text+=QString("%1: ").arg(a,4,16,QChar('0'));for(std::size_t j=0;j<16&&a+j<vm.ramSize();++j)text+=QString("%1 ").arg(vm.readMemory(static_cast<uint16_t>(a+j)),2,16,QChar('0'));text+='\n';}memory_->setPlainText(text.toUpper());status_->setText(QString("PC=%1  A=%2  B=%3  Instructions=%4").arg(vm.programCounter()).arg(vm.accumulator()).arg(vm.secondRegister()).arg(vm.instructionsExecuted()));}
 SessionManager manager_;QString name_;std::string id_;QTimer timer_,persistenceTimer_,telemetryTimer_;std::chrono::steady_clock::time_point sampleTime_{};std::size_t sampleInstructions_{0};QLabel*stateLabel_{};QLabel*pcLabel_{};QLabel*instructionLabel_{};QLabel*registerLabel_{};QLabel*rateLabel_{};QLabel*stackLabel_{};QLabel*ramLabel_{};QProgressBar*ramMeter_{};QPlainTextEdit*editor_{};QTextEdit*output_{};QTextEdit*memory_{};QLabel*status_{};QTableWidget*diskTable_{};std::map<uint32_t,DiskEntry>disks_;std::deque<std::function<void()>>ioQueue_;GuestDiskQueue guestDiskQueue_;bool loaded_{false},autoRun_{false};
};
}
SessionWorkspace::SessionWorkspace(QWidget*parent):QWidget(parent){
 auto*layout=new QVBoxLayout(this);auto*bar=new QHBoxLayout;auto*tabs=new QTabWidget;
 auto*add=new QPushButton("New VM session");auto*remove=new QPushButton("Close session");
 bar->addWidget(add);bar->addWidget(remove);bar->addStretch();layout->addLayout(bar);layout->addWidget(tabs);
 auto createNamed=[tabs](const QString&name){tabs->addTab(new SessionPage(name),name);tabs->setCurrentIndex(tabs->count()-1);};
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
 connect(remove,&QPushButton::clicked,this,[tabs]{if(tabs->count()){auto*w=tabs->currentWidget();tabs->removeTab(tabs->currentIndex());w->deleteLater();}});
}
}
