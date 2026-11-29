# Cross-platform frontend and recovery milestone

Nexa uses a portable C++20 VM core with a C ABI boundary for native mobile frontends. Desktop and mobile UIs are separate clients of the same core; they do not share a running VM process.

## Desktop multi-session workspace

The Qt multi-session workspace supports independent VM sessions, assembly editing, run/pause/resume/step/reset/stop, breakpoints, guest keyboard input, RAM preview, disk devices, guest disk requests, and VM-plus-disk bundle snapshots.

The GUI and C ABI use the same `GuestDiskQueue` descriptor parser/FIFO implementation, but each frontend owns a separate queue instance. The GUI timer executes at most one host task or guest disk request per tick. The C ABI exposes request IDs and status/error polling, and the caller pumps at most one request with `nexa_disk_process_one`.

## Snapshot integrity and recovery

Qt desktop and mobile C ABI snapshot bundles contain VM state, disk image copies, and a manifest recording bundle version, file sizes, and 64-bit FNV-1a checksums. Both validate the bundle before applying it and keep local rollback copies for handled apply/load failures. The C ABI restore path additionally uses a coordinated transaction journal, per-disk journal links, and a VM commit marker; its subprocess tests exercise recovery after abrupt process termination. The Qt GUI restore path currently has in-process rollback only and is not journaled for abrupt process death.

FNV-1a is an accidental-corruption check, not a cryptographic authenticity mechanism. Do not load untrusted VM state files. Even the journaled C ABI path does not claim protection against every power-loss, filesystem, or storage-device failure.

## Session persistence

On session-tab close, the GUI saves VM state, editor source and attached disk registry below `WorkspacePaths::discover().root/sessions/<session-name>`. Reopening a tab with the same name attempts to recover the VM, source and disk attachments. Disk image files remain at their original paths; missing images are skipped and surfaced as a recovery warning. This is per-session persistence, not a full application-wide session catalogue or automatic recovery of tabs that were never explicitly closed.

## iOS SwiftUI frontend

The XcodeGen project is in `mobile/ios/project.yml`. Its pre-build script compiles `nexa_vm_core` for the active iOS device/simulator SDK and architecture, then links it through `Nexa-Bridging-Header.h`.

The current SwiftUI app provides assembly editing, load/run/pause/step/reset/stop, keyboard input, guest console output, document-picker disk import, disk attach/detach, VM-plus-disk bundle save/restore, and a background snapshot save hook. Session data is stored in the app's documents sandbox; it is not an iCloud or cross-device sync service.

Build on macOS with Xcode and XcodeGen:

```sh
brew install xcodegen
cd mobile/ios
xcodegen generate
xcodebuild -project NexaMachine.xcodeproj -scheme NexaMachine \
  -sdk iphonesimulator -destination 'generic/platform=iOS Simulator' \
  CODE_SIGNING_ALLOWED=NO build
```

## Android Jetpack Compose frontend

The Gradle project is in `mobile/android`. Its Android NDK CMake target builds the JNI bridge against the portable VM core. The Compose app provides assembly editing, load/run/pause/step/reset/stop, keyboard input, guest console output, disk-image attachment through Android's document picker, disk detach/flush, and local VM-plus-disk bundle snapshot save/restore. The selected disk image is copied into app-private storage before attachment. Snapshot bundles are stored in app-private storage and are not automatically exported or backed up; restore requires the same attached disk-device set as the saved bundle.

Build with Android SDK/NDK, Java 17 and Gradle 8.9:

```sh
gradle -p mobile/android assembleDebug
```

## Portable core-only build

```sh
cmake -S . -B build-core \
  -DNEXA_BUILD_HOST_TOOLS=OFF \
  -DNEXA_BUILD_GUI=OFF
cmake --build build-core --target nexa_vm_core
```

## CI coverage

GitHub Actions configures and builds the Qt desktop target and runs CTest on Linux, Windows and macOS. The Linux job builds the Android JNI library and Compose debug APK, runs AndroidJUnit instrumentation that checks launcher visibility and verifies an `ON_STOP` snapshot manifest, then backgrounds/force-stops/relaunches the app and verifies the "Workspace restored" state (including a repeated recovery cycle). The macOS job builds the iOS app for the simulator and runs an XCTest UI lifecycle check that backgrounds, terminates, and relaunches the app; the .xcresult bundle is uploaded as test evidence. Desktop packages, the Android debug APK, and the iOS simulator ZIP each receive SHA-256 checksums that are verified before upload.

These are CI test definitions, not evidence that the current revision has passed. The workflow supports push, pull-request, and manual dispatch triggers; use the GitHub Actions page to start a manual full-matrix verification. A separate manual-only `build_signed_mobile` input enables Android APK/AAB signing and iOS device `.xcarchive` signing when the documented repository secrets are configured; the default push/PR workflow remains unsigned. Consult the latest workflow run for actual platform-by-platform outcomes. Simulator/emulator coverage does not replace physical-device testing, and the iOS archive job does not export an IPA or submit to App Store Connect.


## Release gate follow-up

Use [Release validation](RELEASE_VALIDATION.md) as the evidence checklist for release candidates. In particular, CI launch-smoke tests are process-liveness checks and are not full interactive GUI acceptance tests; Android emulator tests do not prove physical-device compatibility; and iOS core cross-compilation does not establish signed archive or App Store readiness. Report each of those separately.
