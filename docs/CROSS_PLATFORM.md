# Nexa Cross-Platform Plan

## Product goal
Nexa is intended to be usable on **Windows, macOS, Linux, iOS/iPadOS, and Android**, with the same VM/kernel behavior and a platform-appropriate interface. Users should choose their host without changing guest images or learning a different Nexa workflow.

## Architecture rules
- **Portable core:** VM, assembler, executable format, virtual memory, kernel, scheduler, VFS, and guest ABI stay in standard C++20 wherever possible.
- **Host adapters:** host filesystem, storage location, keyboard, display, lifecycle, and platform permissions are isolated behind interfaces. Platform code must not leak into guest semantics.
- **One image format:** guest executable and disk formats are versioned and documented. Host byte order, path syntax, and native filesystem APIs must not alter image compatibility.
- **Optional front ends:** CLI remains the dependable baseline. Desktop UI is optional and uses Qt where supported. Mobile UI is a separate frontend, not a fork of the VM.
- **Capability-aware UX:** mobile exposes only OS-permitted capabilities (such as file import/export and touch drawing). Unsupported capabilities are clearly surfaced.
- **No hypervisor claims:** Nexa is an educational simulator, not hardware virtualization.

## Platform targets

| Host | Target experience | Build / packaging direction |
|---|---|---|
| Windows 10/11 x64 | CLI + Qt desktop, native file dialogs, keyboard/mouse | CMake/MSVC; installer or MSIX later |
| macOS (Apple Silicon + Intel where practical) | CLI + Qt desktop, native windowing | CMake/Apple Clang; signed/notarized DMG later |
| Linux x86_64 (and ARM64) | CLI + Qt desktop, distro-friendly | CMake/GCC/Clang; TGZ bundles Qt6 GUI libraries and xcb plugin while host X11/graphics/ICU dependencies remain system prerequisites; AppImage/Flatpak/deb later |
| iOS/iPadOS | SwiftUI VM editor and constrained simulator with sandbox disk import, attach/detach, and VM-plus-disk snapshots | Xcode + native SwiftUI shell over the C++ core through the C ABI; signing and store delivery remain separate |
| Android | Jetpack Compose VM editor and constrained simulator with Storage Access Framework disk import, attach/detach, and VM-plus-disk snapshots | Gradle + Android NDK/JNI over the C++ core; signed APK/AAB delivery remains separate |

Mobile apps are platform-specific clients, not desktop ports. iOS background execution, storage, memory, JIT restrictions, and App Store rules require a constrained SwiftUI runtime; Android uses the Storage Access Framework and app-private storage. Current prototypes provide bounded VM editing/execution, guest console/input, sandbox disk import/attach/detach, and VM-plus-disk snapshots. Arbitrary native executable loading and unrestricted host access are out of scope.

## User-controlled settings
- Layout: host-native, compact, or touch.
- Theme: system, light, dark.
- Keyboard mapping and shortcuts.
- VM profiles (CPU steps/quantum, RAM, swap policy, disk image).
- Display scaling and pixel canvas.
- Storage/import-export through OS file picker.
- Save-state policy and autosave interval.
- Optional telemetry disabled by default; guest data is never uploaded.

## Milestones
1. Portable build baseline; remove platform assumptions; add Windows/macOS CI and reproducible builds.
2. Desktop UI polish: VM controls, terminal, display/canvas, settings, shortcuts, native file dialogs.
3. Portable data: versioned profiles, safe image import/export, stable paths, migration and save-state checks.
4. Mobile-core audit: isolate dependencies; remove desktop-only APIs from VM/kernel.
5. Complete Android/iOS UX polish, profile catalogues, import/export flows, and suspend/resume recovery validation.
6. Distribution: signed builds, release artifacts, checksums and platform installation instructions.

## Current reality
The repository contains a C++20 VM core and CLI, an optional Qt6 desktop frontend, an Android Jetpack Compose/JNI app, and an iOS SwiftUI/C-ABI app. GitHub Actions is configured for Linux/Windows/macOS desktop builds and packaging checks, Android emulator launch/force-stop/recovery checks, and iOS simulator lifecycle UI tests. These are configured gates, not proof that a particular run passed. Manual-only signed Android APK/AAB and signed iOS `.xcarchive` jobs are now configured behind the `build_signed_mobile` workflow input and documented repository secrets. Those jobs have not been run here; secret provisioning, successful signature verification, notarization, store delivery, and physical-device acceptance remain separate gates.
