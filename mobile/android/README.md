# Nexa Android app

The Android frontend is a Jetpack Compose application backed by the native VM core through JNI and the C API.

## Implemented

- Local VM session with assembly editing, load, start, pause, stop, step, reset and guest console output.
- Keyboard input and disk-image attachment through the Storage Access Framework.
- Imported disk images are copied into the app's private files directory before attachment.
- Snapshot restore and startup recovery for the VM plus attached disk bundle.
- A synchronous durable snapshot request from the Activity's ON_STOP callback, with success/failure details in logcat.
- Recovery diagnostics shown in the app.

The native context is owned by the screen lifecycle. Native calls are expected to be serialized; the current Compose execution loop and lifecycle callback run through the UI lifecycle, while persistence I/O is dispatched to the I/O dispatcher.

## Build the Android application

Use Android Studio with JDK 17, Android SDK 35, NDK 27.2.12479018 and CMake 3.22.1. Open mobile/android, sync Gradle, then run the app configuration on an API 26+ emulator or device. With Gradle 8.9 installed:

```sh
gradle -p mobile/android assembleDebug
gradle -p mobile/android connectedDebugAndroidTest
```

The CI workflow builds a debug APK, verifies its SHA-256 checksum, runs native instrumentation tests, then launches the app and exercises background-save, force-stop and relaunch recovery cycles. Emulator checks do not replace physical-device testing.

## Release limitations

The debug APK is not a signed distribution release. A signed APK/AAB build requires the Android keystore and credentials in the configured repository secrets and an explicit signed-release workflow dispatch. Physical-device install/upgrade testing, Play Console configuration, store listing and final distribution verification remain outstanding. Android may terminate a background process under system pressure; explicit snapshot saves are recommended before critical work.
