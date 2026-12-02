# Real virtualization development roadmap

## Honest product boundary

Nexa's original portable educational instruction-set VM remains separate from
this real-guest runtime. The Linux backend in this branch launches QEMU with
KVM acceleration; it does not implement CPU virtualization itself. Guest boot
has not yet been verified on a KVM-capable host in this project.

## Current implementation (M1 foundation)

- Platform-neutral backend contract and Linux QEMU/KVM implementation.
- QEMU executable discovery and /dev/kvm access check.
- Safe argument-vector process launch (no shell), vCPU/RAM validation, ISO and
  raw-disk file checks, and no silent TCG fallback.
- Headless mode with QEMU monitor disabled; guest console/serial management is
  not implemented yet.
- Basic lifecycle controls: launch, SIGSTOP/SIGCONT pause/resume, termination,
  and process exit observation.
- Unit tests validate configuration failures and non-Linux factory behavior.
  These are not guest boot or full process-lifecycle integration tests.

## Next milestones

### M1 completion
- Add configurable serial console/monitor socket and guest boot-state detection.
- Add process lifecycle tests using a controllable test executable.
- Run a real ISO smoke test on a KVM-enabled Linux host and publish evidence.
- Harden process exit observation, paused-process termination, and RAM alignment validation (latest changes).
- Better lifecycle integration tests and graceful guest ACPI shutdown.

### M2 — Configuration and manager
- Versioned persistent VM configuration (JSON), schema validation, atomic save.
- CLI commands: create, list, start, status, pause, resume, stop, delete.
- Persist runtime PID/state safely and verify process identity before signaling;
  never trust stale PID files blindly.
- Linux qemu-img helper creates raw/qcow2 disks with argument-vector execution,
  format/size validation, and refusal to overwrite existing paths; manager CLI and
  persistent config remain pending.

### M3 — Storage and virtual hardware
- VirtIO disk/network configuration, sparse image formats, resize/backing chains.
- Snapshot support with explicit disk-only versus runtime-state semantics and
  restore/rollback tests.

### M4 — Networking and integration
- NAT first, isolated networks, then bridged networking with host permissions.
- Shared folders/clipboard only with guest-agent support.
- Device passthrough is host-specific and deferred.

### M5 — GUI and cross-platform
- GUI consumes the same VM manager API and shows real state/capabilities.
- Implement WHP (Windows) and Hypervisor.framework (macOS) only with backend
  tests and host integration validation.
- Mobile platforms remain the educational simulator unless host virtualization
  capabilities are explicitly supported.

## Security and validation

- Do not concatenate shell commands; use argument vectors.
- Restrict VM names to safe characters and validate resources and image paths.
- Never run guest processes elevated by default.
- Runtime state must be tied to verified process identity; protect config and
  state directories against symlink/path traversal.
- CI tests should not require privileged virtualization. Real KVM tests are
  opt-in on suitable hosts.
- Never claim an OS boot is verified until an integration test proves it.
