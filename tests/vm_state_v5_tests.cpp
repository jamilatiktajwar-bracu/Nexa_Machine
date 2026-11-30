#include "nexa/vm.hpp"
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <vector>
#include <stdexcept>

int main() {
    const auto graphicsPath = std::filesystem::temp_directory_path() / "nexa-state-v5-graphics.vm";
    const auto blackGraphicsPath = std::filesystem::temp_directory_path() / "nexa-state-v5-black-graphics.vm";
    const auto inputPath = std::filesystem::temp_directory_path() / "nexa-state-v5-keyboard.vm";
    const auto keyboardV4Path = std::filesystem::temp_directory_path() / "nexa-state-v4-keyboard.vm";
    const auto interruptPath = std::filesystem::temp_directory_path() / "nexa-state-v5-interrupt.vm";
    const auto debugPath = std::filesystem::temp_directory_path() / "nexa-state-v5-debug.vm";
    const auto modePath = std::filesystem::temp_directory_path() / "nexa-state-v5-mode.vm";
    const auto retryPath = std::filesystem::temp_directory_path() / "nexa-state-v5-retry.vm";

    // Preserve graphics cursor and color between instructions.
    nexa::VM graphics(1024);
    graphics.loadProgram({
        {nexa::Opcode::LoadImmediate, 7},
        {nexa::Opcode::Output, nexa::VM::GraphicsXPort},
        {nexa::Opcode::LoadImmediate, 9},
        {nexa::Opcode::Output, nexa::VM::GraphicsYPort},
        {nexa::Opcode::LoadImmediate, 1},
        {nexa::Opcode::Output, nexa::VM::GraphicsColorPort},
        {nexa::Opcode::Output, nexa::VM::GraphicsDrawPort},
        {nexa::Opcode::Halt, 0}
    });
    for (int index = 0; index < 6; ++index) assert(graphics.stepInstruction());
    graphics.saveState(graphicsPath.string());
    nexa::VM restoredGraphics;
    restoredGraphics.loadState(graphicsPath.string());
    assert(restoredGraphics.stepInstruction());
    assert(!restoredGraphics.stepInstruction());
    assert(restoredGraphics.halted());
    assert(restoredGraphics.pixel(7, 9)); // The saved graphics cursor is restored.
    assert(!restoredGraphics.pixel(8, 9));

    nexa::VM blackGraphics(1024);
    blackGraphics.loadProgram({
        {nexa::Opcode::LoadImmediate, 7},
        {nexa::Opcode::Output, nexa::VM::GraphicsXPort},
        {nexa::Opcode::LoadImmediate, 9},
        {nexa::Opcode::Output, nexa::VM::GraphicsYPort},
        {nexa::Opcode::LoadImmediate, 0},
        {nexa::Opcode::Output, nexa::VM::GraphicsColorPort},
        {nexa::Opcode::Output, nexa::VM::GraphicsDrawPort},
        {nexa::Opcode::Halt, 0}
    });
    for (int index = 0; index < 6; ++index) assert(blackGraphics.stepInstruction());
    blackGraphics.saveState(blackGraphicsPath.string());
    nexa::VM restoredBlackGraphics;
    restoredBlackGraphics.loadState(blackGraphicsPath.string());
    assert(restoredBlackGraphics.stepInstruction());
    assert(!restoredBlackGraphics.stepInstruction());
    assert(!restoredBlackGraphics.pixel(7, 9)); // Saved graphics color zero must remain zero.

    // Preserve queued keyboard data that has not yet been consumed.
    nexa::VM keyboard(1024);
    keyboard.loadProgram({
        {nexa::Opcode::Input, nexa::VM::KeyboardPort},
        {nexa::Opcode::Output, nexa::VM::DisplayPort},
        {nexa::Opcode::Halt, 0}
    });
    keyboard.queueKeyboardInput("K");
    keyboard.saveState(inputPath.string());
    nexa::VM restoredKeyboard;
    restoredKeyboard.loadState(inputPath.string());
    assert(restoredKeyboard.stepInstruction());
    assert(restoredKeyboard.stepInstruction());
    assert(!restoredKeyboard.stepInstruction());
    assert(restoredKeyboard.deviceOutput() == "K");
    restoredKeyboard.saveState(keyboardV4Path.string());
    const auto keyboardV5Size = std::filesystem::file_size(keyboardV4Path);
    constexpr std::uint64_t V5ExtendedTrailerBytes =
        sizeof(std::uint64_t) + 7 * sizeof(std::uint8_t) +
        sizeof(std::uint16_t) + sizeof(std::uint64_t) +
        sizeof(std::uint32_t) + sizeof(std::uint32_t);
    assert(keyboardV5Size > V5ExtendedTrailerBytes);
    std::filesystem::resize_file(keyboardV4Path,
        keyboardV5Size - V5ExtendedTrailerBytes);
    {
        std::fstream file(keyboardV4Path, std::ios::in | std::ios::out | std::ios::binary);
        assert(file);
        const char v4Magic[8] = {'N','E','X','A','S','T','0','4'};
        file.seekp(0);
        file.write(v4Magic, sizeof(v4Magic));
        file.flush();
        assert(file);
    }
    nexa::VM restoredV4Output;
    restoredV4Output.loadState(keyboardV4Path.string());
    assert(restoredV4Output.halted());
    assert(restoredV4Output.deviceOutput() == "K");

    // Reject invalid snapshots before opening the destination, preserving an existing checkpoint.
    const auto savePreflightPath = std::filesystem::temp_directory_path() / "nexa-state-v5-save-preflight.vm";
    const auto writeSentinel = [&] {
        std::ofstream sentinel(savePreflightPath, std::ios::binary | std::ios::trunc);
        assert(sentinel);
        sentinel << "known-good-checkpoint";
        sentinel.flush();
        assert(sentinel);
    };
    const auto assertSentinelPreserved = [&] {
        std::ifstream sentinel(savePreflightPath, std::ios::binary);
        assert(sentinel);
        const std::string actual((std::istreambuf_iterator<char>(sentinel)),
                                 std::istreambuf_iterator<char>());
        assert(actual == "known-good-checkpoint");
    };
    writeSentinel();
    nexa::VM oversizedSave(1024);
    oversizedSave.loadProgram({{nexa::Opcode::Halt, 0}});
    oversizedSave.queueKeyboardInput(std::string(1024 * 1024 + 1, 'x'));
    bool rejectedOversizedSave = false;
    try {
        oversizedSave.saveState(savePreflightPath.string());
    } catch (const std::runtime_error&) {
        rejectedOversizedSave = true;
    }
    assert(rejectedOversizedSave);
    assertSentinelPreserved();

    writeSentinel();
    nexa::VM invalidDebugState(1024);
    invalidDebugState.loadProgram({{nexa::Opcode::Halt, 0}});
    invalidDebugState.setBreakpoint(1); // Outside the one-instruction program.
    bool rejectedInvalidDebugState = false;
    try {
        invalidDebugState.saveState(savePreflightPath.string());
    } catch (const std::runtime_error&) {
        rejectedInvalidDebugState = true;
    }
    assert(rejectedInvalidDebugState);
    assertSentinelPreserved();

    writeSentinel();
    nexa::VM staleInterruptState(1024);
    staleInterruptState.loadProgram({
        {nexa::Opcode::Halt, 0},
        {nexa::Opcode::Halt, 0}
    });
    staleInterruptState.setInterruptVector(3, 1);
    staleInterruptState.loadProgram({{nexa::Opcode::Halt, 0}});
    bool rejectedStaleInterrupt = false;
    try {
        staleInterruptState.saveState(savePreflightPath.string());
    } catch (const std::runtime_error&) {
        rejectedStaleInterrupt = true;
    }
    assert(rejectedStaleInterrupt);
    assertSentinelPreserved();

    // Reject oversized keyboard queues before allocating and leave live state untouched.
    const auto oversizedKeyboardPath = std::filesystem::temp_directory_path() / "nexa-state-v5-oversized-keyboard.vm";
    std::filesystem::copy_file(inputPath, oversizedKeyboardPath,
        std::filesystem::copy_options::overwrite_existing);
    constexpr std::uint64_t MaxKeyboardQueueBytes = 1024 * 1024;
    const std::uint64_t keyboardQueueOffset =
        8 + 3 * sizeof(std::uint32_t) + 2 * sizeof(std::uint8_t) +
        2 * sizeof(std::uint64_t) + 2 * sizeof(std::uint8_t) +
        keyboard.ramSize() + nexa::VM::ScreenWidth * nexa::VM::ScreenHeight +
        keyboard.programSize() * (sizeof(nexa::Opcode) + sizeof(std::uint16_t)) +
        keyboard.stackDepth() * sizeof(std::uint16_t) + sizeof(std::uint64_t);
    {
        std::fstream fixture(oversizedKeyboardPath,
            std::ios::in | std::ios::out | std::ios::binary);
        assert(fixture);
        fixture.seekp(static_cast<std::streamoff>(keyboardQueueOffset));
        const std::uint64_t oversizedQueue = MaxKeyboardQueueBytes + 1;
        fixture.write(reinterpret_cast<const char*>(&oversizedQueue), sizeof(oversizedQueue));
        fixture.flush();
        assert(fixture);
    }
    nexa::VM protectedVm(1024);
    protectedVm.loadProgram({
        {nexa::Opcode::LoadImmediate, 77},
        {nexa::Opcode::Halt, 0}
    });
    protectedVm.writeMemory(9, 0x6b);
    bool rejectedOversizedQueue = false;
    try {
        protectedVm.loadState(oversizedKeyboardPath.string());
    } catch (const std::runtime_error&) {
        rejectedOversizedQueue = true;
    }
    assert(rejectedOversizedQueue);
    assert(protectedVm.programCounter() == 0);
    assert(protectedVm.readMemory(9) == 0x6b);
    assert(protectedVm.programSize() == 2);
    assert(!protectedVm.halted());

    // Preserve interrupt vectors and the in-flight interrupt return stack.
    nexa::VM interrupt;
    interrupt.loadProgram({
        {nexa::Opcode::Halt, 0},
        {nexa::Opcode::InterruptReturn, 0}
    });
    interrupt.setInterruptVector(7, 1);
    interrupt.triggerInterrupt(7);
    assert(interrupt.programCounter() == 1 && interrupt.stackDepth() == 1);
    interrupt.saveState(interruptPath.string());
    nexa::VM restoredInterrupt;
    restoredInterrupt.loadState(interruptPath.string());
    assert(restoredInterrupt.programCounter() == 1);
    assert(restoredInterrupt.stackDepth() == 1);
    assert(restoredInterrupt.stepInstruction());
    assert(restoredInterrupt.programCounter() == 0);
    assert(restoredInterrupt.stackDepth() == 0);
    assert(!restoredInterrupt.stepInstruction());
    assert(restoredInterrupt.halted());

    // Preserve breakpoints and watchpoint configuration across VM restart.
    nexa::VM debug(1024);
    debug.loadProgram({
        {nexa::Opcode::LoadImmediate, 42},
        {nexa::Opcode::Store, 12},
        {nexa::Opcode::Halt, 0}
    });
    debug.setBreakpoint(1);
    debug.setWatchpoint(12);
    debug.saveState(debugPath.string());
    nexa::VM restoredDebug;
    restoredDebug.loadState(debugPath.string());
    assert(restoredDebug.hasBreakpoint(1));
    assert(!restoredDebug.watchpointHit());
    restoredDebug.run();
    assert(restoredDebug.programCounter() == 1);
    assert(restoredDebug.stepInstruction());
    assert(restoredDebug.watchpointHit());
    assert(restoredDebug.readMemory(12) == 42);
    restoredDebug.saveState(debugPath.string());
    nexa::VM restoredWatchpointHit;
    restoredWatchpointHit.loadState(debugPath.string());
    assert(restoredWatchpointHit.watchpointHit());
    assert(restoredWatchpointHit.watchedAddress() == 12);
    restoredWatchpointHit.run();
    assert(restoredWatchpointHit.programCounter() == 2);
    restoredWatchpointHit.clearWatchpoint(12);
    assert(!restoredWatchpointHit.stepInstruction());
    assert(restoredWatchpointHit.halted());

    // Do not persist a partially executed host syscall callback.
    std::filesystem::remove(modePath);
    nexa::VM privileged(1024);
    privileged.loadProgram({
        {nexa::Opcode::LoadImmediate, 1},
        {nexa::Opcode::LoadBImmediate, 9},
        {nexa::Opcode::Syscall, 0},
        {nexa::Opcode::Halt, 0}
    });
    bool syscallSnapshotRejected = false;
    privileged.setSyscallHandler([&](std::uint8_t, std::uint8_t) {
        assert(privileged.privilegeMode() == nexa::PrivilegeMode::Kernel);
        try {
            privileged.saveState(modePath.string());
        } catch (const std::logic_error&) {
            syscallSnapshotRejected = true;
        }
        return static_cast<std::uint8_t>(10);
    });
    privileged.run();
    assert(syscallSnapshotRejected);
    assert(privileged.privilegeMode() == nexa::PrivilegeMode::User);
    assert(!std::filesystem::exists(modePath));

    // A retry checkpoint replays the current syscall and retains retry metadata.
    nexa::VM retry;
    retry.loadProgram({
        {nexa::Opcode::LoadImmediate, 1},
        {nexa::Opcode::LoadBImmediate, 9},
        {nexa::Opcode::Syscall, 0},
        {nexa::Opcode::Halt, 0}
    });
    bool retrySnapshotRejected = false;
    retry.setSyscallHandler([&](std::uint8_t, std::uint8_t) {
        retry.retryCurrentInstruction();
        try {
            retry.saveState(retryPath.string());
        } catch (const std::logic_error&) {
            retrySnapshotRejected = true;
        }
        return static_cast<std::uint8_t>(99);
    });
    assert(retry.stepInstruction());
    assert(retry.stepInstruction());
    assert(retry.stepInstruction());
    assert(retrySnapshotRejected);
    assert(!std::filesystem::exists(retryPath));
    assert(retry.privilegeMode() == nexa::PrivilegeMode::User);

    // Invalid trailing data must not partially mutate a live VM.
    const auto transactionalPath = std::filesystem::temp_directory_path() / "nexa-state-v5-transactional.vm";
    graphics.saveState(transactionalPath.string());
    {
        std::ofstream corrupt(transactionalPath, std::ios::binary | std::ios::app);
        assert(corrupt);
        const char trailing = '!';
        corrupt.write(&trailing, 1);
        corrupt.flush();
        assert(corrupt);
    }
    nexa::VM live(1024);
    live.loadProgram({
        {nexa::Opcode::LoadImmediate, 31},
        {nexa::Opcode::Halt, 0}
    });
    live.writeMemory(22, 0x5a);
    bool rejectedCorruptState = false;
    try {
        live.loadState(transactionalPath.string());
    } catch (const std::runtime_error&) {
        rejectedCorruptState = true;
    }
    assert(rejectedCorruptState);
    assert(live.programCounter() == 0);
    assert(live.readMemory(22) == 0x5a);
    assert(live.programSize() == 2);
    assert(!live.halted());

    // NEXAST04 remains readable and defaults v5-only runtime fields.
    const auto v5Size = std::filesystem::file_size(graphicsPath);
    constexpr std::uint64_t v5TrailerBytes =
        sizeof(std::uint64_t) + 7 * sizeof(std::uint8_t) +
        sizeof(std::uint16_t) + sizeof(std::uint64_t) +
        sizeof(std::uint32_t) + sizeof(std::uint32_t);
    assert(v5Size > v5TrailerBytes);
    const auto v4Size = v5Size - v5TrailerBytes;
    std::filesystem::resize_file(graphicsPath, v4Size);
    {
        std::fstream file(graphicsPath, std::ios::in | std::ios::out | std::ios::binary);
        assert(file);
        const char v4Magic[8] = {'N','E','X','A','S','T','0','4'};
        file.seekp(0);
        file.write(v4Magic, sizeof(v4Magic));
        file.flush();
        assert(file);
    }
    nexa::VM restoredV4;
    restoredV4.loadState(graphicsPath.string());
    assert(restoredV4.programCounter() == 6);
    assert(!restoredV4.pixel(7, 9));
    assert(restoredV4.breakpoints().empty());
    assert(restoredV4.deviceOutput().empty());
    assert(restoredV4.stepInstruction());
    assert(restoredV4.pixel(0, 0)); // v4 defaults the old cursor to (0,0), color=1.
    assert(!restoredV4.stepInstruction());

    std::remove(graphicsPath.string().c_str());
    std::remove(blackGraphicsPath.string().c_str());
    std::remove(inputPath.string().c_str());
    std::remove(keyboardV4Path.string().c_str());
    std::remove(interruptPath.string().c_str());
    std::remove(debugPath.string().c_str());
    std::remove(modePath.string().c_str());
    std::remove(retryPath.string().c_str());
    std::remove(transactionalPath.string().c_str());
    std::remove(oversizedKeyboardPath.string().c_str());
    std::remove(savePreflightPath.string().c_str());
    return 0;
}
