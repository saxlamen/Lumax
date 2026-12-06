<div align="center">
  <img
    src="src_assets/macos/build/lumax.svg"
    alt="Lumax icon"
    width="256"
/>
  <h1 align="center">Lumax</h1>
  <h4 align="center">Self-hosted game stream host for Moonlight, built for the Mac.</h4>
</div>

<div align="center">
  <a href="LICENSE"><img src="https://img.shields.io/badge/license-GPL--3.0--only-blue.svg?style=for-the-badge" alt="License: GPL-3.0-only"></a>
  <a href="https://github.com/saxlamen/Lumax/stargazers"><img src="https://img.shields.io/github/stars/saxlamen/Lumax.svg?logo=github&style=for-the-badge" alt="GitHub stars"></a>
  <a href="https://github.com/saxlamen/Lumax/releases"><img src="https://img.shields.io/badge/macOS-15.0%2B-black.svg?style=for-the-badge&logo=apple&logoColor=white" alt="Requires macOS 15.0 or newer"></a>
</div>

## ℹ️ About

Lumax is a self-hosted game stream host for Moonlight that runs on macOS. It is a fork of
[Sunshine](https://github.com/LizardByte/Sunshine) rebuilt around the Mac platform layer: the Linux
and Windows platform targets are not part of this build, and what remains is VideoToolbox encoding,
ScreenCaptureKit capture, Core Audio taps, CGVirtualDisplay and the native HID gamepad path, wrapped
in a menu bar app rather than a background service.

Pair it from any Moonlight client and stream your desktop or a game window with the low latency
Sunshine is known for. Configuration and pairing happen in the web UI upstream provides, extended
with the macOS options listed below.

## ✨ What Lumax adds over upstream

| Area | What it does |
|---|---|
| HDR | Captures HDR through ScreenCaptureKit and synthesises HDR10 mastering metadata, on by default. `capture_dynamic_range_macos` chooses `sdr`, `hdr_local` or `hdr_canonical`, and four tunables override the derived peak, black, MaxCLL and MaxFALL. [docs/macos_hdr.md](docs/macos_hdr.md) records the measurements behind the thresholds. |
| System audio | Captures all system output through Core Audio taps, alongside microphone capture, with a drop-one-oldest queue policy. |
| Virtual displays | Creates an on-demand virtual display matching what the client asked for, in a separate `vd_helper` process so a display failure cannot take the host with it. Displays are reused across sessions and keep their scaling through rebuilds via a deterministic serial. |
| Gamepads | Presents a native macOS HID gamepad in one of two descriptor modes, standard Xbox (Usage 0x05) or generic joystick (Usage 0x04), with keyboard and mouse injection as a fallback. |
| Input | Bidirectional clipboard sync, pixel-based smooth scrolling with inertia, dynamic bitrate, a cursor toggle that applies to a running session, and a per-session display name override for capture. |
| Menu bar app | A native AppKit tray instead of Qt: permission state at a glance, start at login through `SMAppService`, and a first-run guide that opens the pane for whichever macOS permission is still missing. |
| Packaging | A DMG with a checkbox installer, signed and notarised when a Developer ID identity is configured, and checked end to end after the build. It is produced from a desktop session so the Finder layout step can run. |

## 🖥️ Requirements

- **macOS 15.0 or newer.** That is the deployment target the build declares. The bundled
  third-party libraries can raise the real floor: a DMG built on a newer macOS carries that
  machine's dependencies, so build in CI or on the oldest system you intend to support.
  [CMakeLists.txt](CMakeLists.txt) explains where that boundary comes from.
- **Apple Silicon or Intel.** HDR capture dynamic range needs Apple Silicon and macOS 15 or newer.
- **A Moonlight client** on the device you want to play from.
- **Screen Recording and Accessibility** permission. Lumax asks for what it needs on first run and
  lists the state of each in the tray menu; system audio and microphone capture declare their own
  usage strings and are granted the same way.

## 📦 Install

Download the DMG from [Releases](https://github.com/saxlamen/Lumax/releases), open it, and run the
installer, or drag `Lumax.app` into Applications. The image also contains the application directly,
under a hidden `.Lumax` folder next to the installer.

A build that was not signed with a Developer ID identity and notarised will be held by Gatekeeper
on first launch: right-click the app, choose **Open**, and confirm.

## 🔨 Build from source

You need Xcode command line tools and CMake 3.24 or newer.

```bash
./tools/macos-dmg/lumax-dmg.command --full
```

That configures, builds, packages and then verifies the DMG, leaving it on the desktop as
`Lumax-<version>-<arch>.dmg`. Useful flags:

| Flag | Effect |
|---|---|
| `--full` | Re-run CMake, build and package. Use this after changing code. |
| *(none)* | Re-package an existing build tree, re-running the build only if the signing identity changed. |
| `--unsigned` | Skip signing and notarisation, to check the pipeline itself. |
| `--release` | Sign with a Developer ID profile and notarise. |
| `--dev` | Sign with an Apple Development profile, for testing Virtual HID locally. |
| `--profile=X` | Choose a profile by name, file name or path. |

Run it from a desktop session rather than over SSH. The last packaging step drives Finder through
AppleScript to arrange the DMG window, and a background session has no interactive Finder to
answer, so it waits forever.

`scripts/macos_build.sh` is the layer underneath and can be driven directly.

## ⚙️ Configuration

Once running, open <https://localhost:47990> in a browser to pair clients and change settings. The
macOS options — HDR, virtual display, cursor, smooth scrolling, gamepad descriptor mode, clipboard
sync — are in the same tabs as everything else. Every option is documented in
[docs/configuration.md](docs/configuration.md).

## 📚 Documentation

| Document | What is in it |
|---|---|
| [docs/configuration.md](docs/configuration.md) | Every configuration option, with defaults and choices. |
| [docs/macos_hdr.md](docs/macos_hdr.md) | The HDR capture measurements, the thresholds derived from them, and what an HDR session still has to answer. |
| [docs/macos_migration.md](docs/macos_migration.md) | Moving between builds, and what to check afterwards. |
| [docs/macos_latency_audit.md](docs/macos_latency_audit.md) | The capture, encode, audio and input latency audit, with its review and the thread that converged the two. |
| [docs/troubleshooting.md](docs/troubleshooting.md) | Common failures and how to read the log. |
| [docs/api.md](docs/api.md) | The REST API upstream exposes. |

Some documents inherited from upstream still describe Linux, Windows or FreeBSD builds; those have
not been adapted to this fork yet.

## 🙏 Attribution

Lumax is a fork of [Sunshine](https://github.com/LizardByte/Sunshine), copyright the Sunshine
contributors and LizardByte, licensed **GPL-3.0-only**. The upstream license text is kept in
[LICENSE](LICENSE) and the third-party notices in [NOTICE](NOTICE).

This fork modifies Sunshine for macOS: the Linux and Windows backends are removed, the macOS capture
and encode path is rewritten around VideoToolbox and ScreenCaptureKit, and HDR, virtual display,
native HID gamepad, clipboard and smooth scrolling support are added. Those changes are recorded
commit by commit in the history, and the macOS specific measurements and decisions are documented
under `docs/`.

## ❓ Support

Open an [issue](https://github.com/saxlamen/Lumax/issues) with the log from
`~/.config/sunshine/sunshine.log` and what you expected to happen.