#pragma once

#include <cstdint>
#include <string>
#include <vector>
#include <utility>
#include <memory>

namespace nexa::hypervisor {

// This API is the boundary between Nexa's existing educational VM and a host
// hardware-virtualization runtime. It deliberately does not claim to execute
// guest OSes until a platform backend implements these operations.
enum class BackendKind : std::uint8_t {
    None,
    LinuxKvm,
    WindowsWHP,
    MacOSHypervisor,
    ExternalQemu
};

enum class RuntimeState : std::uint8_t {
    Stopped,
    Starting,
    Running,
    Paused,
    Stopping,
    Failed
};

struct VmConfig {
    std::string name;
    std::uint32_t vcpuCount{1};
    std::uint64_t memoryBytes{512ULL * 1024ULL * 1024ULL};
    std::string bootImagePath;
    std::string diskImagePath;
    // Disk container format passed to QEMU; supported values are qcow2 and raw.
    std::string diskImageFormat{"qcow2"};
    std::uint64_t diskBytes{0};
    // Optional host-side QEMU monitor socket and serial output log paths.
    std::string monitorSocketPath;
    std::string serialLogPath;
    // When set, ask QEMU for a PTY-backed serial device and persist its slave
    // path here. QEMU's stderr is captured in qemuLogPath while discovering it.
    std::string serialPtyPathFile;
    std::string qemuLogPath;
    // Optional NoCloud seed ISO for cloud-init-enabled Ubuntu cloud images.
    std::string cloudInitSeedPath;
    // Loopback-only host TCP port forwarded to guest SSH (port 22); zero disables it.
    std::uint16_t sshHostForwardPort{0};
};

struct BackendCapabilities {
    BackendKind kind{BackendKind::None};
    std::string displayName;
    bool hardwareAcceleration{false};
    bool bootFromIso{false};
    bool snapshots{false};
    bool networking{false};
    std::string detail;
};

struct OperationResult {
    bool success{false};
    std::string message;

    static OperationResult ok(std::string message = {}) {
        return {true, std::move(message)};
    }
    static OperationResult failure(std::string message) {
        return {false, std::move(message)};
    }
};

// Platform implementations must own and release all host virtualization
// resources. Calls may fail when privileges, device access, or CPU features
// are unavailable; callers must never silently fall back to simulation.
class Backend;

// Linux implementation is available only on Linux builds; it requires QEMU
// qemu-system-x86_64 and access to /dev/kvm.
std::unique_ptr<Backend> createLinuxKvmBackend();

// Creates a new sparse virtual disk with qemu-img. Existing files are never overwritten.
// Supported formats are raw and qcow2; size must be greater than zero.
OperationResult createVirtualDiskImage(const std::string& path,
                                       std::uint64_t sizeBytes,
                                       const std::string& format = "qcow2");

// Grow a disk image to the requested virtual size. Shrinking is deliberately
// unsupported; qemu-img is invoked without its explicit --shrink option.
OperationResult resizeVirtualDiskImage(const std::string& path,
                                       std::uint64_t newSizeBytes,
                                       const std::string& format);

// Create a new writable QCOW2 overlay backed by an existing raw or QCOW2 image.
// The backing image is never modified; the output path must not already exist.
OperationResult createVirtualDiskOverlay(const std::string& backingPath,
                                         const std::string& backingFormat,
                                         const std::string& overlayPath);

// Flatten a disk/backing chain into a standalone QCOW2 image.
OperationResult flattenVirtualDiskImage(const std::string& sourcePath,
                                        const std::string& sourceFormat,
                                        const std::string& destinationPath);

// Return qemu-img's JSON backing-chain inspection output.
OperationResult inspectVirtualDiskImage(const std::string& path);

class Backend {
public:
    virtual ~Backend() = default;

    [[nodiscard]] virtual BackendCapabilities capabilities() const = 0;
    [[nodiscard]] virtual RuntimeState state() const noexcept = 0;

    virtual OperationResult start(const VmConfig& config) = 0;
    virtual OperationResult pause() = 0;
    virtual OperationResult resume() = 0;
    virtual OperationResult requestShutdown() = 0;
    virtual OperationResult stop() = 0;
};

} // namespace nexa::hypervisor
