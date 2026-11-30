# Nexa iOS frontend

The SwiftUI app drives the portable C API through the Nexa bridging header. XcodeGen produces the Xcode project, and its build phase compiles the VM core for the selected iOS SDK.

## Implemented

- One persistent local VM session with assembly load, start, pause, stop, reset, step and keyboard input.
- Disk-image import through the Files document picker, copied into the app's private Documents storage before attachment.
- VM and disk bundle save/restore using the transaction journal and manifest.
- Startup recovery before the workspace is presented.
- Best-effort snapshot save when the scene enters the background and when the view disappears.
- Recovery diagnostics surfaced in the UI.

Execution is intentionally bounded to 128 instructions per timer tick (about every 15 ms) so the interface can remain responsive.

## Build and test

Install Xcode command-line tools, CMake and XcodeGen (brew install cmake xcodegen). From this directory:

```sh
xcodegen generate
xcodebuild -project NexaMachine.xcodeproj -scheme NexaMachine \
  -sdk iphonesimulator \
  -destination 'generic/platform=iOS Simulator' \
  CODE_SIGNING_ALLOWED=NO build
```

The CI workflow also creates an iOS Simulator app archive, runs the app termination/relaunch recovery UI test, and checks the archive checksum.

## Release limitations

The CI simulator build is unsigned and does not prove installation on a physical iPhone or iPad. A signed distribution archive still requires an Apple Distribution certificate, matching provisioning profile and team ID in the repository's signing secrets. Physical-device launch, App Store Connect configuration, entitlements and distribution verification remain outstanding. Background persistence is best-effort: iOS may suspend or terminate an app under system execution limits, so users should save important work explicitly before leaving the app.
