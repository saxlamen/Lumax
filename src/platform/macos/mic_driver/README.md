# Lumax Virtual Microphone (`LumaxMic.driver`)

`AudioServerPlugIn` (`CFPlugIn`) skeleton exposing **Lumax Virtual Microphone** (mono, 48,000 Hz, `LinearPCM` `Float32`, non-interleaved/native) for macOS.

## Verified `coreaudiod` Sandbox & IPC Findings (macOS 27.2.1 / Build 26B131)

Inspected `/System/Library/Sandbox/Profiles/com.apple.audio.coreaudiod.sb` and `<CoreAudio/AudioServerPlugIn.h>`:

1. **POSIX Shared Memory (`shm_open` / `mmap`) — PERMITTED (Unrestricted)**
   - `com.apple.audio.coreaudiod.sb` line 143 contains `(allow ipc-posix-shm)` with **no name or prefix restriction**.
   - `<sys/posix_shm.h>` defines `PSHMNAMLEN = 31` (31 bytes max including leading `/`).
   - Because `coreaudiod` runs as `_coreaudiod` (uid 202) while `Lumax.app` runs in the user session, `Lumax.app` should create the shared-memory object with read permission for others (e.g. `0644`) so the driver can `shm_open(..., O_RDONLY, 0)` and `mmap(..., PROT_READ, MAP_SHARED, ...)` without needing `0666` / `umask` workarounds.
   - `shm_open` + `mmap` must be performed outside the real-time IO thread (e.g., in `Initialize` or `StartIO`), leaving `DoIOOperation` (`CA_REALTIME_API`) strictly lock-free and syscall-free.

2. **Mach / XPC (`mach-lookup`, `xpc_shmem`) — RESTRICTED**
   - `com.apple.audio.coreaudiod.sb` lines 109–133 & 167–170 restrict `mach-lookup` to explicit Apple system services, `(global-name-prefix "com.apple.audio.asp-driver-app.")`, and `(extension "com.apple.audio.driver-host.mach-service-name")`.
   - `<CoreAudio/AudioServerPlugIn.h>` documents that an `AudioServerPlugIn` must list any third-party Mach services in `Info.plist` under `AudioServerPlugIn_MachServices` for the driver host to issue the `com.apple.audio.driver-host.mach-service-name` sandbox extension.
   - `xpc_shmem` relies on an XPC/Mach connection, so it would require registering a Mach service in `Lumax.app` (or a LaunchAgent) plus `AudioServerPlugIn_MachServices`. Direct `shm_open` + `mmap` avoids Mach/XPC setup and works out of the box under `(allow ipc-posix-shm)`.

3. **Filesystem (`file-read*`, `file-write*`) — RESTRICTED**
   - `com.apple.audio.coreaudiod.sb` limits `file-read*` to `/System/Library/Audio/Plug-Ins/HAL`, `/Library/Apple/Audio/Plug-Ins/HAL`, `/Library/Audio/Plug-Ins/HAL`, `/Library/Preferences/Audio`, `/System`, `/Library/Frameworks`, `(param "TMPDIR")` (daemon-private `_coreaudiod` TMPDIR), and system metadata paths.
   - `file-write*` is limited to `(param "TMPDIR")`, `/Library/Preferences`, `/Library/Preferences/Audio`, `/Library/Preferences/Audio/Data`, and `/dev/dtracehelper`.
   - User-writable paths such as `/tmp`, `/Users/...`, or `/Library/Application Support/...` are **denied**. File-backed ring buffers in `/tmp` will fail inside `coreaudiod`.

## macOS 15+ / 27 `AudioServerPlugIn` Caveats

- **Install location & reload:** Bundles must be installed into `/Library/Audio/Plug-Ins/HAL/LumaxMic.driver` (requires root privileges) and reloaded by restarting `coreaudiod`.
- **No CoreAudio client HAL calls:** `<CoreAudio/AudioServerPlugIn.h>` forbids calling client HAL APIs (`AudioObjectGetPropertyData`, etc.) from inside an `AudioServerPlugIn`. Only link `CoreFoundation.framework`.
- **Code signing:** `com.apple.audio.coreaudiod.sb` includes `(allow process-codesigning-status*)`; production builds must be Developer ID signed.
- **Real-time thread rules:** `GetZeroTimeStamp`, `BeginIOOperation`, `DoIOOperation`, and `EndIOOperation` (`CA_REALTIME_API`) run on a real-time deadline thread and must never allocate, block on locks, or perform I/O syscalls.
- **Executable packaging only for DriverKit:** `Load As Application` (`-e _AudioServerPlugInMain`) is only needed when accessing a DriverKit extension with `com.apple.developer.driverkit.userclient-access`. Standard `BNDL` `CFPlugIn` packaging (`CFPlugInTypes` UUID `443ABAB8-E7B3-491A-B985-BEB9187030DB`) is used here.

## Standalone Build Verification

```sh
mkdir -p /tmp/LumaxMic.driver/Contents/MacOS
cp src/platform/macos/mic_driver/Info.plist /tmp/LumaxMic.driver/Contents/Info.plist
plutil -lint /tmp/LumaxMic.driver/Contents/Info.plist
clang -bundle -std=c11 -Wall -Wextra -Werror -O2 -framework CoreFoundation \
  -o /tmp/LumaxMic.driver/Contents/MacOS/LumaxMic \
  src/platform/macos/mic_driver/LumaxMicDriver.c
codesign --force --sign - /tmp/LumaxMic.driver
codesign --verify --verbose=2 /tmp/LumaxMic.driver
```
