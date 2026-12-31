# macOS release and verification tools

These scripts are the part of the work that is easy to lose: they are how a build gets
checked before it is handed to anyone, and how a fix that was verified once stays verified.
They drive the real user interface - menus, System Settings, Apple events - so they measure
what a user would experience instead of what the code looks like.

Two of them (`verify-release.sh`, `verify-installed.sh`) are read-only. The three that click
on things need to run in your GUI login session: a background or ssh session has no window
server, and clicks there fail in ways that look like the app being broken.

| Script | What it answers |
| --- | --- |
| `verify-release.sh` | "Is this DMG safe to ship?" Signature, notarization, staple, hardened runtime, entitlements, Finder layout, and the presence of each macOS fix in the shipped binary. |
| `verify-installed.sh` | "Is what is in `/Applications` the artifact I built?" Compares its CDHash against the one inside the DMG, then reports version, permissions, ports, menu bar item and any startup errors. |
| `restore-release.sh` | "Put the real build back." After testing a development build in `/Applications`, copies the notarized one back from the DMG, proves its CDHash matches, and staples the ticket onto the installed copy so it verifies without a network. |
| `quit-reopen-test.sh` | "Does the app obey the quit request macOS sends before relaunching it?" Sends the same Apple event the "Quit & Reopen" button sends, and reports whether the process actually exits. |
| `tray-autostart-test.sh` | "Does the start-at-login switch move both the menu label and the real login item?" Clicks it twice and checks the system's login items in between. Leaves a development build installed - run `restore-release.sh` afterwards. |
| `toggle-accessibility.applescript` | Flips the Accessibility switch for Lumax in System Settings and prints the dialog the system shows, for walking the permission flow without hands. |

## Release checklist

1. Build and notarize: `tools/macos-dmg/lumax-dmg.command` (double-clicked, so it runs in the GUI
   session - the packaging step drives Finder through AppleScript and hangs in a background
   session).
2. `./verify-release.sh` - everything in its list should be `1` or a pass.
3. Install it, then `./verify-installed.sh` - the CDHash must match the DMG, otherwise what is
   installed is not what was notarized.
4. `sudo /System/Library/CoreServices/loginwindow.app/Contents/MacOS/loginwindow console` or a
   reboot only when changing startup behaviour; otherwise check login items:

       osascript -e 'tell application "System Events" to get the name of every login item'

## Things these scripts exist because of

- A permission nobody asks for is not a switch that is off; it is an empty System Settings
  list, because macOS only lists applications that have asked.
- `codesign` prints nothing on success, and `cp -R src dst` copies `src` *into* `dst` when
  `dst` already exists - which produces a bundle with unsealed contents in its root. Both
  mistakes look like a broken build; `restore-release.sh` removes the destination first for
  that reason.
- Reinstalling the app does not reset permissions while the signing identity stays the same,
  but re-signing with a different identity does.
- `stapler validate` on the app inside a mounted DMG always reports no ticket: the ticket is
  stapled to the DMG, and the mount is read-only. The installed copy can be stapled afterwards -
  the ticket is looked up by CDHash, so nothing has to be resubmitted - and `restore-release.sh`
  now does that. Stapling during packaging instead is not a one-line change: CPack signs the app
  inside its own install step, and a staple has to be the last operation on the bundle or it
  invalidates the seal, so the image would have to be unpacked, the app stapled, and the image
  rebuilt with `src_assets/macos/build/dmg-finder-layout.applescript`, which this repository
  already carries.

## Where things live

Recordings and scratch output go to `var/scroll-data` in this repository, which is ignored by
git. The desktop holds nothing but launchers: `~/Desktop/Lumax/*.command` are small scripts that
exec the versioned copies in this repository, so there is one copy of each tool and no symlinks
to break when the tree moves.

See [Native mouse probe](../../docs/building.md#native-mouse-probe) for the
standalone HID descriptor and foreground pointer capture checks.

## Browser pointer lock test

Open [pointer-test.html](pointer-test.html) locally in Chrome on the Mac host.
Connect with a streaming client in relative mouse mode and click **開始鎖定**
through the stream. Move right for two turns, then move up and down. Check
that motion continues at the edges and the menu bar and Dock stay hidden.
Press Esc to release the pointer and retain the result.

The page counts 1,440 horizontal movement units as one turn. Use the result
to check for stalled motion. It does not measure in-game sensitivity.

## Nine-point touch test

Open [touch-test.html](touch-test.html) in Chrome on the streamed Mac display.
Use full screen and record the active display pixel dimensions, stream dimensions
and `mac_native_touch` setting in the optional field. Tap the highlighted center
once per target through the client. The host keyboard supports S to skip a
missing contact, U to undo and R to restart. The page keeps the last completed result locally when browser storage is available.
Use 查看上次結果 on the start screen to reopen it. Download JSON to keep multiple runs.

Compare matching pixel dimensions with a scaled mode using the same client.
The page estimates each axis as measured = scale × target + offset in CSS pixels.
Missing sides suppress that axis estimate. Edge clipping can bias a fit.
Browser pointer types alone cannot establish which host input backend was used.
