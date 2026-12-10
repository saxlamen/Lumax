# Troubleshooting

## General

### Forgotten Credentials
If you forgot your credentials to the web UI, try this.

```bash
/Applications/Lumax.app/Contents/MacOS/Lumax --creds {new-username} {new-password}
```

> [!TIP]
> Remember to replace `{new-username}` and `{new-password}` with your new credentials.
> Do not include the curly braces.
>
> Running the binary from a shell performs first-launch setup before it dispatches the command, which can
> open a permission pane or register the login item.

### Unusual Mouse Behavior
If you experience unusual mouse behavior, try attaching a physical mouse to the Lumax host.

For absolute-positioning problems, set **Configuration > Advanced > Log Level** to **Debug** and reproduce the issue.
Lumax forwards libvirtualhid diagnostics with a `[libvirtualhid]` prefix, including the streamed display viewport and
full desktop bounds used for mouse coordinate mapping.

### Web UI Access
Can't access the web UI?

1. Check firewall rules.

### Controller works on Steam but not in games
One trick might be to change Steam settings and check or uncheck the configuration to support Xbox/PlayStation
controllers and leave only support for Generic controllers.

Also, if you have many controllers already directly connected to the host, it might help to disable them so that the
Lumax-provided controller (connected to the guest) is the "first" one.

### Network performance test

For real-time game streaming the most important characteristic of the network
path between server and client is not pure bandwidth but rather stability and
consistency (low latency with low variance, minimal or no packet loss).

