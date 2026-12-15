<div align="center">
  <img
    src="src_assets/macos/build/lumax.svg"
    alt="Lumax icon"
    width="256"
/>
  <h1 align="center">Lumax</h1>
  <h4 align="center">Self-hosted game stream host for Moonlight, built for the Mac.</h4>
</div>

<p align="center">
  <a href="README.md">English</a> ·
  <a href="README.zh-Hant.md">繁體中文</a> ·
  <a href="README.zh-Hans.md">简体中文</a>
</p>

<div align="center">
  <a href="LICENSE"><img src="https://img.shields.io/badge/license-GPL--3.0--only-blue.svg?style=for-the-badge" alt="License: GPL-3.0-only"></a>
  <a href="https://github.com/saxlamen/Lumax/stargazers"><img src="https://img.shields.io/github/stars/saxlamen/Lumax.svg?logo=github&style=for-the-badge" alt="GitHub stars"></a>
  <a href="https://github.com/saxlamen/Lumax/releases"><img src="https://img.shields.io/badge/macOS-15.0%2B-black.svg?style=for-the-badge&logo=apple&logoColor=white" alt="Requires macOS 15.0 or newer"></a>
  <a href="https://ko-fi.com/saxcave"><img src="https://img.shields.io/badge/Ko--fi-Support%20Lumax-ff5e5b?style=for-the-badge&logo=ko-fi&logoColor=white" alt="Support Lumax on Ko-fi"></a>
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

## 🕰️ From Lumen to Lumax

Lumax grew out of **Lumen**, an earlier macOS focused fork of Sunshine. Lumen tracked a newer
upstream release than the one this branch started from, and when the two were reconciled the result
was restructured rather than merged: Linux and Windows were dropped, the macOS capture path was
rewritten around a session loop, and the features worth keeping were carried across one at a time.

