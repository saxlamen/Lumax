# Getting Started

Lumax is a macOS only fork of [Sunshine](https://github.com/LizardByte/Sunshine). The recommended way
to run it is the [binary](#binaries) from the [latest release][latest-release].

## Binaries

Binaries of Lumax are created for each release, for Apple Silicon and for Intel. They can be found
in the [latest release][latest-release].

## Install

### macOS

> [!IMPORTANT]
> Virtual gamepads require the separately installed, licensed
> [Virtual HID Broker](https://github.com/LizardByte/libvirtualhid/releases/latest).
> When it is used, Lumax requires libvirtualhid version `2026.914.1218.10` or newer.

To use gamepads, download the macOS universal libvirtualhid DMG from the link above. Open it and run
**Install libvirtualhid.command** to install Virtual HID Broker. In **System Settings > Privacy & Security >
Device Control and Data Access**, add `/Applications/VirtualHIDBroker.app` and enable it. Restart the broker if
you changed this permission with `sudo launchctl kickstart -k system/dev.lizardbyte.app.libvirtualhid`.
Activate the machine license in Lumax’s
**Troubleshooting > Virtual HID Broker License** section. In **Configuration > Input**, turn on **Enable Gamepad Input**
and choose the emulated gamepad. The Gamepad Backend setting can be set to **None** to disable gamepads without affecting
keyboard or mouse input. Lumax’s menu bar **Virtual HID Broker** submenu shows the license status and links
for license management and downloads. Lumax’s DMG does not contain the broker. Keyboard and mouse input use the
standard macOS synthetic-input permission path.

#### DMG

Prebuilt DMG packages require macOS 15.0 (Sequoia) or newer.

##### Install

1. Download the image for your architecture:

   | Architecture          | Package                                                                                       |
   |-----------------------|-----------------------------------------------------------------------------------------------|
   | arm64 (Apple Silicon) | [Lumax-macOS-arm64.dmg](https://github.com/saxlamen/Lumax/releases/latest/download/Lumax-macOS-arm64.dmg)   |
   | x86_64 (Intel)        | [Lumax-macOS-x86_64.dmg](https://github.com/saxlamen/Lumax/releases/latest/download/Lumax-macOS-x86_64.dmg) |

2. Open the downloaded `.dmg` file.
3. Run `Install Lumax.app`, or drag `Lumax.app` into the `Applications` folder. The application is also sitting in the
   image under a hidden `.Lumax` folder next to the installer, for anyone who would rather not run the installer.
4. Eject the disk image.

A build that was not signed with a Developer ID identity and notarised is held by Gatekeeper on first launch: right
click the app, choose **Open**, and confirm.

##### Uninstall
1. Quit Lumax if it is running.
2. Open `Finder`, navigate to `Applications`, and drag `Lumax.app` to the Trash.

## Initial Setup
After installation, some initial setup is required.

### macOS
On first launch, Lumax requests Screen Recording and keyboard and mouse control when those features are enabled.
It also requests Microphone access if you configured a custom **Audio Sink**, and optional Notifications access when
the system tray is enabled. Open **Troubleshooting > Permissions** in the Web UI to review these permissions or
open their System Settings pages. Lumax restarts once after missing required permissions are granted, including
when a permission was removed and later restored.
If macOS offers **Quit & Reopen** after you allow Screen Recording, choose it so the running process receives the new
access. Lumax exits its tray and server threads before macOS reopens it.

On macOS 15 and newer, macOS requests Local Network access when Lumax advertises itself with Bonjour. System Audio
Recording access is requested once at startup with a brief audio tap, when the first stream captures audio if startup
access was unavailable, or when you use its Web UI button. The button also opens Screen & System Audio Recording
settings. macOS does not offer Lumax a passive status check for Local Network
or System Audio Recording, so the Web UI identifies them as permissions handled when used. The Local Network button
opens **Privacy & Security**; choose **Local Network** there to manage app access.
Lumax uses libvirtualhid to send keyboard and mouse events through CoreGraphics. Virtual gamepads use the separately
installed Virtual HID Broker described in the macOS gamepad setup above. Lumax shows the broker's availability and
license under **Troubleshooting > Virtual Input**.
If a macOS privacy switch is enabled but Lumax still reports access denied, remove that Lumax entry and add the
installed app again. Development builds should use a consistent Apple-issued signing identity so macOS can recognize
the app across updates.

Lumax supports native system audio capture on macOS 14.0 (Sonoma) and newer via Apple’s Audio Tap API.
To use it, simply leave the **Audio Sink** setting blank.

If you prefer to manage your own loopback device, you can still use
[Soundflower](https://github.com/mattingalls/Soundflower) or
[BlackHole](https://github.com/ExistentialAudio/BlackHole)
and enter its device name in the [audio_sink](configuration.md#audio_sink) field.

> [!NOTE]
> Command Keys are not forwarded by Moonlight. Right Option-Key is mapped to CMD-Key.

> [!NOTE]
> Lumax presents a native macOS HID gamepad, with keyboard and mouse injection as a fallback. The richer
> virtual gamepad types need the licensed Virtual HID Broker described under [Install](#install).

## Usage

### Basic usage
Lumax runs from the menu bar. Launch `Lumax` from Applications, or from a shell with:

```bash
open -a Lumax
```

> [!NOTE]
> Running more than one instance is not advised.

### Specify config file
The configuration file lives at `~/.config/lumax/lumax.conf`. Specifying one is optional: the
file is created on first run if it is not there, and the default location is used otherwise.

### Configuration

Lumax is configured via the web ui, which is available on [https://localhost:47990](https://localhost:47990)
by default. You may replace *localhost* with your internal ip address.

> [!NOTE]
> Ignore any warning given by your browser about "insecure website". This is due to the SSL certificate
> being self-signed.

> [!CAUTION]
> If running for the first time, make sure to note the username and password that you created.

1. Change the web-ui to your desired theme, using the dropdown menu in the navbar.
   ![Theme Selection](images/split-themes.png)
2. Add games and applications.
   ![Applications](images/applications.png)
3. Adjust any configuration settings as needed. You can search for options in the search bar.
   ![Configuration](images/configuration-search.png)
4. Find Moonlight clients and other tools for Lumax in the `Featured Apps` tab.
   ![Featured Apps](images/featured-apps.png)
5. In Moonlight, you may need to add the PC manually.
6. When Moonlight displays a PIN, sign in to the web UI and open **PIN**.
   - Select the pending request that matches your device and its address.
   - Enter the four-digit PIN and a name for the device, then select **Send**.
   - Wait for Moonlight to confirm pairing, then select an application.

   The PIN page requests a CSRF token when you approve or cancel a pairing.
   If Sunshine cannot confirm the request, check Moonlight before trying again.
   If you use a reverse proxy, make sure it forwards both `GET /api/csrf-token` and
   the `X-CSRF-Token` header under the configured web UI base path.

7. If you run into issues, logs are available in the `Troubleshooting` tab.
   You can navigate through each warning/error message for clues to the issue.

   ![Logs](images/troubleshooting-logs.png)

### Arguments
The binary inside the app bundle answers `--` prefixed commands: `help`, `version`, `creds` and
`permissions`. `permissions` opens the pane for whichever macOS permission is still missing.

> [!NOTE]
> Running the binary from a shell performs first-launch setup before it dispatches the command, which can
> open a permission pane or register the login item. Launching from Applications does the same, once.

### Shortcuts
All shortcuts start with `Ctrl+Alt+Shift`, just like Moonlight.

* `Ctrl+Alt+Shift+N`: Hide/Unhide the cursor (This may be useful for Remote Desktop Mode for Moonlight)
* `Ctrl+Alt+Shift+F1/F12`: Switch to different monitor for Streaming

### Application List
* Applications should be configured via the web UI
* A basic understanding of working directories and commands is required
* You can use Environment variables in place of values
* `$(HOME)` will be replaced by the value of `$HOME`
* `$$` will be replaced by `$`, e.g. `$$(HOME)` will be become `$(HOME)`
* `env` - Adds or overwrites Environment variables for the commands/applications run by Lumax.
  This can only be changed by modifying the `apps.json` file directly.

### Considerations
* When an application is started, if there is an application already running, it will be terminated.
* If any of the prep-commands fail, starting the application is aborted.
* When the application has been shutdown, the stream shuts down as well.

  * For example, if you attempt to run `steam` as a `cmd` instead of `detached` the stream will immediately fail.
    This is due to the method in which the steam process is executed. Other applications may behave similarly.
  * This does not apply to `detached` applications.

* The "Desktop" app works the same as any other application except it has no commands. It does not start an application,
  instead it simply starts a stream. If you removed it and would like to get it back, just add a new application with
  the name "Desktop" and "desktop.png" as the image path.
* If inputs (mouse, keyboard, gamepads...) aren't working after connecting, check the permission state under
  **Troubleshooting > Permissions**. A permission that is switched on but still reported as denied usually means
  the entry in System Settings belongs to a different build of the app; remove it and add the installed one.


### HDR Support
Lumax captures HDR through ScreenCaptureKit and synthesises HDR10 mastering metadata for it. The measurements
behind the thresholds, the tunables and the known limitations are in [docs/macos_hdr.md](macos_hdr.md).

* General HDR support information and requirements:

  * HDR must be activated in the host OS, which may require an HDR-capable display or EDID emulator dongle
    connected to your host PC.
  * You must also enable the HDR option in your Moonlight client settings, otherwise the stream will be SDR
    (and probably overexposed if your host is HDR).
  * A good HDR experience relies on proper HDR display calibration both in the OS and in game. HDR calibration can
    differ significantly between client and host displays.
  * You may also need to tune the brightness slider or HDR calibration options in game to the different HDR brightness
    capabilities of your client's display.
  * Some GPUs video encoders can produce lower image quality or encoding performance when streaming in HDR compared
    to SDR.

On macOS the host display must be set to HDR in **System Settings > Displays**, and the client must have HDR
enabled, or the stream stays SDR and will look overexposed against an HDR host.

[latest-release]: https://github.com/saxlamen/Lumax/releases/latest
