# Real virtualization development roadmap

## Honest product boundary

Nexa's original portable educational instruction-set VM remains separate from
this real-guest runtime. The Linux backend in this branch launches QEMU with
KVM acceleration; it does not implement CPU virtualization itself. Guest boot
has not yet been verified on a KVM-capable host in this project.

## Current implementation (M1 foundation)

- Platform-neutral backend contract and Linux QEMU/KVM implementation.
- QEMU executable discovery and `/dev/kvm` access check.
- Safe argument-vector process launch (no shell), vCPU/RAM validation, ISO and
  QCOW2 disk file checks, and no silent TCG fallback.
- QEMU Unix-socket HMP monitor for pause/resume/guest ACPI powerdown. Monitor
  requests now require a greeting and a command response; no-reply timeouts fail.
- Interactive serial PTY support: QEMU is started with `-serial pty`, the
  `/dev/pts/N` device is validated, and the discovered path is stored per VM.
  Use `nexa-vm console NAME` to attach a raw interactive terminal; Ctrl+] detaches.
  QEMU startup stderr is captured to a private per-VM log.
- Linux CLI background supervisor commands: `start`, `status`, `pause`,
  `resume`, `shutdown`, and `stop`. External commands require a supervisor
  identity match using PID, Linux process start ticks, UID, and argv.
- Supervisor startup uses a per-VM advisory lock. Stale monitor cleanup only
  unlinks a same-user Unix socket after a failed connect and a second inode/type/
  owner check; active sockets, symlinks, non-sockets, and foreign-owned sockets
  are rejected.
- Automated fake-QEMU tests cover HMP greeting/command responses, pause/resume,
  ACPI powerdown request, serial PTY discovery, launch, and process reaping.
  Separate Linux tests cover stale versus active sockets, symlink refusal,
  service identity creation, and dead-process rejection.
- `nexa-vm` CLI supports persistent version-1 `.nvm` definitions, list/show/delete,
  foreground run, and Linux background service controls.
- `nexa-vm create NAME MEMORY_MB VCPUS ISO_PATH DISK_PATH DISK_SIZE_GB` provisions
  a sparse QCOW2 disk with `qemu-img`, then saves the VM definition. It refuses
  existing disk paths and attempts to remove the newly created disk if config
  persistence fails.

## M1 validation status

- The normal CMake test suite includes fake-QEMU lifecycle/HMP/PTY tests and
  Linux service identity/stale-socket tests. CI must pass before these are
  considered validated; source changes alone are not evidence of a pass.
- An opt-in `nexa_kvm_iso_smoke_tests` executable and GitHub Actions
  `workflow_dispatch` job can launch a supplied Ubuntu Server ISO using the
  production QEMU/KVM backend, query real HMP status, pause, verify paused status,
  resume, verify running status, request guest ACPI powerdown, and stop QEMU.
- That smoke test proves real QEMU/KVM monitor lifecycle and ISO attachment only.
  It does **not** prove the Ubuntu installer, kernel, initramfs, or guest
  userspace booted successfully. A guest-serial boot marker or equivalent
  in-guest health probe on a KVM-enabled Linux host is still required.
- Snapshots and Windows/macOS hypervisor backends are not implemented.

## Next milestones

### M1 completion
- Verify the latest CI run for the fake-QEMU and service tests.
- Run the opt-in KVM ISO smoke on a runner that exposes `/dev/kvm`.
- Add a guest boot probe (serial console / Ubuntu installer marker or guest agent)
  and capture evidence before calling Ubuntu boot verified.
- Run real QEMU HMP end-to-end pause/resume/shutdown tests on a KVM host.

## M2 — Configuration and manager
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
