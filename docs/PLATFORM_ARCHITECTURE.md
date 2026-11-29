# Nexa platform architecture and mobile roadmap

## Shared VM core
The portable C++20 core owns instruction execution, guest memory, assembly parsing, virtual disk format, VM state serialization, workspace/profile configuration, and deterministic tests. Host UI code should call a narrow façade and never duplicate instruction semantics.

## Desktop (current prototype)
The optional Qt 6 Widgets application provides profiles, source editing, single-step, timer-driven execution, pause/resume, stop/reset, breakpoints, framebuffer display, memory inspection, named snapshots, and virtual-disk image inspection/initialization/import/export. The multi-session workspace also provides independent VM tabs, disk devices and cooperative disk operations. CI configures the Qt frontend on Linux, Windows and macOS, performs launch checks, stages installation and inspects package archives; each run's outcome still needs review.

## Mobile frontends (implemented prototypes)
- iOS/iPadOS: the SwiftUI app wraps the portable C ABI through a bridging header. It provides assembly editing, run/step/pause/stop/reset, guest console and keyboard input, disk-image import through the document picker, disk attach/detach, VM-plus-disk bundle save/restore, and a background snapshot save hook.
- Android: the Jetpack Compose app uses the NDK/JNI bridge and Storage Access Framework. It provides the same core execution controls, guest console/input, disk attachment and flush/detach, local VM-plus-disk bundle save/restore, and an `ON_STOP` persistence hook.
- Mobile execution is bounded and cooperative. Neither app promises that the VM continues running while its host OS suspends or terminates the app.
- The C ABI in `include/nexa/c_api.h` provides session lifecycle, status, RAM, console, keyboard, breakpoints, framebuffer, VM snapshots, disk devices, cooperative guest-disk I/O, and coordinated VM-plus-disk bundle recovery. UI and storage permissions remain native to each platform.

## Multi-session GUI integration (implemented prototype)
The portable `SessionManager` registry owns independent VM instances and stable IDs, names, lifecycle state, program-loaded status, RAM metadata, execution count, and snapshot operations. The Qt multi-session workspace connects independent tabs to session execution, editors, RAM preview, disk registries and cooperative disk queues. Further work is focused on richer UI acceptance tests, session catalogues, event reporting, and platform-specific persistence UX.

## Storage safety
Disk import validates file size against configured capacity before writing. Export should be explicit and destination-selected. Profile clone/import allocates a fresh disk path. VM-plus-disk bundles coordinate VM state and attached disks with manifests, checksums and rollback copies. The C ABI/mobile bundle restore path adds a durable transaction journal and restart recovery; the Qt desktop GUI bundle path currently provides handled-failure rollback only and is not crash-atomic. FNV-1a detects accidental corruption, not forgery. Neither path is a substitute for testing every filesystem, storage device and power-loss scenario.

## Remaining roadmap
1. Obtain green CI evidence for the full desktop/mobile matrix and fix platform-specific failures.
2. Expand desktop GUI interaction and installation tests beyond process-liveness smoke checks.
3. Configure the repository secrets and execute the optional manual signed Android APK/AAB and signed iOS `.xcarchive` jobs; verify the uploaded signatures and checksums.
4. Add signed/notarized desktop distribution where supported, plus reproducible release metadata and SBOM/license inventory.
5. Validate persistence and storage recovery on physical devices and representative filesystems.


## Desktop multi-session workspace

The Qt desktop application includes a separate **Multi-session workspace** tab. Each VM tab owns an independent `SessionManager` instance, assembly editor, execution state, RAM preview, disk-device registry, and cooperative disk-operation queue. Disk attach, detach, flush, and snapshot file operations are scheduled one task per GUI timer tick so long host-side I/O does not run in the same UI callback that handles VM controls. VM-plus-disk snapshots flush attached images before copying them and use local rollback for handled restore failures. The GUI bundle path is a convenient checkpoint, not crash-atomic or power-loss-safe.

## iOS build verification

The macOS CI job builds the SwiftUI iOS simulator app and runs a UI lifecycle test that backgrounds, terminates, and relaunches it. This verifies the simulator build and tested lifecycle path; it does **not** establish device signing, IPA archive, App Store packaging, or physical-device acceptance.
