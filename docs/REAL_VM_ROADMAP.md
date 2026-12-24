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
  disk file checks, explicit `qcow2`/`raw` disk-format selection, and no silent
  TCG fallback. VM definitions default to QCOW2; raw images can be selected
  explicitly and the chosen format is passed to QEMU rather than assumed.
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
- Version-1 `.nvm` definitions remain backward compatible: an omitted
  `disk_format` defaults to `qcow2`; `disk_format=raw` is accepted explicitly
  and displayed by `nexa-vm show`. The runtime validates the format before launch.
- Linux storage commands are serialized against the VM supervisor using
  the per-VM advisory lock. Resize/snapshot/restore/flatten reject an active VM;
  config reads reject symlinks and config updates use a private, fsynced temporary
  file followed by atomic rename. The advisory lock descriptor is inherited by
  QEMU, so an unexpectedly terminated supervisor cannot release the disk lock
  while its guest process is still alive.
- `nexa-vm resize NAME SIZE_GB` is grow-only. It records a flattened
  `pre-resize-*.qcow2` recovery snapshot before asking `qemu-img resize` to
  expand the active image. Guest partition/filesystem growth remains an in-guest
  operation and is not implied by expanding the virtual disk.
- `nexa-vm snapshot NAME SNAPSHOT_NAME` creates a flattened, standalone
  read-only QCOW2 point-in-time disk image while the VM is stopped, then switches
  the VM to a new writable QCOW2 overlay backed by that snapshot. The backing
  filename is stored as an absolute path, avoiding relative-path breakage.
- `nexa-vm restore NAME SNAPSHOT_NAME` creates an automatic
  `pre-restore-*.qcow2` recovery copy, then starts a fresh writable overlay
  from the selected snapshot and atomically changes the VM definition. The
  selected snapshot itself is never modified.
- `nexa-vm snapshots NAME` lists snapshot files; `nexa-vm disk-info NAME`
  reports `qemu-img info --backing-chain --output=json`; `nexa-vm flatten NAME`
  converts the active chain into a standalone QCOW2 image and retains the prior
  chain unchanged.
- Snapshot/restore currently means **disk-only, offline snapshots**. RAM,
  vCPU/device state and live guest execution are not captured. The VM must be
  stopped; this is intentionally not presented as a live VM snapshot feature.
- A black-box CLI test uses a fake `qemu-img` to cover create, overlay, resize,
  flatten, snapshot, restore, chain inspection, grow-only rejection, and lock
  exclusion without requiring /dev/kvm or modifying real guest data.
- Linux CI also installs `qemu-utils` and, when `qemu-img` is found, runs a real
  disk integration test against the installed tool. It validates actual QCOW2
  backing-chain metadata, grow-only resize, restore, flatten, and
  `qemu-img check` integrity without starting a guest or requiring /dev/kvm.
- The backend can attach a NoCloud cloud-init seed ISO to a disk-booted
  guest and expose guest SSH through a loopback-only host-forwarded TCP port.
  Disk boot explicitly uses QEMU boot order `c`; guest SSH forwarding is disabled
  unless a host port is configured.

## M1 validation status

- The normal CMake test suite includes fake-QEMU lifecycle/HMP/PTY tests and
  Linux service identity/stale-socket tests. CI must pass before these are
  considered validated; source changes alone are not evidence of a pass.
- An opt-in `nexa_kvm_iso_smoke_tests` executable and GitHub Actions
  `workflow_dispatch` job can launch a supplied Ubuntu Server ISO using the
  production QEMU/KVM backend, query real HMP status, pause, verify paused status,
  resume, verify running status, request guest ACPI powerdown, and stop QEMU.
  This is an ISO/hypervisor lifecycle test only; it does not prove guest boot.
- An opt-in `nexa_kvm_guest_boot_tests` executable boots an actual Ubuntu 24.04
  cloud disk with a generated NoCloud seed. It waits for SSH, checks
  `/etc/os-release` identifies Ubuntu, waits for `cloud-init status --wait`,
  verifies a cloud-init-created guest boot marker, checks the guest again after
  QEMU pause/resume, requests ACPI powerdown, and requires QEMU to exit cleanly.
- GitHub Actions exposes this as a separate manual input
  `run_kvm_guest_boot=true`. The workflow verifies the official cloud image
  checksum, creates an ephemeral SSH key, and defaults to the GitHub
  `ubuntu-24.04` runner. A self-hosted KVM runner can be selected with
  `kvm_runner_labels=["self-hosted","linux","kvm"]`.
- The real Ubuntu guest boot test is implemented but is **not yet executed**.
  It is only verified after the opt-in job completes successfully on a runner
  with accessible `/dev/kvm`. The ISO test and cloud-image guest boot test are
  distinct: the cloud image verifies actual Ubuntu userspace boot.
- Offline disk snapshots, restore, resize, backing overlays and flattening are
  implemented on Linux. Live RAM/device snapshots and Windows/macOS hypervisor
  backends are not implemented.

## Next milestones

### M1 completion
- Verify the current PR CI run for the fake-QEMU, monitor, PTY, and service tests.
- Run `run_kvm_iso_smoke=true` for the Ubuntu Server ISO lifecycle, when needed.
- Run `run_kvm_guest_boot=true` on a KVM-enabled Linux runner and retain the
  workflow result and QEMU diagnostics as Ubuntu userspace boot evidence.
- For a registered self-hosted machine, pass
  `kvm_runner_labels=["self-hosted","linux","kvm"]`.
- Add an ISO-specific guest-console or installer completion marker if the
  requirement is to prove boot from the exact Server ISO rather than from the
  separately tested Ubuntu cloud disk.

## M2 — Configuration and manager
- Harden versioned `.nvm` config persistence with durable atomic saves and
  stronger path/symlink protections.
- Further restrict monitor control to verified local peers and formalize the
  service identity and lock files as a versioned state format.

### M3 — Storage and virtual hardware
- Virtual disk resize, QCOW2 backing overlays, offline disk snapshots, restore,
  chain inspection and flattening are implemented; extend real qemu-img CI
  coverage and add crash-injection/recovery tests before production claims.
- Live snapshots with RAM/device state require QEMU savevm/blockdev-snapshot
  lifecycle design and guest-consistency coordination; they remain separate
  from the implemented stopped-VM disk snapshots.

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
