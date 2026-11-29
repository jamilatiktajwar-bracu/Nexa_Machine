#include "nexa/assembler.hpp"
#include <cassert>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <cstdio>
#include <cstdint>
#include <filesystem>
#include <fstream>
int main(){
 const auto p=nexa::parseAssembly("LOAD A, 0x10\nLOAD B, 2\nADD A, B\nSTORE [5]\nLOAD A, [5]\nPRINT A\nHALT\n");
 assert(p.size()==7);assert(p[0].opcode==nexa::Opcode::LoadImmediate&&p[0].operand==16);assert(p[1].opcode==nexa::Opcode::LoadBImmediate&&p[1].operand==2);assert(p[2].opcode==nexa::Opcode::Add);assert(p[3].opcode==nexa::Opcode::Store&&p[3].operand==5);assert(p[4].opcode==nexa::Opcode::Load&&p[4].operand==5);assert(p[5].opcode==nexa::Opcode::Print);assert(p[6].opcode==nexa::Opcode::Halt);
 bool threw=false;try{(void)nexa::parseAssembly("BOGUS\n");}catch(const std::runtime_error&){threw=true;}assert(threw);
 threw=false;try{(void)nexa::parseAssembly("LOAD A, 999\n");}catch(const std::runtime_error&){threw=true;}assert(threw);
 threw=false;try{(void)nexa::parseAssembly("LOAD A,\n");}catch(const std::runtime_error&){threw=true;}assert(threw);
 const auto wide=nexa::parseAssembly("LOAD A, 77\nSTORE [300]\nLOAD A, [300]\nHALT\n");nexa::VM vm(1024);vm.loadProgram(wide);vm.run();assert(vm.readMemory(300)==77);assert(vm.accumulator()==77);assert(vm.instructionsExecuted()==4);
 threw=false;try{(void)nexa::parseAssembly("STORE [65536]\nHALT\n");}catch(const std::runtime_error&){threw=true;}assert(threw);
 // Branching countdown loop: print 3,2,1
 auto loop=nexa::parseAssembly("LOAD A, 3\nagain:\nPRINT A\nDEC A\nCMP A, 0\nJNZ again\nHALT\n");assert(loop[4].opcode==nexa::Opcode::JumpNotZero&&loop[4].operand==1);
 std::ostringstream capture;auto*old=std::cout.rdbuf(capture.rdbuf());nexa::VM vm2;vm2.loadProgram(loop);vm2.run();std::cout.rdbuf(old);assert(capture.str()=="Output: 3\nOutput: 2\nOutput: 1\n");
 auto call=nexa::parseAssembly("LOAD A, 9\nCALL fn\nPRINT A\nHALT\nfn:\nINC A\nRET\n");capture.str("");old=std::cout.rdbuf(capture.rdbuf());vm2.loadProgram(call);vm2.run();std::cout.rdbuf(old);assert(capture.str()=="Output: 10\n");
 auto stack=nexa::parseAssembly("LOAD A, 8\nPUSH A\nLOAD A, 1\nPOP A\nPRINT A\nHALT\n");capture.str("");old=std::cout.rdbuf(capture.rdbuf());vm2.loadProgram(stack);vm2.run();std::cout.rdbuf(old);assert(capture.str()=="Output: 8\n");
 vm2.loadProgram(call);vm2.saveState("nexa_test.state");nexa::VM restored;restored.loadState("nexa_test.state");capture.str("");old=std::cout.rdbuf(capture.rdbuf());restored.run();std::cout.rdbuf(old);assert(capture.str()=="Output: 10\n");assert(restored.accumulator()==10);std::remove("nexa_test.state");
 auto io=nexa::parseAssembly("IN A, 0\nOUT A, 1\nHALT\n");vm2.loadProgram(io);vm2.queueKeyboardInput("Z");capture.str("");old=std::cout.rdbuf(capture.rdbuf());vm2.run();std::cout.rdbuf(old);assert(vm2.deviceOutput()=="Z");assert(capture.str()=="Z");vm2.saveState("nexa_io_snapshot.state");nexa::VM restoredIo;restoredIo.loadState("nexa_io_snapshot.state");assert(restoredIo.deviceOutput()=="Z");assert(restoredIo.halted());
// A v3 state ends immediately after the stack. Verify the legacy reader
// ignores the v4 console-output trailer and restores all older VM fields.
const auto v5StateSize=std::filesystem::file_size("nexa_io_snapshot.state");
constexpr std::uint64_t v5ExtendedTrailerBytes =
    sizeof(std::uint64_t) + 7 * sizeof(std::uint8_t) +
    sizeof(std::uint16_t) + sizeof(std::uint64_t) +
    sizeof(std::uint32_t) + sizeof(std::uint32_t);
constexpr std::uint64_t v4OutputTrailerBytes = sizeof(std::uint64_t) + 1;
assert(v5StateSize > v5ExtendedTrailerBytes + v4OutputTrailerBytes);
std::filesystem::resize_file("nexa_io_snapshot.state",
    v5StateSize - v5ExtendedTrailerBytes - v4OutputTrailerBytes);
{
 std::fstream legacyState("nexa_io_snapshot.state",
     std::ios::in|std::ios::out|std::ios::binary);
 assert(legacyState);
 const char legacyMagic[8]={'N','E','X','A','S','T','0','3'};
 legacyState.seekp(0);
 legacyState.write(legacyMagic,sizeof(legacyMagic));
 legacyState.flush();
 assert(legacyState);
}
nexa::VM restoredLegacyIo;
restoredLegacyIo.loadState("nexa_io_snapshot.state");
assert(restoredLegacyIo.halted());
assert(restoredLegacyIo.accumulator()==static_cast<std::uint8_t>('Z'));
assert(restoredLegacyIo.instructionsExecuted()==3);
assert(restoredLegacyIo.deviceOutput().empty());
std::remove("nexa_io_snapshot.state");
 auto dbg=nexa::parseAssembly("LOAD A, 1\nINC A\nHALT\n");vm2.loadProgram(dbg);vm2.setBreakpoint(1);vm2.run();assert(vm2.programCounter()==1&&vm2.accumulator()==1);vm2.clearBreakpoints();assert(vm2.stepInstruction());assert(vm2.accumulator()==2);vm2.stepInstruction();assert(vm2.halted());
 auto advanced=nexa::parseAssembly("CONST PX, 4\nLOAD A, PX\nOUT A, 2\nLOAD A, 3\nOUT A, 3\nLOAD A, 1\nOUT A, 4\nOUT A, 5\nHALT\n");vm2.loadProgram(advanced);vm2.run();assert(vm2.pixel(4,3));assert(!vm2.pixel(5,3));
 auto sys=nexa::parseAssembly("LOAD B, 88\nLOAD A, 1\nSYS\nLOAD A, 0\nSYS\nHALT\n");capture.str("");old=std::cout.rdbuf(capture.rdbuf());vm2.loadProgram(sys);vm2.run();std::cout.rdbuf(old);assert(capture.str()=="X");
 auto watched=nexa::parseAssembly("LOAD A, 42\nSTORE [12]\nHALT\n");vm2.loadProgram(watched);vm2.setWatchpoint(12);vm2.run();assert(vm2.watchpointHit()&&vm2.programCounter()==2&&vm2.readMemory(12)==42);vm2.clearWatchpoint(12);vm2.run();assert(vm2.halted());
 auto infinite=nexa::parseAssembly("forever:\nJMP forever\n");restored.loadProgram(infinite);threw=false;try{restored.run(8);}catch(const std::runtime_error&){threw=true;}assert(threw);
}