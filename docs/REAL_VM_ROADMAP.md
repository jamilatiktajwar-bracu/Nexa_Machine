# Real virtualization development roadmap

## Honest product boundary

The current Nexa project is a portable educational instruction-set VM and OS
simulator. It does not currently provide a hypervisor, execute x86/ARM guest
instructions, or boot a general-purpose OS. The real-VM initiative is a separate
runtime, not a replacement for the existing Nexa simulator.

## Architecture direction

- Preserve `nexa_vm_core` and its portable tests as the educational VM.
- Introduce a distinct `nexa_hypervisor` runtime and platform-backend interface.
- The first runtime should be a thin manager around a mature, installed
  hypervisor/QEMU backend rather than attempting to implement x86 virtualization
  from scratch.
- The API in `include/nexa/hypervisor.hpp` is only a contract; no backend is
  implemented by this change. UI must display backend capability and explicit
  errors instead of pretending that a VM started.

## Milestones

### M0 — API boundary (this PR)
- Backend kinds and capability report.
- Resource configuration (vCPU, RAM, boot image, disk).
- Lifecycle/result contract with no simulation fallback.
- Roadmap and truthful capability documentation.

### M1 — First runnable host backend
- Linux: investigate KVM access and QEMU integration; prefer launching QEMU with
  validated arguments and monitoring its lifecycle as the first usable path.
- Windows: investigate WHP (Windows Hypervisor Platform) API and QEMU-WHPX.
- macOS: investigate Hypervisor.framework and QEMU-HVF.
- Start with one supported host (Linux/QEMU-KVM is the likely quickest vertical
  slice); capability probing, process lifecycle, exit/error reporting, and a
  smoke test for a small bootable ISO are acceptance criteria.
- Keep host dependency optional and detected by CMake.

### M2 — Guest boot and VM controls
- ISO boot, console output, graceful ACPI shutdown, pause/resume, reset.
- Persist machine configuration; safely validate paths and resource limits.
- Headless CLI: create, start, list, status, stop, delete.

### M3 — Virtual hardware and storage
- VirtIO disk/network where available, sparse disk formats via backend tooling,
  disk resize and backing chains.
- Snapshot operations must be clearly classified as disk-only or full runtime
  state; test restore failure and rollback.

### M4 — Networking and integration
- NAT first, isolated VM network, then bridged networking with explicit host
  permissions. Shared folders and clipboard are guest-agent dependent.
- Device passthrough is a later, host-specific feature; never promise it as
  cross-platform.

### M5 — GUI and cross-platform backends
- UI consumes the backend API and shows real state/capabilities.
- Add WHP/HVF/KVM support only after backend-specific CI and host tests exist.
- Mobile platforms are not assumed to host general-purpose VMs; retain the
  existing mobile simulator and document host restrictions.

## Security and validation requirements

- No shell-string concatenation for guest arguments; use argument arrays.
- Validate ISO/disk paths, sizes, vCPU count, and memory before launch.
- Do not run guest processes elevated by default.
- Restrict backend permissions, document required host settings, and expose
  failures without unsafe fallback.
- Tests: config validation, backend state transitions, executable discovery,
  argument construction, process exit/termination, timeout and cleanup.
- Integration tests must be opt-in on runners with virtualization enabled;
  regular CI must still test the manager and validation code without requiring
  privileged KVM/WHP/HVF access.

## Immediate next PR

Implement a Linux-first external QEMU backend: dependency detection, safe process
launch, capability probing, lifecycle and structured errors. Do not claim a
guest OS boots until a host integration test verifies it on a KVM-capable host.
