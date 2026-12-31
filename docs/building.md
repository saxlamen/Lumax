# Building
Sunshine binaries are built using [CMake](https://cmake.org) and requires `cmake` > 3.25.

## Building Locally

### Compiler
It is recommended to use one of the following compilers:

| Compiler    | Version |
|:------------|:--------|
| GCC         | 14+     |
| Clang       | 17+     |
| Apple Clang | 15+     |

### Dependencies

CMake fetches pinned source dependencies through CPM on the first configure. Initialize the remaining Git submodules
with `git submodule update --init --recursive` before configuring.

Boost `1.89.0` or newer can be supplied as a system package. When a compatible system package is unavailable, CMake
downloads the project-locked Boost release through CPM. Static Boost libraries are preferred on every platform by
default; pass `-DBOOST_USE_STATIC=OFF` to use shared system libraries instead.

Sunshine's build and packaging automation uses packaged static Boost libraries on Arch Linux, Fedora 44 or newer,
Ubuntu 26.04 or newer, macOS with Homebrew, Windows with MSYS2, and FreeBSD. Older supported distributions continue
to use the CPM fallback because their repositories do not meet the minimum Boost version.

On Linux and FreeBSD, Sunshine and the prebuilt FFmpeg libraries use the system's shared libva core and backends.
These components share a private display-context ABI and must come from the same libva build. Sunshine also uses
the system libva headers so its compatibility shims match the installed API. Bundled libva archives and headers
are excluded from the build. The system provides libdrm, the GPU's VA-API driver, and libva's driver configuration.
AppImages use the same system libraries at runtime; they do not bundle libva.

#### Prebuilt Web UI

Sunshine releases publish the platform-independent Web UI as the `@lizardbyte/sunshine` package to npm and GitHub
Packages. The package contains the production assets under `build/assets/web`, so downstream packagers can install the
Web UI without running Node.js or Vite during the native Sunshine build.

#### macOS
You can either use [Homebrew](https://brew.sh) or [MacPorts](https://www.macports.org) to install dependencies.

##### Homebrew
```bash
dependencies=(
  "cmake"
  "doxygen"  # Optional, for docs
  "graphviz"  # Optional, for docs
  "llvm"
  "miniupnpc"
  "node"
  "openssl@4"
  "opus"
  "pkgconf"
)
brew install "${dependencies[@]}"
```

`scripts/macos_build.sh` installs this list itself, so running the script is enough; it is written
out here for building by hand. Boost is absent because CMake fetches the version it needs, and the
generator is Unix Makefiles, so Ninja is not required either. There is no Qt entry: the tray is
native AppKit and the build links no Qt libraries.

If there are issues with an SSL header that is not found:

@tabs_grouped{mac-architecture|:|
  @tab{ Intel |:| ```bash
    ln -s /usr/local/opt/openssl/include/openssl /usr/local/include/openssl
    ```}
  @tab{ Apple Silicon |:| ```bash
    ln -s /opt/homebrew/opt/openssl/include/openssl /opt/homebrew/include/openssl
    ```
  }
}

##### MacPorts
```bash
dependencies=(
  "cmake"
  "curl"
  "doxygen"  # Optional, for docs
  "graphviz"  # Optional, for docs
  "libopus"
  "miniupnpc"
  "ninja"
  "npm9"
  "pkgconfig"
)
sudo port install "${dependencies[@]}"
```

### Clone
Ensure [git](https://git-scm.com) is installed on your system, then clone the repository using the following command:

```bash
git clone https://github.com/SunshineStream/Sunshine.git --recurse-submodules
cd sunshine
mkdir build
```

### Build

```bash
cmake -B build -G Ninja -S .
ninja -C build
```

> [!TIP]
> Available build options can be found in
> [options.cmake](https://github.com/SunshineStream/Sunshine/blob/master/cmake/prep/options.cmake).

### Package
This fork packages for macOS only.

```bash
cpack -G DragNDrop --config ./build/CPackConfig.cmake
```

### Remote Build
It may be beneficial to build remotely in some cases. This will enable easier building on different operating systems.

1. Fork the project
2. Activate workflows
3. Trigger the *CI* workflow manually
4. Download the artifacts/binaries from the workflow run summary

## Native mouse probe

From the repository root, run the following on a Mac with the Developer ID
certificate matching the committed Lumax profile.

```sh
sh tools/macos-verify/build-mouse-probe.sh
cmake-build-mouse/MouseProbe.app/Contents/MacOS/MouseProbe --inspect
```

The local probe shares the Lumax bundle identifier for provisioning. Keep it in
the build directory. Do not install it. Inspection creates a temporary virtual
mouse and verifies that macOS recognizes two 16-bit relative axes without sending
motion. Expect `mouse_relative_xy16=1`.

For a foreground test, unlock the desktop, place the cursor away from screen
edges, release all buttons and keep the mouse still.

```sh
open -n -W --stdout "$PWD/cmake-build-mouse/result.log" "$PWD/cmake-build-mouse/MouseProbe.app"
tail -10 cmake-build-mouse/result.log
```

Check the latest run for `active=1 key=1` and `free=1 captured=1`. The probe
logs a warm-up pair separately, then sends +8 and -8 horizontal counts twice,
briefly disassociating the cursor for the final pair. Both pairs must deliver motion in the expected direction.
Only the first pair should move the cursor. The test restores association on
exit from the captured block. It does not test game or network input.

## VideoToolbox regression tests

After building the test target, run `./cmake-build-macos/tests/test_sunshine --gtest_filter='*VT*'`.
Tracker tests simulate a buffered first frame on either architecture. Check for skipped device tests when hardware encoding is unavailable.
On x86_64, check the session log for `VideoToolbox first frame recovered` only when the standard HEVC encoder stalls at startup.
