# Nexa Desktop VM Manager

The optional Qt 6 desktop frontend now includes a basic profile-aware workflow.

## Build
```sh
cmake -S . -B build -DNEXA_BUILD_GUI=ON
cmake --build build --target nexa_gui
```
Qt 6 Widgets is required. If Qt is not detected, the CLI build continues and CMake skips the desktop target.

## Controls
- Profile selector: loads the selected profile's RAM setting into a fresh VM.
- **Clone**: copies profile settings to a new profile and allocates a fresh disk path.
- **Delete**: removes the profile JSON while retaining its disk image.
- **Import / Export**: transfer profile JSON settings; import creates a fresh disk image.
- **New profile**: prompts for profile name, RAM size (1–65,536 bytes), and disk size (1–128 MiB).
- **Open .nexa**: loads source text into the editor.
- **Step / Reset**: execute one instruction or create a fresh VM.
- **Set / Clear breakpoints**: configure or clear instruction-address breakpoints.
- **Send input**: queue keyboard bytes for guest INPUT instructions; Enter appends a newline.
- **Export log**: save the current console transcript to a text file.
- **Start / Pause / Resume / Stop / Reset**: timer-driven execution lifecycle controls. Stop halts the guest; Reset creates a fresh VM.
- **Disk info / Flush disk**: inspect configured image metadata or initialize/flush a disk image.
- **Import disk / Export disk**: import an image only if it fits configured capacity; export to a chosen file.
- **Save / Restore / Delete snapshot**: save, restore, or remove VM execution state under the selected profile.

Snapshots capture VM state, not the virtual disk image. Disk images and profile definitions remain separate workspace assets. The GUI disk actions manage image files only; virtual disks are not yet connected to guest block-device instructions. Profiles use configured RAM settings.

Workspace is discovered through `NEXA_HOME` or the default `~/.nexa` (Windows uses the user profile home).

See [platform architecture and mobile roadmap](PLATFORM_ARCHITECTURE.md) for the shared-core design and future native frontends.


## Multi-session VM control center

The Multi-session workspace includes a shared overview above the VM tabs. It refreshes automatically and reports each session's lifecycle state, program counter, executed instruction count, configured RAM capacity, attached disk count, and total attached disk capacity. Aggregate capacity totals help compare sessions; they are configured capacities, not live memory-allocation or disk-usage measurements.

Select a row to activate its VM tab, then use **Start / Resume**, **Pause**, **Stop**, or **Reset** to control that session. Faulted sessions trigger a visible workspace alert; inspect the selected session's console before resetting it. Existing per-tab controls remain available.


## Performance and fault diagnostics

The VM control center samples each session approximately twice per second and keeps the latest 60 samples in memory. It reports current and peak guest instructions per second, a recent throughput sparkline, current non-zero RAM-content bytes, and a RAM-content percentage trend. Guest instruction throughput measures simulated guest instructions, not host CPU utilization. Non-zero RAM content describes bytes whose current value is non-zero; it is not allocator usage, resident pages, or free memory. These short histories are in-memory dashboard telemetry and are not persisted with VM snapshots.

When execution faults, the control center retains and displays the exception text captured by the session UI, alongside the affected session name. Inspect the error before resetting the VM; resetting clears the last fault detail and starts a fresh performance history.
