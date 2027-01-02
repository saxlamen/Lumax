# Changelog

All notable changes to this project are documented in this file.

The format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/) and the project aims to
adhere to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

Lumax 1.0.0 is the first published release, so the categories below describe this fork rather than
a long release timeline.

## [1.0.15] - 2027-01-02

### Added

- Optional Clipboard Diagnostics and Touch Diagnostics in Input settings.
  Both default to off. Clipboard diagnostics report per-session fingerprints
  without logging contents. Touch diagnostics cover the first 16 touch starts
  and 16 left clicks per session.
- Offline nine-point touch test for measuring scaling, offset and edge clipping
  through a streaming client.

### Fixed

- Skip repeated text and image writes while the Mac clipboard still holds the
  last item received from the same session, including copies without a token.
- Recover delayed first frames in standard x86_64 HEVC sessions by draining VideoToolbox after 500 ms. Sessions that respond promptly keep their normal encoding throughput.

## [1.0.14] - 2026-12-30

### Added

- Native Relative Mouse is enabled by default (#10). Relative clients
  use HID motion and five buttons. Set `mac_native_mouse = disabled` and reconnect
  to opt out. Absolute positioning and unrecoverable HID errors use CoreGraphics.
  Startup retries transient errors and input refresh releases held HID buttons.
  Includes a standalone foreground pointer capture probe.

### Fixed

- Corrected native touch coordinates when the active display mode and the
  streamed video use different pixel dimensions.

## [1.0.13] - 2026-12-25

### Added

- **Virtual display HiDPI 2x scaling (`virtual_display_hidpi`), enabled by default for high-resolution streams (#9 by @wayne0926).**
  Streams at or above 2048 px wide or 1440 px tall (with even dimensions) run at 2x scale automatically while keeping
  1080p streams at 1x. Scale preference is synchronized across startup, persistent enable, and reused virtual
  displays. Also adds intermediate HiDPI scaling modes for 16:9 and 16:10 displays alongside existing 4:3 modes.
- **Detected device menus for Display Id and Audio Sink** in the Web UI, backed by `/api/displays` and
  `/api/audio-sinks` with manual entry preserved (ported from Sunshine #6294, #6291).

### Changed

- **Improved VideoToolbox throughput** by porting Sunshine's VideoToolbox encoding throughput change (#8 by @wayne0926).

### Fixed

- **Side mouse buttons 4 and 5 (back / forward) now work on macOS.** `libvirtualhid`'s CoreGraphics backend
  dropped `BUTTON_X1` and `BUTTON_X2`; Lumax now posts `kCGEventOtherMouseDown`/`kCGEventOtherMouseUp` events
  directly with button numbers 3 and 4 (#6).
- **Graceful quit waits for active streaming sessions to finish** before replying to `applicationShouldTerminate:`,
  allowing termination notifications to flush cleanly during Sparkle updates.
- **Stop prompting to reinstall the virtual microphone driver on every update** by comparing only `CFBundleVersion`
  instead of binary file size.
- **Use logical display width instead of physical pixel width** when positioning the virtual display and adjacent
  monitors on macOS.
- **Port upstream Sunshine fixes:** name the current app in tray stream notifications (#6253), send CSRF tokens when
  pairing devices and redact them in debug logs (#6328), fetch cover search data from `app.lizardbyte.dev/GameDB`
  (#6383), and suppress Virtual HID notices when gamepad input is disabled (#6283).

## [1.0.12] - 2026-12-24

### Added

- **Bidirectional file transfer with VoidLink over clipboard kinds 4 and 5.** Copying a file on macOS
  offers it to the client over `/api/v1/file-transfer/<id>`, and sending files or nested folders from
  VoidLink pulls them in 4 MiB chunks into `~/Downloads/Lumax/` without overwriting existing items
  (`name (2).ext`). Received items are written to the macOS clipboard as file URLs, and clicking the
  completion notification reveals them in Finder using native `NSWorkspace` APIs.
- **Serve `/api/v1/clipboard/blob` aliases** alongside `/clipboard/blob` for large clipboard payloads.

### Fixed

- **Capture full color range when the client requests it** in VideoToolbox streams (#7 by @wayne0926).
- **Clean up incomplete file-transfer staging directories** when a transfer is rejected, superseded by a
  newer offer, or ends on session disconnect.
- **Set the `UNUserNotificationCenter` delegate during tray initialization** so clicking notifications
  reliably dispatches callbacks.

## [1.0.11] - 2026-12-17

### Fixed

- **The installer no longer aborts before it copies anything.** `Install Lumax.app` carried the absolute
  path of the Homebrew keg its build machine happened to hold, so a machine without that exact keg stopped
  at launch with a missing-library error and never reached the copy. The packaging pass now bundles the
  library the installer needs and signs it before sealing the installer, the way it already does for
  `Lumax.app`.

## [1.0.10] - 2026-12-17

### Fixed

- **The virtual microphone went silent after restarting Lumax (#4 by @Wuuuuulin).** The host and the CoreAudio plug-in share
  one ring in POSIX shared memory. macOS rounds that object up to a page multiple, so on Apple silicon a
  16,640-byte layout reports 32,768 bytes, and the host read the larger size as a stale object: it
  unlinked it and created a new one while the plug-in kept reading the object it had already mapped, so a
  restarted host decoded client audio that no application could hear. The host now keeps any object at
  least as large as the layout, which is the check the plug-in already makes, and logs the size it
  rejected whenever it does replace one. Unread samples left by a finished session are discarded too, so
  reconnecting no longer replays the tail of the previous one.
- **An install that already kept a mapping of a replaced object stays broken across an update.** The
  shared-memory generation moved from 1 to 2, and the plug-in replaces a mapping carrying an older
  generation at its next start of input rather than reading silence from it. The bundled plug-in's version
  moved with it, so Lumax offers to install the updated driver the next time it starts.

> **Upgrading:** Install the updated driver when Lumax offers it, or run "Uninstall Virtual Microphone..."
> and then "Install Virtual Microphone..." from the tray menu. An application that already holds the
> microphone open keeps silence until it opens the microphone again.

## [1.0.9] - 2026-12-16

> **Upgrading from 1.0.8:** If the in-app Sparkle updater stalls or exits unexpectedly while upgrading
> from `1.0.8`, quit any lingering `Autoupdate` / `Updater` processes (or reboot) and install `1.0.9`
> manually from the `.dmg` (`Install Lumax.app`). Future updates from `1.0.9` onward include the fix
> below.

### Added

- **A native stylus backend with barrel roll.** Pens are delivered through a native Quartz tablet instead of the libvirtualhid pen device, and the 40-byte extended pen packet carries barrel rotation beside the tip azimuth. The host keeps reporting the tip azimuth until hardware roll is observed to vary, so a pen without a roll sensor keeps working. Apple Pencil side buttons arrive as their own packet, and a pen injection mode can be changed for the next stroke without a restart.
- **Touchscreen motion classification.** A per-session classifier decides whether contacts are a tap, a drag, a two-finger scroll or a pinch, and posts the corresponding Quartz events, so a client that sends raw contacts produces the gestures macOS expects.
- **A native virtual touchscreen.** With `mac_native_touch`, on by default, the host creates a virtual touchscreen on the capture display so macOS receives real multi-touch contacts. Turning the option off restores the classifier.
- **Trackpad magnify and rotate gestures.** The client's Quartz magnification and rotation are delivered as native events through one shared gesture phase enumeration, so cancellation behaves the same for both.
- **Physical trackpad gestures.** A client with a Magic Keyboard or Magic Trackpad could only send a mouse and a scroll wheel, so the host could not tell a trackpad from a mouse. The touchpad contact and hardware frame packets now reach a libvirtualhid trackpad device, and a contact the next frame stopped carrying is lifted. The two capability bits are advertised behind the native-input switch.
- **Video streaming to a client connected over USB.** A client reached over USB has no usable UDP path for video, so the video stream rides the same connection: the host claims a video channel from the tunnel, prefixes every datagram, and answers the RTSP request with the transport version so the client does not reject the session. The session waits for the reader before capturing and closes the channel when it stops.

### Fixed

- A running session was never told the bitrate the host applied. `send_bitrate_callback()` tested
  the host's own `bitrate_callback` bit against the client's Moonlight feature field, which carries
  FEC status, the session identifier and DualSense haptics and no bitrate bit, so the comparison was
  always false. The confirmation now depends only on the session holding a control peer, which is the
  reasoning already recorded for clipboard sync: a client that understands the packet answers it and
  one that does not drops it.
- Removing the unused `controller_model` capability bit, which repeated `clipboard_text` at 0x04 and
  contradicted the comment reserving that bit for clipboard sync.
- Disabling the native input switches no longer drops touch contacts. The macOS branch returned
  without doing anything, so the shared contact path never ran; it now falls through to it.
- macOS quit requests (`applicationShouldTerminate:`) now reply `YES` on the main queue after
  scheduling shutdown and `tray_exit()` posts its wakeup event at the head of the queue, preventing
  the three-second `SIGTRAP` force-shutdown crash that stalled Sparkle in-app updates.

## [1.0.8] - 2026-12-14

### Added

- **Client microphone streaming & `LumaxMic` virtual microphone driver.** Receives Opus client microphone audio over UDP (`MIC_STREAM_PORT`), decodes to mono 48 kHz with jitter concealment, and feeds a native CoreAudio HAL virtual microphone plug-in (`LumaxMic.driver`) manageable from the menu bar, Web UI, and an automatic update prompt on startup when an installed driver is outdated.
- **Persistent virtual display management.** Added `Keep Always On` (`LaunchAgent` IPC with automatic state restoration across restarts, updates, and reboots) and `Keep as Main Display` options, two-stage bundle watching with `launchctl bootout` self-cleanup on uninstall, and Sparkle update handoff.
- **Web UI virtual device controls & session diagnostics.** Added `GET /api/macos/virtual-devices`, `POST /api/macos/virtual-display`, and `POST /api/macos/virtual-mic` endpoints with a new `macOS Virtual Devices` card on the Troubleshooting page, plus `GET /api/sessions` with per-stage pipeline timings.

### Changed

- **Native-first slimming.** Dropped unused `Boost::locale` and `icu4c` linkage, replaced `Qt6::Gui` in macOS tray screenshot tests with CoreGraphics/ImageIO, and marked `LizardByte/tray` `DOWNLOAD_ONLY YES` on macOS so builds carry no Qt or ICU runtimes.
- **Menu bar, Web UI, and DMG updater polish.** Reordered the macOS menu bar items by frequency with group separators, prioritized `Audio/Video` and macOS display toggles in Web UI settings, cleared active search filters on manual tab switches, and replaced the three mandatory upgrade checkboxes in `Install Lumax.app` with an informative summary.

### Fixed

- Ported 10 upstream Sunshine stability fixes across RTSP, pairing, encoder/audio cleanup, and macOS capture mode change detection (`display_mode_matches()`).

## [1.0.7] - 2026-12-12

### Fixed

- **The virtual gamepad path stopped working after an update.** The Developer ID provisioning
  profile was gitignored, so the path CI passed to the packaging step pointed at a file that did
  not exist. The block that embeds the profile and the virtual HID entitlements skips silently when
  either is absent, so the release bundle carried no `com.apple.developer.hid.virtual.device` while
  a locally built app did. The profile is now committed, and the packaging step fails when signing
  is requested and it is missing, because the previous failure mode was silent.

## [1.0.6] - 2026-12-11

### Added

- Keep the Mac awake while Lumax runs. A host that sleeps mid-session cannot be reached at all, so the new `prevent_sleep` option, on by default, holds a `PreventUserIdleSystemSleep` assertion for the whole run rather than only during a session; a sleep asked for from the menu bar still happens. The menu bar gains a `Prevent Sleep` toggle that flips the setting, applies or releases the assertion immediately, and writes the choice to the configuration file so it survives a restart.

### Changed

- Name the macOS permissions the same way everywhere. The checklist that decides which permissions Lumax requires is now the one list the startup guide, the tray menu and the Web UI status list all read, and it uses the identifiers the Web UI already reports: `screen_recording` and `input` replace `screen_capture` and `accessibility` in the `--permissions` report. Accessibility is reported as required whenever the checklist requires it, rather than only when the configuration enables the keyboard or the mouse.

### Security

- Keep the log and the credentials file to their owner. Both landed group and other readable under the default umask, and the log carries command lines, request paths and headers, client names and addresses, while the credentials file holds the salt next to the hash it protects, so any local account could work offline against a single round of SHA-256.
- Refuse an oversized clipboard blob before buffering it. The handler read the whole body and only then compared it against the store's limit, so a peer could make the server hold more than one blob's worth before being told no.
- Write a cover image with a count that survives a large body. Casting the decoded length to `int` turned any body above 2 GiB into a negative count.

### Removed

- Remove the NVENC encoder tree, which this fork cannot reach. It has no Windows build target, so the path was unreachable rather than merely unused, and one of its files compiled to an empty translation unit on macOS.
- Drop the CMake branches that name files this fork does not carry, along with the NVENC implementation's object libraries.

## [1.0.5] - 2026-12-11

### Added

- Update the application in place through Sparkle. The bundle carries the feed URL and the EdDSA public key, the updater checks that feed on a schedule, verifies the signature of every download, replaces the installed bundle, and relaunches. The private half of the signing key lives outside the repository, so publishing a build does not by itself allow anyone to sign an update that the installed application will accept.
- Offer "Check for Updates" in the menu bar and name the running version in the menu bar tooltip. An update can arrive on a schedule the user did not choose, and neither the menu nor the tooltip said whether a newer build existed or which build was installed.

### Changed

- Bound a shutdown that never completes at three seconds rather than ten. A quit requested through macOS leaves the main thread inside AppKit's nested event loop, so the shutdown that was meant to finish there never does and the force-shutdown timer is what ends the process. Ten seconds made every such quit feel like a hang.

### Fixed

- Destroy the virtual display from the signal handlers instead of relying only on the deinit guard. Every exit path named above ends the process without unwinding, so the guard that destroys the display never runs and the helper process outlives the application it was started for.
- Copy the Sparkle framework with `ditto` rather than `cmake -E copy_directory`. The latter dereferences the framework's symlinks and writes out each target as a directory, which triples the framework's size and leaves a bundle that no longer matches what was signed.

## [1.0.4] - 2026-12-10

### Added

- Serve `GET /actions/clipboard?type=text` and `POST /actions/clipboard?type=text` on the nvhttp server so Artemis and other Apollo-protocol clients can exchange clipboard text with the host. Both answer `400` for any other type and `403` unless that client certificate owns a running session, because those clients sync only while streaming.
- Count clipboard exchanges carried over HTTP in the summary a session writes. The HTTP endpoints hold a client certificate rather than a session, so their items went uncounted and the summary read `0 received` after an item had arrived.
- Name the client when a streaming session starts and again beside the clipboard offer decision. Which client connected decides whether clipboard sync can work at all, and neither line said which one it was.

### Fixed

- Treat a zero clipboard token as no token rather than as a token worth remembering. A client that supplies none sends zero for every item, and remembering it classified every later item as an echo of the first, so only the first clipboard item was ever accepted. Issued tokens now start above zero so the two cases stay distinct.
- Stop counting an echo as a dropped item. Handing back something the host had just sent is working as intended, and counting it made the summary report failures that were not there.
- Skip a mounted volume that cannot be read when the installer looks for its payload. A volume left mounted after its backing image was replaced still lists its files and still answers a bundle-identifier lookup, so the installer could choose it and then report `Input/output error` for every file; a volume whose backing image is gone is now passed over in favour of one that is readable.

## [1.0.3] - 2026-12-10

### Added

- Sync clipboard PNG images alongside text, and advertise the image capability bit so a capable client can carry images in both directions.
- Resolve clipboard reference frames: a client uploads an item too large for one control-stream frame over `POST /clipboard/blob`, names the returned id in a reference frame, and the host reads it back from an in-memory store capped at 200 MiB with a 60 second per-item lifetime.
- Notify through the menu bar when a clipboard item is too large to sync, instead of leaving the copy silently undone in the log alone.
- Record the clipboard offer decision once per session with a fixed reason word, so a report that clipboard sync does not work is answered from the log without waiting for a copy, and summarise what a session moved when it ends.
- State plainly in the README, the configuration reference, the troubleshooting guide and the web UI that clipboard sync works with VoidLink only, and add a troubleshooting entry that maps every `Clipboard sync` log line to its cause.

### Fixed

- Frame clipboard packets with the version 1 header clients validate instead of sending bare UTF-8, which previously made every host-to-client copy fail validation and be dropped. Inbound frames are now parsed, so a client no longer writes its ten header bytes into the macOS clipboard ahead of the payload.
- Suppress clipboard echoes with a token history instead of a single change counter, so a client that hands back an item Lumax just sent it no longer starts another round.
- Move the player indicator LEDs feedback packet off `0x5504`, the slot the shared client protocol reserves for microphone data, to `0x550F` so clients stop decoding it as audio.
- Read clipboard images from TIFF as well as PNG. macOS and most applications store a copied picture as TIFF and rarely declare PNG, so asking for PNG alone reported no picture and the image never synced; the bytes are now re-encoded to PNG, which the wire format carries. The picture is also decided before text, so a clipboard holding both is no longer reduced to the text an application added as a fallback.
- Stop gating clipboard sends on the client's feature flags. They arrive in `x-ml-general`, a different bit space where `0x04` means DualSense haptics PCM rather than clipboard text, and no client advertises clipboard there at all, so the check rejected every capable client. The host advertises in `x-ss-general` and a client filters on its own.
- Stop the DMG layout script from hanging when no Finder can be started, by probing for a reachable Finder and falling back to CPack's default layout. This protects callers that reach cpack another way, such as driving `scripts/macos_build.sh` directly or through CI.
- Gate `lumax-dmg.command` on the login keychain instead of the session name. It now signs one throwaway file before building and stops when that fails, naming the session only as context. Measured: a locked keychain made `codesign` return `errSecInternalComponent` on every file and packaging died on a dylib after the build had succeeded, while an unlocked keychain let the same background session sign, notarise and staple a full image. Reading the keychain cannot detect a lock, so the probe has to use the private key. `--unsigned` is allowed from any session.

## [1.0.2] - 2026-12-09

### Added

- Pin **VoidLink - Extreme** at the top of Web UI Featured Apps with its App Store icon, GitHub metadata, and README screenshots.
- Expose macOS HDR10 tuning options (`hdr_min_luminance`, `hdr_max_content_light_level`, `hdr_max_frame_avg_light_level`) in the VideoToolbox settings tab, and add clipboard sync diagnostics logs.

### Fixed

- Hardware-scale VideoToolbox frames with `VTPixelTransferSession` (`kVTScalingMode_Letterbox`) when a secondary client streams at a different resolution than the active virtual display, preventing black screens.
- Protect an active virtual display from concurrent resolution switches and fire the tray notification (`notify_virtual_display_busy`) when a second client connects with a conflicting mode.
- Allow shutdown to flush client termination packets before exiting on quit requests, and escalate `Install Lumax.app` process termination to `SIGKILL` with `vd_helper` cleanup if Lumax resists `terminate`.
- Hide the inapplicable pen/touch input toggle on macOS and clarify that the gamepad emulation dropdown applies only to the optional Virtual HID Broker.
- Use `macos-15-intel` runners for the arch-independent `notarize_dmg` CI step to avoid `macos-15` arm64 queue timeouts.

## [1.0.1] - 2026-12-09

### Added

- Native HID gamepad rumble feedback (`IOHIDUserDeviceRegisterSetReportBlock` with Xbox One S Bluetooth Report ID `0x03`), including main and trigger rumble support without needing the Virtual HID Broker.
- Ko-fi support links (`https://ko-fi.com/saxcave`) in `.github/FUNDING.yml`, `package.json`, READMEs, Web UI Resources card, and the macOS tray menu.

### Fixed

- Resolved SHA-1 signing identities via `security find-identity` during macOS packaging so CI builds properly embed `Lumax-DeveloperID.provisionprofile` and the `com.apple.developer.hid.virtual.device` entitlement for native gamepads.
- Updated Web UI `ResourceCard` and Legal links to point to `saxlamen/Lumax` instead of upstream LizardByte/Sunshine pages.

## [1.0.0] - 2026-12-08

The first version of this fork. It grew out of [Lumen](https://github.com/lumaaaaaa/Lumen), an
earlier macOS focused fork of Sunshine; the two lines were reconciled by rebuilding rather than
merging, so the features listed under Added are split by where they came from. That split was read
off Lumen's tree: `vd_helper`, `virtual_display`, `hid_gamepad`, `misc`, `av_audio` and `sc_capture`
appear in both, while `smooth_scroll`, `hdr_capture` and `permissions` appear only here.

### Added

Carried over from Lumen:

- On-demand virtual displays created in a separate `vd_helper` process, so a display failure cannot
  take the host down.
- Native HID gamepad presentation with keyboard and mouse injection as a fallback. Lumax carries
  this considerably further than the version it arrived with.

Written for Lumax:

- HDR capture through ScreenCaptureKit with synthesised HDR10 mastering metadata, on by default.
  `capture_dynamic_range_macos` selects `sdr`, `hdr_local` or `hdr_canonical`, and four tunables
  override the derived peak, black, MaxCLL and MaxFALL.
- Pixel-based smooth scrolling with inertia, plus scroll diagnostics at `disabled`, `enabled` and
  `trace` verbosity.
- A first-run permission guide that opens the pane for whichever macOS permission is missing, start
  at login through `SMAppService`, and the state of every permission in the tray menu.
- System audio captured through Core Audio taps, alongside microphone capture. Lumen reached the
  same result through ScreenCaptureKit instead.
- Drop-one-oldest audio queue policy, and persistence of the cursor choice.
- A native AppKit menu bar application replacing the Qt tray, so the app carries no Qt runtime.
- A capture path rewritten around an explicit session loop (`sc_capture_loop`) with a per-session
  display name override.
- A dedicated VideoToolbox encoder module, including dynamic bitrate.
- Bidirectional clipboard sync between host and client.
- A choice of standard Xbox (Usage 0x05) or generic joystick (Usage 0x04) gamepad descriptors.
- Virtual displays reused across sessions, keeping their scaling through rebuilds via a
  deterministic serial.
- Client support for VoidLink: `GET /displays` enumerates host displays with their scale metadata,
  session launch accepts `useVdd` and `display_name`, and `change_bitrate` adjusts the bitrate
  inside a running session.
- A DMG with a checkbox installer and selectable provisioning profiles, signed and notarised when a
  Developer ID identity is configured.
- The web UI exposes the macOS options alongside the upstream ones.

### Changed

- **Breaking:** configuration moved from `~/.config/sunshine/` to `~/.config/lumax/`, and three
  files inside it were renamed: `sunshine.conf` to `lumax.conf`, `sunshine.log` to `lumax.log`, and
  `sunshine_state.json` to `lumax_state.json`. `apps.json`, `credentials`, `autostart.stamp` and
  `permission-guide.stamp` keep their names.

  An installation upgraded from an earlier Sunshine-based release migrates itself on the next
  launch: the old directory is copied across, with `lumax` substituted for a leading `sunshine` in
  each file name, and left where it was so that reverting still finds the settings it reads. The
  copy happens only when `~/.config/lumax/` does not exist yet, which is the state an upgrade is
  in, so a user who has already configured the new directory is never overwritten and a file they
  deleted on purpose is never resurrected. Remove `~/.config/sunshine/` yourself once you are
  satisfied with the result.

  The tools under `tools/` that read the log by absolute path were updated with the move.
- Renamed throughout from Lumen to Lumax: the version file, the generated version header, the
  environment variables, the Homebrew service labels and every user-facing string.
- Pinned `CMAKE_OSX_DEPLOYMENT_TARGET` to 15.0 so a local build matches what CI declares instead of
  inheriting the build machine's SDK.
- The project name, homepage and long description in `CMakeLists.txt` now describe Lumax.
- The web UI logo, favicon and menu bar icons are the Lumax artwork under Lumax names. The state
  icons were already drawn from the Lumax design and only needed renaming.
- Documentation is available in English, Traditional and Simplified Chinese.

### Fixed

- macOS privacy prompts said "Sunshine" while the bundle said "Lumax", so granting a permission
  appeared to authorize a different application. All four usage descriptions now name the product.
- The app bundle declared no minimum system version, so an older macOS reported a generic launch
  failure instead of the version requirement. `LSMinimumSystemVersion` is now set from the
  deployment target.
- `env_number` parsed HDR tunables with floating point `std::from_chars`, which is unavailable
  before macOS 26. The branch could not compile at the minimum version it declared.
- `tools/macos-verify` searched for `~/Desktop/Lumen-*.dmg` and `/Applications/Sunshine.app` while
  the packager produces `Lumax-*.dmg` with the bundle at `.Lumax/Lumax.app`, so the verify, restore
  and autostart scripts could not run against a real artifact.
- The `.gitignore` rule for `build/` matched `src_assets/macos/build/` as well, so new assets in
  the bundle source directory were silently ignored.
- `uv sync --locked` failed on every checkout because a dependency group pointed at a submodule this
  branch does not carry, which also prevented the formatting tooling from running.
- Eleven configuration options existed in code but nowhere else, so they were invisible in the web
  UI and absent from the reference.

### Removed

- The Linux and Windows platform targets and packaging. This is a macOS only fork.
- Twenty-six of the twenty-seven CI workflows, which either targeted a platform this branch does not
  build or wrapped automation belonging to another project's infrastructure.
- The Docker images, the Homebrew formula, and the Crowdin, SonarCloud and Read the Docs
  configuration that only those workflows used.

### Documentation

- `docs/macos_hdr.md`, `docs/macos_migration.md`, the latency audit and its review, and the
  measurement scripts they cite were carried over from the earlier line and are now referenced
  correctly from the source.
- `docs/configuration.md` documents every option, including the eleven that were missing.

[1.0.0]: https://github.com/saxlamen/Lumax/releases