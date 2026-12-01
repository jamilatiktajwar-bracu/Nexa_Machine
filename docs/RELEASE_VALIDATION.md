# Release validation and readiness checklist

Last updated: 2026-11-30

This checklist separates source-level features, automated CI evidence, and release-signing evidence. A green test suite is not equivalent to a signed release or a real-device installation.

## Required gates

### 1. Portable core
- [ ] Configure with host tools and GUI disabled.
- [ ] Build `nexa_vm_core` with each supported compiler/toolchain.
- [ ] Run CTest and record the exact commit SHA, platform, compiler, and test summary.
- [ ] Confirm no desktop-only dependency is pulled into the core target.

### 2. Desktop matrix
- [ ] Linux: configure/build with Qt Widgets required; CTest; two GUI launch/termination smoke attempts under a virtual display; staged install; package archive contents.
- [ ] Windows: configure/build with Qt; CTest; deploy Qt runtime; two GUI launch/termination attempts; staged install using an absolute CMake prefix (required by Qt's `qt.conf` deployment check); ZIP content checks.
- [ ] macOS: configure/build with Qt; CTest; two GUI launch/termination attempts; staged install; create a Qt-deployed `.app` bundle, zip and extract it, verify its ad-hoc signature and launch/relaunch the extracted app twice; verify package/app checksums.
- [ ] Verify the staged CLI executes its platform diagnostic command and the installed GUI launches, remains alive, terminates, and relaunches twice from the actual CMake install prefix on Linux, Windows, and macOS; archive presence alone is insufficient.
- [ ] Run the real interactive CLI address-safety CTest: confirm address `0` works for `mem`, `mem-write`, `watch`, and `unwatch`, and address `65536` is rejected by all four before narrowing to the 16-bit guest address type.

### 3. Mobile build and lifecycle
- [ ] Android: JNI native library build, Gradle debug/release build, emulator boot check, AndroidJUnit native VM and fresh-context snapshot tests; the external emulator shell harness then exercises launcher startup, waits for the synchronous durable `ON_STOP` bundle commit (including a valid `NEXA_BUNDLE 2` manifest), repeats force-stop/relaunch recovery, and verifies final "Workspace restored" state after AndroidJUnitRunner exits.
- [ ] iOS: simulator app build and launch smoke; XCTest UI lifecycle test backgrounds, terminates and relaunches the app; archive with signing configured separately. CI uploads the .xcresult; wait for a green run before marking this passed.
- Android CI dependency resilience: setup-java restores the Gradle dependency cache, and `.github/scripts/gradle-retry.sh` retries only transient repository/network failures (HTTP 429/502/503/504, timeouts, connection resets, and temporary DNS failures). Compilation, configuration, and other non-transient errors fail immediately. `tests/gradle_retry_helper_tests.sh` simulates both a recoverable 429 and a permanent compilation failure; the Linux desktop CI job runs this regression test before the platform build.
- [ ] Record signing identity, provisioning profile, bundle identifier, and artifact SHA-256 for signed deliverables. Never report signed artifacts unless the signing job completed and the signature was inspected.

### 4. Recovery and storage integrity
- [ ] VM-plus-disk snapshot bundle: verify manifest version, file lengths, and checksums before applying. New version-2 saves publish immutable generation payloads and atomically switch the manifest only after every payload is durable; retain version-1 read compatibility.
- [ ] Fault injection: corrupt manifest, checksum, truncated state, missing disk, and mismatched attached-device set; assert restore fails without changing the live session.
- [ ] Rollback test: inject failure after VM state apply and after disk copy; verify both VM and disk return to pre-restore state. C API regression tests also assert that restore diagnostics report `RESTORE_FAILED` rather than preserving a successful preflight recovery status.
- [ ] Crash-consistency boundary: C API/mobile snapshot saves publish an immutable generation and atomic manifest commit point; restore uses a coordinated transaction journal and subprocess crash/restart tests; the Qt GUI bundle path still uses in-process rollback only. Keep those guarantees distinct. Power-loss durability is not claimed unless tested with durable writes and an appropriate test harness.
- [ ] Repeated save/restore cycles; the desktop CI matrix now repeats the snapshot journal and C API crash-recovery tests three times per OS. Review the run result and test logs before marking this passed.
- [ ] Snapshot journal validation rejects target/backup aliasing, duplicate target or backup paths, journal-control and sidecar collisions, stale rollback staging files, and verifies complete sidecar mappings before changing disk files. Relative-path recovery must remain stable across working-directory changes.
- [ ] Direct single-disk journal recovery rejects missing/corrupt rollback images without changing target bytes, preserves the journal and backup for repair, and succeeds on retry after restoring the backup.
- [ ] Journal parser rejects invalid magic/version/phase, excessive entry counts, truncated entries, and trailing data before any recovery mutation.
- [ ] A durable VM commit marker must never be accepted alongside a PREPARED disk coordinator; C API restart recovery must reject that contradiction without changing disk images or deleting rollback material.

### 5. Release artifacts
- [ ] Clean build from a fresh checkout.
- [ ] Package listing and install/launch verification on the target OS.
- [ ] Desktop packages, the macOS `.app` ZIP, Android debug APK, iOS simulator ZIP, source SPDX SBOM, Grype vulnerability report, and package license inventory have SHA-256 generation and verification before upload; the `artifact-integrity` CI job downloads all eight evidence artifacts again, verifies every listed digest and exact archive coverage, checks desktop build commit/platform metadata, validates SPDX, Grype, and license-inventory JSON structure, inspects ZIP/TAR contents, and requires the iOS XCTest `.xcresult` evidence.
- [ ] Source-level SPDX 2.x SBOM is generated from the checkout, SHA-256 checksummed, uploaded as a workflow artifact, downloaded again by the independent integrity job, and schema/identifier validated; the same SBOM is scanned by Grype and its JSON findings report is checked and checksummed. A deterministic per-package license inventory records declared/concluded license fields and explicitly counts `NOASSERTION` packages; it must match the SPDX package count and is included in the same checksum manifest. Vulnerability findings are reported with `fail-build: false` for triage rather than silently treated as an automatic release approval; confirm a green CI run before marking this passed.\n- [ ] Runtime/binary dependency inventories for each platform package and license notices are included with published release assets.
- [ ] Release notes enumerate known limitations and supported host/architecture combinations.
- [ ] Signing, notarization, and store submission are separately verified where applicable.

## Evidence record

For each gate, capture the workflow URL and result, commit SHA, artifact name, checksum, and test log. Keep this record attached to the release candidate. Use **Not run**, **Blocked**, **Failed**, or **Passed**—do not turn missing evidence into a pass.

## Known scope boundary

Nexa Machine is a portable educational VM and OS-kernel simulator, not a hardware hypervisor or bootable production OS. FNV-1a snapshot checksums detect accidental corruption but are not authentication. GUI smoke tests and simulator/emulator tests do not replace testing on physical devices. Mobile release signing and platform store readiness must be verified independently.

## Optional signed-mobile workflow

The `workflow_dispatch` trigger includes a `build_signed_mobile` boolean input, defaulting to false. Enable it only after the repository secrets below have been configured. The signing jobs are skipped during ordinary push and pull-request CI runs.

### Android APK/AAB secrets
- `NEXA_ANDROID_KEYSTORE_BASE64`: base64-encoded release keystore.
- `NEXA_ANDROID_STORE_PASSWORD`: keystore password.
- `NEXA_ANDROID_KEY_ALIAS`: release key alias.
- `NEXA_ANDROID_KEY_PASSWORD`: release key password.

The job runs `bundleRelease` and `assembleRelease`, verifies the APK with `apksigner`, verifies the AAB with `jarsigner`, and publishes SHA-256 checksums with the signed artifacts. When both signed mobile jobs succeed on the same workflow-dispatch run, `signed-artifact-integrity` downloads the signed APK/AAB and iOS `.xcarchive` again, verifies their SHA-256 manifests and archive structure, and checks the signed iOS Team ID evidence is included in the checksum manifest.

### iOS archive secrets
- `NEXA_IOS_DISTRIBUTION_P12_BASE64`: base64-encoded Apple Distribution certificate and private key in PKCS#12 format.
- `NEXA_IOS_DISTRIBUTION_P12_PASSWORD`: PKCS#12 import password.
- `NEXA_IOS_PROVISIONING_PROFILE_BASE64`: base64-encoded provisioning profile whose application identifier exactly matches the configured team ID plus `org.nexa.machine`.
- `NEXA_IOS_TEAM_ID`: Apple Developer team identifier.

The job imports the certificate into an ephemeral CI keychain, installs the provisioning profile, creates a device-targeted `.xcarchive`, verifies the app signature and Team ID, and uploads the archive with SHA-256 metadata. It does not export an IPA or submit the app to App Store Connect.

Never commit signing files or secret values to the repository. Do not enable the signed-mobile input until credentials, certificate expiry, bundle identifier, and provisioning-profile entitlements have been independently checked.
