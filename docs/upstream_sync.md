# Upstream Sunshine Sync Tracker

Tracks which commits from `LizardByte/Sunshine` (`upstream/master`) have been evaluated and ported into Lumax
on top of the actual rebase base tag.

## Current Baseline

- **Rebase base tag:** `v2026.1123.40502` (computed by `cmake/prep/build_version.cmake`)
- **Last checked date:** `2026-12-25`
- **Last checked upstream commit:** `58591f2a3` (latest tag: `v2026.1225.24740`)
- **Web UI label:** `upstreamSyncedDate` in `src_assets/common/assets/web/Home.vue`

## Ported PRs / Commits (Since `v2026.1123.40502`)

| Upstream PR | Commit | Summary | Notes |
| --- | --- | --- | --- |
| #6249 | `0b17699d3` | VideoToolbox encoding throughput improvements | Ported into `vt_encoder.mm` / `video.cpp` |
| #6253 | `10177802d` | Name the current app in tray stream notifications | Test updated to match `kTooltip` |
| #6283 | `acde255e3` | Suppress Virtual HID notices when gamepad input is disabled | Shared `configs/boolean.js` helper |
| #6291 | `3bfed0497` | Audio Sink device dropdown (`/api/audio-sinks`) | Common + macOS (`microphone.mm`) only |
| #6294 | `63ef8c9f4` | Display Id dropdown (`/api/displays`) | Common + macOS only |
| #6328 | `a077ac67f` | Send CSRF tokens when pairing devices & redact in debug logs | Included `Pin.vue` + `Pin.test.js` |
| #6383 | `75d588652` | Fetch cover search data from `app.lizardbyte.dev/GameDB` | Replaces `raw.githubusercontent.com` |

## Deliberately Skipped

| Upstream PR / Area | Reason |
| --- | --- |
| #6299 (`4f91ae84a`) | Large input refactor conflicting with macOS side-button/input code; macOS CoreGraphics backend has no persistent virtual keyboard/mouse |
| #6288 (`2ad5224a7`) | Built-in auto-updater; Lumax macOS uses Sparkle |
| `boost-1.93.0` & frontend `renovate` bumps | Deferred until the next full rebase |
| Linux / Flatpak / Arch / Windows changes | Lumax is macOS-only |
