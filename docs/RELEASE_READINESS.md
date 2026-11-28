# Release Readiness Audit

This checklist separates implemented automation from verified release outcomes. A workflow definition is not evidence that a run passed.

## Automated CI gates

- [ ] Linux, Windows, and macOS configure/build/CTest jobs complete successfully on the release commit.
- [ ] Desktop GUI smoke and restart checks pass on supported CI runners.
- [ ] Staged installation contains CLI and GUI executables.
- [ ] CPack archive contents are inspected and package smoke checks pass.
- [ ] Release metadata and SHA-256 checksum files are generated and checked.
- [ ] Android native core, debug APK, and emulator instrumentation tests pass.
- [ ] iOS simulator core/app build and app termination/relaunch test pass.

## Manual release validation still required

- [ ] Install and launch the packaged app on a clean Windows machine.
- [ ] Install and launch the packaged app on a clean macOS machine; validate app bundle and Qt runtime deployment.
- [ ] Install and launch the packaged app on a clean Linux environment outside CI.
- [ ] Validate Android APK/AAB signing, install, force-stop/relaunch, and data recovery on a physical device.
- [ ] Validate iOS archive signing, provisioning, install, terminate/relaunch, and recovery on a physical device.
- [ ] Confirm signing identities, notarization (macOS), and distribution credentials are configured securely.
- [ ] Verify every release artifact checksum after upload/download.
- [ ] Test snapshot journal recovery with process-kill fault injection and corrupted/truncated journal/backup fixtures.
- [ ] Review platform-specific permissions, storage migration, and rollback behavior.

## Known scope limitations

- Nexa is a VM/OS simulator, not a hardware hypervisor or bootable standalone OS.
- FNV-1a snapshot checksums detect accidental corruption; they do not authenticate snapshots.
- iOS and Android frontends have platform-specific limitations and do not yet expose every desktop capability.
- CI simulator/cross-build coverage is not equivalent to physical-device or signed distribution verification.

## Release sign-off

Record the release commit SHA, CI run URL, artifact names, SHA-256 values, test-device/OS versions, signing status, and unresolved risks before marking a release ready.
