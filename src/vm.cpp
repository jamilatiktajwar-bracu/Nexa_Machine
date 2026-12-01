#include "nexa/vm.hpp"
#include <algorithm>
#include <fstream>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <utility>
namespace nexa {
VM::VM(std::size_t n):ram_(n,0),framebuffer_(ScreenWidth*ScreenHeight,0){if(!n||n>65536)throw std::invalid_argument("RAM must be 1..65536 bytes");}
void VM::loadProgram(std::vector<Instruction>p){program_=std::move(p);reset();}
void VM::setProgramCounter(std::uint16_t a){if(a>=program_.size())throw std::out_of_range("Program entry outside code");pc_=a;}
void VM::reset(){pc_=0;currentInstruction_=0;a_=b_=0;std::fill(ram_.begin(),ram_.end(),0);stack_.clear();keyboard_.clear();deviceOutput_.clear();std::fill(framebuffer_.begin(),framebuffer_.end(),0);graphicsX_=graphicsY_=0;graphicsColor_=1;watchpointHit_=false;halted_=false;zeroFlag_=false;retryInstruction_=false;privilegeMode_=PrivilegeMode::User;instructionCount_=0;}
std::uint8_t VM::readMemory(std::uint16_t a)const{if(a>=ram_.size()&&!memoryReader_)return 0;return memoryReader_?memoryReader_(a):ram_[a];}
void VM::writeMemory(std::uint16_t a,std::uint8_t v){if(a>=ram_.size()&&!memoryWriter_)throw std::out_of_range("RAM address out of range");if(memoryWriter_)memoryWriter_(a,v);else ram_[a]=v;if(watchpointEnabled_&&a==watchedAddress_)watchpointHit_=true;}
void VM::setWatchpoint(std::uint16_t a){if(a>=ram_.size())throw std::out_of_range("Watchpoint address outside RAM");watchedAddress_=a;watchpointEnabled_=true;watchpointHit_=false;}
void VM::clearWatchpoint(std::uint16_t a){if(watchpointEnabled_&&watchedAddress_==a)watchpointEnabled_=false;watchpointHit_=false;}
bool VM::pixel(std::size_t x,std::size_t y)const noexcept{return x<ScreenWidth&&y<ScreenHeight&&framebuffer_[y*ScreenWidth+x]!=0;}
void VM::drawPixel(std::size_t x,std::size_t y,bool white)noexcept{if(x<ScreenWidth&&y<ScreenHeight)framebuffer_[y*ScreenWidth+x]=white?1:0;}
void VM::run(std::size_t budget){std::size_t start=instructionCount_;while(!halted_){if(hasBreakpoint(pc_)||watchpointHit_)return;if(instructionCount_-start>=budget)throw std::runtime_error("Instruction budget exceeded; possible infinite loop");step();}}
bool VM::stepInstruction(){if(halted_)return false;step();return !halted_;}
void VM::queueKeyboardInput(const std::string& text){for(unsigned char ch:text)keyboard_.push_back(ch);}
void VM::setBreakpoint(std::size_t a){breakpoints_.insert(a);}
void VM::clearBreakpoint(std::size_t a){breakpoints_.erase(a);}
void VM::clearBreakpoints(){breakpoints_.clear();}
bool VM::hasBreakpoint(std::size_t a)const{return breakpoints_.contains(a);}
void VM::setInterruptVector(std::uint8_t v,std::uint16_t a){if(a>=program_.size())throw std::out_of_range("Interrupt handler outside program");interruptVectors_[v]=a;}
void VM::triggerInterrupt(std::uint8_t v){auto it=interruptVectors_.find(v);if(it==interruptVectors_.end())throw std::runtime_error("Unhandled interrupt vector");if(stack_.size()>=StackLimit)throw std::runtime_error("Stack overflow");stack_.push_back(static_cast<std::uint16_t>(pc_));pc_=it->second;halted_=false;}
void VM::saveState(const std::string& path) const {
    // Host syscall callbacks are synchronous and their continuation cannot be
    // reconstructed from a VM image. Only persist at a quiescent instruction
    // boundary, never in the middle of a privileged callback or retry.
    if (privilegeMode_ != PrivilegeMode::User || retryInstruction_)
        throw std::logic_error("Cannot snapshot while a syscall callback or instruction retry is active");

    constexpr std::uint64_t MaxKeyboardSnapshotBytes = 1024 * 1024;
    constexpr std::uint32_t MaxSnapshotBreakpoints = 65536;

    // Validate every in-memory invariant before opening the destination. Opening
    // with truncation first would destroy a previous checkpoint when validation
    // later rejects an oversized queue or stale debug metadata.
    const auto outputSize = static_cast<std::uint64_t>(deviceOutput_.size());
    if (outputSize > static_cast<std::uint64_t>(std::numeric_limits<std::streamsize>::max()))
        throw std::runtime_error("Console output is too large to snapshot");
    if (keyboard_.size() > MaxKeyboardSnapshotBytes)
        throw std::runtime_error("Keyboard queue is too large to snapshot");
    if (ram_.empty() || ram_.size() > 65536 || program_.size() > 65535 ||
        stack_.size() > StackLimit)
        throw std::runtime_error("VM dimensions exceed the snapshot format limits");
    if (pc_ > program_.size() || pc_ > 65535 ||
        (program_.empty() ? currentInstruction_ != 0 : currentInstruction_ >= program_.size()))
        throw std::runtime_error("VM instruction position is outside the snapshot program");
    if (graphicsColor_ > 1 ||
        (watchpointEnabled_ && watchedAddress_ >= ram_.size()))
        throw std::runtime_error("VM device or watchpoint state is invalid");
    if (breakpoints_.size() > MaxSnapshotBreakpoints)
        throw std::runtime_error("Too many breakpoints to snapshot");
    for (const auto address : breakpoints_) {
        if (address > 65535 || address >= program_.size())
            throw std::runtime_error("Breakpoint address is outside the snapshot program");
    }
    for (const auto& [vector, address] : interruptVectors_) {
        (void)vector;
        if (address >= program_.size())
            throw std::runtime_error("Interrupt vector is outside the snapshot program");
    }

    std::ofstream out(path, std::ios::binary);
    if (!out) throw std::runtime_error("Cannot write state file: " + path);

    const char magic[8] = {'N','E','X','A','S','T','0','5'};
    out.write(magic, sizeof(magic));
    auto put = [&](const auto& value) {
        out.write(reinterpret_cast<const char*>(&value), sizeof(value));
    };

    const std::uint32_t ram = static_cast<std::uint32_t>(ram_.size());
    const std::uint32_t prog = static_cast<std::uint32_t>(program_.size());
    const std::uint32_t stk = static_cast<std::uint32_t>(stack_.size());
    const std::uint64_t savedPc = pc_;
    const std::uint64_t savedCount = instructionCount_;
    const std::uint8_t savedHalted = halted_ ? 1 : 0;
    const std::uint8_t savedZero = zeroFlag_ ? 1 : 0;
    put(ram); put(prog); put(stk);
    put(a_); put(b_);
    put(savedPc); put(savedCount);
    put(savedHalted); put(savedZero);

    out.write(reinterpret_cast<const char*>(ram_.data()),
              static_cast<std::streamsize>(ram_.size()));
    out.write(reinterpret_cast<const char*>(framebuffer_.data()),
              static_cast<std::streamsize>(framebuffer_.size()));
    for (const auto& instruction : program_) {
        put(instruction.opcode);
        put(instruction.operand);
    }
    for (const auto value : stack_) put(value);

    put(outputSize);
    if (outputSize)
        out.write(deviceOutput_.data(), static_cast<std::streamsize>(outputSize));

    const auto keyboardSize = static_cast<std::uint64_t>(keyboard_.size());
    put(keyboardSize);
    for (const auto value : keyboard_) put(value);

    put(graphicsX_);
    put(graphicsY_);
    put(graphicsColor_);
    const auto mode = static_cast<std::uint8_t>(privilegeMode_);
    const std::uint8_t watchpointEnabled = watchpointEnabled_ ? 1 : 0;
    const std::uint8_t watchpointHit = watchpointHit_ ? 1 : 0;
    const std::uint8_t retryInstruction = retryInstruction_ ? 1 : 0;
    put(mode);
    put(watchpointEnabled);
    put(watchpointHit);
    put(retryInstruction);
    put(watchedAddress_);

    const auto currentInstruction = static_cast<std::uint64_t>(currentInstruction_);
    put(currentInstruction);

    const auto breakpointCount = static_cast<std::uint32_t>(breakpoints_.size());
    put(breakpointCount);
    for (const auto address : breakpoints_) {
        const auto savedAddress = static_cast<std::uint64_t>(address);
        put(savedAddress);
    }

    const auto interruptCount = static_cast<std::uint32_t>(interruptVectors_.size());
    put(interruptCount);
    for (const auto& [vector, address] : interruptVectors_) {
        put(vector);
        put(address);
    }

    if (!out) throw std::runtime_error("Failed writing state");
}

void VM::loadState(const std::string& path) {
    constexpr std::uint64_t MaxKeyboardSnapshotBytes = 1024 * 1024;
    constexpr std::uint32_t MaxSnapshotBreakpoints = 65536;
    constexpr std::uint32_t MaxSnapshotInterruptVectors = 256;

    std::ifstream in(path, std::ios::binary);
    if (!in) throw std::runtime_error("Cannot open state file: " + path);
    char magic[8];
    in.read(magic, sizeof(magic));
    if (!in) throw std::runtime_error("Invalid Nexa state file");

    const std::string stateVersion(magic, sizeof(magic));
    const bool hasExtendedState = stateVersion == "NEXAST05";
    const bool hasSerializedOutput = hasExtendedState || stateVersion == "NEXAST04";
    if (!hasSerializedOutput && stateVersion != "NEXAST03")
        throw std::runtime_error("Invalid Nexa state file");

    auto get = [&](auto& value) {
        in.read(reinterpret_cast<char*>(&value), sizeof(value));
        if (!in) throw std::runtime_error("Truncated state file");
    };

    std::uint32_t ram = 0, prog = 0, stk = 0;
    std::uint8_t newA = 0, newB = 0, newHalted = 0, newZero = 0;
    std::uint64_t newPc = 0, newInstructionCount = 0;
    get(ram); get(prog); get(stk);
    get(newA); get(newB);
    get(newPc); get(newInstructionCount);
    get(newHalted); get(newZero);
    if (ram == 0 || ram > 65536 || prog > 65535 || stk > StackLimit ||
        newPc > prog || newHalted > 1 || newZero > 1)
        throw std::runtime_error("Invalid state metadata");

    std::vector<std::uint8_t> newRam(ram);
    in.read(reinterpret_cast<char*>(newRam.data()),
            static_cast<std::streamsize>(newRam.size()));
    if (!in) throw std::runtime_error("Truncated RAM in state");

    std::vector<std::uint8_t> newFramebuffer(ScreenWidth * ScreenHeight);
    in.read(reinterpret_cast<char*>(newFramebuffer.data()),
            static_cast<std::streamsize>(newFramebuffer.size()));
    if (!in) throw std::runtime_error("Truncated framebuffer");

    std::vector<Instruction> newProgram;
    newProgram.reserve(prog);
    for (std::uint32_t index = 0; index < prog; ++index) {
        Instruction instruction;
        get(instruction.opcode);
        get(instruction.operand);
        if (static_cast<unsigned>(instruction.opcode) >
            static_cast<unsigned>(Opcode::Halt))
            throw std::runtime_error("Invalid opcode in state");
        newProgram.push_back(instruction);
    }

    std::vector<std::uint16_t> newStack;
    newStack.reserve(stk);
    for (std::uint32_t index = 0; index < stk; ++index) {
        std::uint16_t value = 0;
        get(value);
        newStack.push_back(value);
    }

    std::string newDeviceOutput;
    if (hasSerializedOutput) {
        std::uint64_t outputSize = 0;
        get(outputSize);
        if (outputSize > static_cast<std::uint64_t>(std::numeric_limits<std::size_t>::max()) ||
            outputSize > static_cast<std::uint64_t>(std::numeric_limits<std::streamsize>::max()))
            throw std::runtime_error("Invalid console output size in state");
        newDeviceOutput.resize(static_cast<std::size_t>(outputSize));
        if (outputSize) {
            in.read(newDeviceOutput.data(), static_cast<std::streamsize>(outputSize));
            if (!in) throw std::runtime_error("Truncated console output in state");
        }
    }

    std::deque<std::uint8_t> newKeyboard;
    std::uint8_t newGraphicsX = 0, newGraphicsY = 0, newGraphicsColor = 1;
    std::uint8_t newPrivilegeMode = static_cast<std::uint8_t>(PrivilegeMode::User);
    std::uint8_t newWatchpointEnabled = 0, newWatchpointHit = 0, newRetryInstruction = 0;
    std::uint16_t newWatchedAddress = 0;
    std::uint64_t newCurrentInstruction = 0;
    std::set<std::size_t> newBreakpoints;
    std::map<std::uint8_t, std::uint16_t> newInterruptVectors;

    if (hasExtendedState) {
        std::uint64_t keyboardSize = 0;
        get(keyboardSize);
        if (keyboardSize > MaxKeyboardSnapshotBytes)
            throw std::runtime_error("Invalid keyboard queue size in state");
        for (std::uint64_t index = 0; index < keyboardSize; ++index) {
            std::uint8_t value = 0;
            get(value);
            newKeyboard.push_back(value);
        }

        get(newGraphicsX);
        get(newGraphicsY);
        get(newGraphicsColor);
        get(newPrivilegeMode);
        get(newWatchpointEnabled);
        get(newWatchpointHit);
        get(newRetryInstruction);
        get(newWatchedAddress);
        get(newCurrentInstruction);

        if (newGraphicsColor > 1 ||
            newPrivilegeMode > static_cast<std::uint8_t>(PrivilegeMode::Kernel) ||
            newWatchpointEnabled > 1 || newWatchpointHit > 1 ||
            newRetryInstruction > 1 ||
            newCurrentInstruction > 65535 ||
            (prog == 0 ? newCurrentInstruction != 0 : newCurrentInstruction >= prog) ||
            (newWatchpointEnabled && newWatchedAddress >= ram))
            throw std::runtime_error("Invalid extended VM state metadata");

        std::uint32_t breakpointCount = 0;
        get(breakpointCount);
        if (breakpointCount > MaxSnapshotBreakpoints || breakpointCount > prog)
            throw std::runtime_error("Invalid breakpoint count in state");
        for (std::uint32_t index = 0; index < breakpointCount; ++index) {
            std::uint64_t address = 0;
            get(address);
            if (address >= prog || address > 65535 ||
                !newBreakpoints.insert(static_cast<std::size_t>(address)).second)
                throw std::runtime_error("Invalid or duplicate breakpoint in state");
        }

        std::uint32_t interruptCount = 0;
        get(interruptCount);
        if (interruptCount > MaxSnapshotInterruptVectors)
            throw std::runtime_error("Invalid interrupt-vector count in state");
        for (std::uint32_t index = 0; index < interruptCount; ++index) {
            std::uint8_t vector = 0;
            std::uint16_t address = 0;
            get(vector);
            get(address);
            if (address >= prog || !newInterruptVectors.emplace(vector, address).second)
                throw std::runtime_error("Invalid or duplicate interrupt vector in state");
        }
    }

    char extra = 0;
    if (in.read(&extra, 1))
        throw std::runtime_error("Unexpected trailing state data");

    // Do not mutate the live VM until the entire file has passed validation.
    ram_ = std::move(newRam);
    framebuffer_ = std::move(newFramebuffer);
    program_ = std::move(newProgram);
    stack_ = std::move(newStack);
    deviceOutput_ = std::move(newDeviceOutput);
    keyboard_ = std::move(newKeyboard);
    graphicsX_ = newGraphicsX;
    graphicsY_ = newGraphicsY;
    graphicsColor_ = newGraphicsColor;
    privilegeMode_ = static_cast<PrivilegeMode>(newPrivilegeMode);
    watchpointEnabled_ = newWatchpointEnabled != 0;
    watchpointHit_ = newWatchpointHit != 0;
    retryInstruction_ = newRetryInstruction != 0;
    watchedAddress_ = newWatchedAddress;
    currentInstruction_ = static_cast<std::size_t>(newCurrentInstruction);
    breakpoints_ = std::move(newBreakpoints);
    interruptVectors_ = std::move(newInterruptVectors);
    a_ = newA;
    b_ = newB;
    pc_ = static_cast<std::size_t>(newPc);
    instructionCount_ = static_cast<std::size_t>(newInstructionCount);
    halted_ = newHalted != 0;
    zeroFlag_ = newZero != 0;
}
void VM::step(){
 if(pc_>=program_.size())throw std::runtime_error("Program counter beyond program; missing HALT?");
 currentInstruction_=pc_;
 if(instructionFetchGuard_){if(pc_>65535)throw std::runtime_error("Instruction address exceeds virtual address space");instructionFetchGuard_(static_cast<std::uint16_t>(pc_));}
 auto i=instructionReader_?instructionReader_(static_cast<std::uint16_t>(pc_)):program_[pc_];++pc_;++instructionCount_;
 switch(i.opcode){
 case Opcode::LoadImmediate:if(i.operand>255)throw std::runtime_error("Immediate overflow");a_=static_cast<std::uint8_t>(i.operand);zeroFlag_=a_==0;break;
 case Opcode::LoadBImmediate:if(i.operand>255)throw std::runtime_error("Immediate overflow");b_=static_cast<std::uint8_t>(i.operand);zeroFlag_=b_==0;break;
 case Opcode::Add:a_=static_cast<std::uint8_t>(a_+b_);zeroFlag_=a_==0;break;
 case Opcode::Sub:a_=static_cast<std::uint8_t>(a_-b_);zeroFlag_=a_==0;break;
 case Opcode::Inc:a_=static_cast<std::uint8_t>(a_+1);zeroFlag_=a_==0;break;
 case Opcode::Dec:a_=static_cast<std::uint8_t>(a_-1);zeroFlag_=a_==0;break;
 case Opcode::Compare:zeroFlag_=a_==b_;break;
 case Opcode::CompareImmediate:if(i.operand>255)throw std::runtime_error("Immediate overflow");zeroFlag_=a_==i.operand;break;
 case Opcode::Store:if(i.operand>=ram_.size()&&!memoryWriter_)throw std::runtime_error("RAM address out of range");writeMemory(i.operand,a_);break;
 case Opcode::Load:if(i.operand>=ram_.size()&&!memoryReader_)throw std::runtime_error("RAM address out of range");a_=readMemory(i.operand);zeroFlag_=a_==0;break;
 case Opcode::Print:std::cout<<"Output: "<<static_cast<unsigned>(a_)<<'\n';break;
 case Opcode::Input:if(i.operand==KeyboardPort){a_=keyboard_.empty()?0:keyboard_.front();if(!keyboard_.empty())keyboard_.pop_front();zeroFlag_=a_==0;}else if(i.operand==GraphicsXPort)a_=graphicsX_;else if(i.operand==GraphicsYPort)a_=graphicsY_;else throw std::runtime_error("Unknown input port");break;
 case Opcode::Output:if(i.operand==DisplayPort){deviceOutput_.push_back(static_cast<char>(a_));std::cout.put(static_cast<char>(a_));}else if(i.operand==GraphicsXPort)graphicsX_=a_;else if(i.operand==GraphicsYPort)graphicsY_=a_;else if(i.operand==GraphicsColorPort)graphicsColor_=a_?1:0;else if(i.operand==GraphicsDrawPort){if(graphicsX_<ScreenWidth&&graphicsY_<ScreenHeight)framebuffer_[graphicsY_*ScreenWidth+graphicsX_]=graphicsColor_;}else if(i.operand==GraphicsClearPort)std::fill(framebuffer_.begin(),framebuffer_.end(),a_?1:0);else throw std::runtime_error("Unknown output port");break;
 case Opcode::Jump:pc_=i.operand;break;
 case Opcode::JumpZero:if(zeroFlag_)pc_=i.operand;break;
 case Opcode::JumpNotZero:if(!zeroFlag_)pc_=i.operand;break;
 case Opcode::PushA:if(stack_.size()>=StackLimit)throw std::runtime_error("Stack overflow");stack_.push_back(a_);break;
 case Opcode::PushB:if(stack_.size()>=StackLimit)throw std::runtime_error("Stack overflow");stack_.push_back(b_);break;
 case Opcode::PopA:if(stack_.empty())throw std::runtime_error("Stack underflow");a_=static_cast<std::uint8_t>(stack_.back());stack_.pop_back();zeroFlag_=a_==0;break;
 case Opcode::PopB:if(stack_.empty())throw std::runtime_error("Stack underflow");b_=static_cast<std::uint8_t>(stack_.back());stack_.pop_back();zeroFlag_=b_==0;break;
 case Opcode::Call:if(stack_.size()>=StackLimit)throw std::runtime_error("Stack overflow");stack_.push_back(static_cast<std::uint16_t>(pc_));pc_=i.operand;break;
 case Opcode::Return:if(stack_.empty())throw std::runtime_error("Stack underflow on RET");pc_=stack_.back();stack_.pop_back();break;
 case Opcode::Interrupt:triggerInterrupt(static_cast<std::uint8_t>(i.operand));break;
 case Opcode::InterruptReturn:if(stack_.empty())throw std::runtime_error("Stack underflow on IRET");pc_=stack_.back();stack_.pop_back();break;
 case Opcode::Syscall:if(!syscallHandler_&&(a_==4||a_==5)){if(!blockDeviceHandler_)throw std::runtime_error("No guest block device attached");blockDeviceHandler_(a_==5,b_);}else if(syscallHandler_){const auto service=a_;const auto argument=b_;const auto previousMode=privilegeMode_;privilegeMode_=PrivilegeMode::Kernel;try{const auto result=syscallHandler_(service,argument);if(retryInstruction_){a_=service;b_=argument;retryInstruction_=false;}else a_=result;}catch(...){privilegeMode_=previousMode;retryInstruction_=false;throw;}privilegeMode_=previousMode;zeroFlag_=a_==0;if(service==0)halted_=true;}else switch(a_){case 0:halted_=true;break;case 1:deviceOutput_.push_back(static_cast<char>(b_));std::cout.put(static_cast<char>(b_));break;case 2:a_=keyboard_.empty()?0:keyboard_.front();if(!keyboard_.empty())keyboard_.pop_front();zeroFlag_=a_==0;break;case 3:std::fill(framebuffer_.begin(),framebuffer_.end(),0);break;default:throw std::runtime_error("Unknown syscall service (A=service)");}break;
 case Opcode::Halt:halted_=true;break;
 default:throw std::runtime_error("Unknown opcode");
 }
}
}