The network can be tested using the multi-platform tool [iPerf3](https://iperf.fr).

On the Lumax host `iperf3` is started in server mode:

```bash
iperf3 -s
```

On the client device iperf3 is asked to perform a 60-second UDP test in a reverse
direction (from server to client) at a given bitrate (e.g. 50 Mbps):

```bash
iperf3 -c {HostIpAddress} -t 60 -u -R -b 50M
```

Watch the output on the client for packet loss and jitter values. Both should be
(very) low. Ideally, packet loss remains less than 5% and jitter below 1 ms.

For Android clients use
[PingMaster](https://play.google.com/store/apps/details?id=com.appplanex.pingmasternetworktools).

For iOS clients use [HE.NET Network Tools](https://apps.apple.com/us/app/he-net-network-tools/id858241710).

If you are testing a remote connection (over the internet), you will need to
forward the port 5201 (TCP and UDP) from your host.

### Packet loss (Buffer overrun)
If the host PC (running Lumax) has a much faster connection to the network
than the slowest segment of the network path to the client device (running
Moonlight), massive packet loss can occur: Lumax emits its stream in bursts
every 16 ms (for 60 fps), but those bursts can't be passed on fast enough to the
client and must be buffered by one of the network devices inbetween. If the
bitrate is high enough, these buffers will overflow and data will be discarded.

This can easily happen if e.g., the host has a 2.5 Gbit/s connection and the
client only 1 Gbit/s or Wi-Fi. Similarly, a 1 Gbps host may be too fast for a
client having only a 100 Mbps interface.

As a workaround the transmission speed of the host NIC can be reduced: 1 Gbps
instead of 2.5 or 100 Mbps instead of 1 Gbps.

### Packet loss (MTU)
Although unlikely, some guests might work better with a lower
[MTU](https://en.wikipedia.org/wiki/Maximum_transmission_unit) from the host.
For example, an LG TV was found to have 30–60% packet loss when the host had MTU
set to 1500 and 1472, but 0% packet loss with a MTU of 1428 set in the network card
serving the stream. It's unclear how that helped precisely, so it's a last resort suggestion.

## macOS

### No gamepad detected
Confirm **Enable Gamepad Input** is on under **Configuration > Input**. Install
[Virtual HID Broker](https://github.com/LizardByte/libvirtualhid/releases/latest) separately from Lumax,
using the macOS installer in its universal DMG. Lumax requires libvirtualhid
version `2026.914.1218.10` or newer when the broker is in use. Confirm that `/Applications/VirtualHIDBroker.app` is allowed in
**System Settings > Privacy & Security > Device Control and Data Access**, and activate a machine license under
**Troubleshooting > Virtual HID Broker License** in Lumax. The menu bar **Virtual HID Broker** submenu also
shows license status and links for license management and downloads. If the broker or license is unavailable, the
Troubleshooting page shows the broker response. Lumax can show a startup notice when gamepad input is enabled
and the broker or license is unavailable. Choose **None** under **Configuration > Input > Gamepad Backend** to disable
virtual gamepads and that notice without affecting keyboard or mouse input. Reconnect the Moonlight session after choosing
a different emulated gamepad profile.

### Clipboard sync copies stale content
Clipboard sync is not part of the base Moonlight protocol, so confirm the client before investigating
the host. VoidLink carries text and images over the private control packet `0x5508`. Artemis carries
text over HTTP, through `GET` and `POST /actions/clipboard?type=text` on the nvhttp server; those answer
`400` for any other type and `403` unless that client owns a running session, and Artemis pulls the host
clipboard only when its window loses focus or from its quick menu, so the download is not continuous.
The stock Moonlight clients read the clipboard only for local `Ctrl`+`V` key injection, so a Windows,
macOS, Linux or Android client pairs and streams normally while never exchanging clipboard content:
pasting then yields whatever was already on that side, which reads as "it copies something old".

Confirm which case you are in by reading the reason Lumax records for every copy:

```bash
grep "Clipboard sync" ~/.config/lumax/lumax.log
```

Lumax records the offer decision once per session, so the first thing to read is what it decided
when the stream started:

| Log line | Meaning |
|---|---|
| `Clipboard sync is offered to this client` | The setting is on. Lumax sends every clipboard change. |
| `Clipboard sync is not offered to this client: off_config (client x-ml-general.featureFlags=0x…)` | `clipboard_sync` is disabled in the configuration. |

The flags in that line are printed for triage only. They come from `x-ml-general`, whose bit
space carries FEC status, session id and DualSense haptics — no clipboard bit — so `0x3` there
is a normal VoidLink client and `0x7` is the same client with DualSense haptics. Neither value
says anything about clipboard support.

During a copy, every packet is accounted for:

| Log line | Meaning |
|---|---|
| `Clipboard sync received … bytes from client` | An inbound item reached the host clipboard. |
| `Clipboard sync sent … bytes to client` | An outbound item reached the client. |
| `Clipboard sync skipped: echo of token …` | The client handed back something Lumax had just sent it. Working as intended. |
| `Clipboard sync skipped: session not in RUNNING state` | The clipboard changed while no session was streaming. The next change is sent. |
| `Clipboard sync dropped: malformed frame (… bytes)` | The client sent a payload without the version 1 header. |
| `Clipboard sync dropped: malformed reference (… bytes)` | A reference frame carried JSON Lumax could not use. |
| `Clipboard sync dropped: reference … is missing or expired` | The blob the reference named is gone. Items live 60 seconds and the store does not survive a restart. |
| `Clipboard sync dropped: unsupported reference mime …` | The referenced item is neither `image/…` nor `text/…`. |
| `Clipboard sync skipped: … payload exceeds … bytes` | The item is larger than the `65490` byte payload a frame can carry. The menu bar also shows a notification naming the size. A client accepts one frame of `65500` bytes at most, so the item cannot be delivered; it has to be shrunk or sent out of band by a client that can fetch a stored blob. |

When a session ends, Lumax summarises what it moved:

```
Clipboard sync for this session: 3 sent, 2 received, 1 dropped
```

`dropped` counts only the failures in the table above. An echo is not counted, because handing back
something Lumax had just sent is working as intended rather than a failure.

When the log shows no `Clipboard sync` lines at all during a copy, the client never sent one, which
points back at the offer decision above. That also covers an item too large for one frame: the client
tests its own frame size before sending, so nothing reaches the log at all.

### Dynamic session lookup failed
If you get this error:

> Dynamic session lookup supported but failed: launchd did not provide a socket path, verify that
> org.freedesktop.dbus-session.plist is loaded!

Try this.
```bash
launchctl load -w /Library/LaunchAgents/org.freedesktop.dbus-session.plist
```
