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
  QCOW2 disk file checks, and no silent TCG fallback.
- Headless QEMU with a Unix-socket HMP monitor and serial output log.
- Monitor-backed pause/resume and guest ACPI powerdown request; force-stop remains
  available for teardown. When no monitor socket is configured, process signals
  remain the fallback for the in-process backend.
- Linux CLI background supervisor commands: start, status, pause, resume,
  shutdown, and stop. Serial output is written to the VM's `.serial.log` file.
- Foreground `run` mode also exposes an interactive monitor command prompt.
- Process exit observation remains owned by the supervisor process; the monitor
  socket is used for control and is not itself a durable process identity.
- Unit tests validate configuration and disk arguments, non-Linux factory behavior,
  and Linux child-process launch/pause/resume/stop using an injected fake QEMU.
  These tests do not prove guest boot or real QEMU monitor interoperability.
- `nexa-vm` CLI supports persistent version-1 `.nvm` definitions, list/show/delete,
  foreground run, and Linux background service controls (`start`, `status`, `pause`,
  `resume`, `shutdown`, `stop`).
- `nexa-vm create NAME MEMORY_MB VCPUS ISO_PATH DISK_PATH DISK_SIZE_GB` provisions
  a sparse QCOW2 disk with `qemu-img`, then saves the VM definition. It refuses
  existing disk paths and attempts to remove the newly created disk if config
  persistence fails.

## Next milestones

### M1 completion
- Add an interactive PTY serial console and guest boot-state detection.
- Add automated QEMU monitor socket and detached-service lifecycle tests.
- Run a real ISO smoke test on a KVM-enabled Linux host and publish evidence.
- Better lifecycle integration tests and graceful guest ACPI shutdown.

### M2 — Configuration and manager
- Harden versioned `.nvm` config persistence with durable atomic saves and
  stronger path/symlink protections.
- Add authenticated monitor access, stale-socket recovery, durable service identity,
  and monitor command integration tests. Current service control relies on a local
  Unix socket and does not yet persist a PID identity file.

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