Lumen lives at [github.com/lumaaaaaa/Lumen](https://github.com/lumaaaaaa/Lumen), and the split below
was read off its tree rather than assumed. `vd_helper`, `virtual_display`, `hid_gamepad`, `misc`,
`av_audio` and `sc_capture` exist on both lines. The ScreenCaptureKit audio path (`sc_audio`),
`nv12_zero_device` and `get_display_origin` exist only on the Lumen side, while `smooth_scroll`,
`hdr_capture`, `permissions`, `tray_macos.mm`, `sc_capture_loop`, `vt_encoder`, `clipboard_macos`
and `gamepad_bridge` exist only here.

One consequence is worth knowing about: Lumen captured system audio through ScreenCaptureKit, which
works from macOS 12.3, while Lumax uses Core Audio taps, which need macOS 14 or newer. Since Lumax
targets 15.0 anyway this costs nothing today, but it is why the requirement is stated as it is.

## ✨ Features

### Carried over from Lumen

| Area | What it does |
|---|---|
| Virtual displays | Creates an on-demand virtual display matching what the client asked for, in a separate `vd_helper` process so a display failure cannot take the host with it. |
| Gamepads | Presents a native macOS HID gamepad, with keyboard and mouse injection as a fallback. Lumax carries this considerably further than the version it arrived with. |

### Added in Lumax

| Area | What it does |
|---|---|
| HDR | Captures HDR through ScreenCaptureKit and synthesises HDR10 mastering metadata, on by default. `capture_dynamic_range_macos` chooses `sdr`, `hdr_local` or `hdr_canonical`, and four tunables override the derived peak, black, MaxCLL and MaxFALL. [docs/macos_hdr.md](docs/macos_hdr.md) records the measurements behind the thresholds. |
| System audio | Captures all system output through Core Audio taps, alongside microphone capture. |
| Smooth scrolling | Pixel-based smooth scrolling with inertia, plus scroll diagnostics for measuring it. |
| Permission handling | A first-run guide that opens the pane for whichever macOS permission is still missing, start at login, and the state of every permission in the tray menu. |
| Input details | Drop-one-oldest audio queue policy, a cursor toggle that applies to a running session, and persistence of that choice. |
| Pen and touch | Pens arrive through a native Quartz tablet, with barrel rotation carried beside the tip azimuth and Apple Pencil side buttons. A per-session classifier turns touchscreen contacts into taps, drags, scrolls and pinches, and `mac_native_touch` can instead hand macOS a real virtual touchscreen. |
| Trackpad | A Magic Keyboard or Magic Trackpad on the client reaches the host as a real touchpad rather than a mouse and scroll wheel, so two-finger scrolling and pinch behave as they do on a laptop. |
| USB streaming | A client connected over USB receives video through the same connection instead of a UDP path that does not exist there. |
| Menu bar app | A native AppKit tray replacing the Qt one, so the app has no Qt runtime to carry. |
| Capture path | Rewritten around an explicit session loop (`sc_capture_loop`) with a per-session display name override, which is what makes HDR and virtual display behaviour predictable across sessions. |
| Encoding | A dedicated VideoToolbox encoder module, including dynamic bitrate. |
| Clipboard | Bidirectional clipboard sync between host and client. VoidLink carries text and images; Artemis carries text. See [Client support](#-client-support-voidlink). |
| Gamepad descriptor | A choice of standard Xbox (Usage 0x05) or generic joystick (Usage 0x04) presentation. |
| Virtual display lifecycle | Displays are reused across sessions, keep their scaling through rebuilds via a deterministic serial, and support `Keep Always On` / `Keep as Main Display` persistence (`LaunchAgent` IPC with automatic state restoration across restarts/updates and self-cleanup on uninstall). |
| Virtual microphone (`LumaxMic`) | Receives client microphone Opus audio and feeds a native CoreAudio HAL virtual microphone (`LumaxMic.driver`) manageable directly from the menu bar or Web UI. |
| Power & updates | Holds an `IOPMAssertion` (`Prevent Sleep`, toggleable from the tray) during operation, and integrates Sparkle 2 signed auto-updates with helper handoff. |
| Web UI & diagnostics | Frequency-ordered settings tabs, macOS Virtual Devices controls (`Troubleshooting`), and `GET /api/sessions` with per-stage pipeline timing metrics. |
| Packaging | A DMG with a streamlined installer/updater, Developer ID signing and notarisation, and a pure native macOS bundle free of Qt and ICU runtimes. |

## 📱 Client support: VoidLink

Lumax carries a set of host-side additions written for one particular client,
[VoidLink](https://github.com/ExecFox/VoidLink): a touch oriented, controller friendly Moonlight
client for iOS and tvOS, built on Limelight and itself GPL-3.0.

If you are pairing an iPad, iPhone or Apple TV, start there. It is also the client Lumax was
measured against: section 10.9 of [docs/macos_hdr.md](docs/macos_hdr.md) reads what VoidLink does
with HDR10 metadata, and the on-device A/B in section 12 was taken on an iPad Pro M4 running it.

What Lumax implements for it:

| Addition | What it lets the client do |
|---|---|
| `GET /displays` | Enumerate the host's displays, each with its index, name, device id, whether it is the primary one, and the scale percentages the host can report or set. |
| `useVdd` on session launch | Ask for a virtual display for that session instead of a physical one. |
| `display_name` on session launch | Capture a named display rather than the one the host chooses. |
| `change_bitrate` | Raise or lower the bitrate while a session is already running. |
| Clipboard sync | Move text and PNG images between host and client in both directions. |
| `POST /clipboard/blob` and `GET /clipboard/blob/{id}` | Carry an item too large for one control-stream frame: upload the bytes, then name the returned id in a reference frame. |

These extend the protocol surface rather than changing it, so a client that never sends them is
unaffected and any Moonlight client can still pair and stream.

### Clipboard sync: VoidLink or Artemis

Clipboard sync is not part of the base Moonlight protocol, and Lumax reaches it two ways.

| Client | Platforms | Text | Images |
|---|---|---|---|
| [VoidLink](https://github.com/ExecFox/VoidLink) | iOS, tvOS | **Yes** | **Yes** |
| [Artemis](https://github.com/wjbeckett/artemis) | Windows, macOS, Linux, Steam Link | **Yes** | No |
| Moonlight | Windows, macOS, Linux, Android | No | No |
| Moonlight forks built on stock `moonlight-common-c` | any | No | No |

**VoidLink** carries text and images over the private control packet `0x5508`. Lumax advertises
the capability in `x-ss-general.featureFlags` and lets the client decide, so there is no
host-side gate. Do not test it against the client's own `x-ml-general.featureFlags`: that is a
different bit space, where `0x04` means DualSense haptics rather than clipboard text, and it
carries no clipboard bit at all.

**Artemis** takes text over HTTP instead, using the Apollo endpoints Lumax serves on nvhttp:

| Endpoint | Effect |
|---|---|
| `GET /actions/clipboard?type=text` | Returns the host clipboard as plain text. |
| `POST /actions/clipboard?type=text` | Replaces the host clipboard with the request body. |

Both answer `400` for any `type` other than `text`, and `403` unless that client certificate
owns a running session, because Artemis only syncs while streaming. Artemis pushes the client
clipboard whenever it changes and pulls the host clipboard when its window loses focus or from
its quick menu, so the download is not continuous. It carries text only; images still need
VoidLink.

The stock Moonlight clients read the clipboard only for local `Ctrl`+`V` key injection, so they
pair and stream normally and never exchange clipboard content. Pasting there returns whatever was
already on that side, which reads as "it copies something old".

When clipboard sync looks broken, check `~/.config/lumax/lumax.log` for `Clipboard sync` lines
before suspecting the host: the reason is always recorded there. See
[docs/troubleshooting.md](docs/troubleshooting.md) for the readings.

## 🖥️ Requirements

- **macOS 15.0 or newer.** That is the deployment target the build declares. The bundled
  third-party libraries can raise the real floor: a DMG built on a newer macOS carries that
  machine's dependencies, so build in CI or on the oldest system you intend to support.
  [CMakeLists.txt](CMakeLists.txt) explains where that boundary comes from.
- **Apple Silicon or Intel.** HDR capture dynamic range needs Apple Silicon and macOS 15 or newer.
- **A Moonlight client** on the device you want to play from. [VoidLink](https://github.com/ExecFox/VoidLink) is the one Lumax is measured against; see the client section above.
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

Signing needs the login keychain, so the script signs one throwaway file before it builds and stops
when that fails. The session name is not the test: a background session signed and notarised a full
image once the keychain was unlocked, and an earlier locked keychain made `codesign` return
`errSecInternalComponent` for every file while packaging died on a dylib only after the build had
succeeded. Reading the keychain does not detect this, because a locked keychain still answers read
requests — only using the private key fails. To check the pipeline without signing, add `--unsigned`,
which is allowed from any session and still lays out the DMG window.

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
| [docs/usb-stream-tunnel.md](docs/usb-stream-tunnel.md) | Streaming to a client connected over USB: the tunnel, the services it exposes, and the direct video channel. |
| [docs/voidlink_alignment.md](docs/voidlink_alignment.md) | How far the macOS host is aligned with VoidLink: what landed, what is left, and the evidence behind each claim. |
| [docs/api.md](docs/api.md) | The REST API upstream exposes. |

Some documents inherited from upstream still describe Linux, Windows or FreeBSD builds; those have
not been adapted to this fork yet.

## 🙏 Attribution

Lumax is a fork of [Sunshine](https://github.com/LizardByte/Sunshine), copyright the Sunshine
contributors and LizardByte, licensed **GPL-3.0-only**. The upstream license text is kept in
[LICENSE](LICENSE) and the third-party notices in [NOTICE](NOTICE).

Lumax itself grew out of Lumen, also a fork of Sunshine, and the features carried over from it are
listed above. This fork modifies Sunshine for macOS: the Linux and Windows backends are removed, the
macOS capture and encode path is rewritten around VideoToolbox and ScreenCaptureKit, and HDR,
virtual display, native HID gamepad, clipboard and smooth scrolling support are added. Those changes
are recorded commit by commit in the history, and the macOS specific measurements and decisions are
documented under `docs/`.

## ❓ Support

Open an [issue](https://github.com/saxlamen/Lumax/issues) with the log from
`~/.config/lumax/lumax.log` and what you expected to happen.