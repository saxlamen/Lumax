#!/bin/sh
# Build an offline, locally signed probe using the Lumax provisioning profile.
set -eu
cd "$(dirname "$0")/../.."
out=cmake-build-mouse
app="$out/MouseProbe.app"
mkdir -p "$app/Contents/MacOS"
clang++ -std=c++20 -fobjc-arc -mmacosx-version-min=15.0 -I. -framework AppKit -framework IOKit -framework CoreGraphics tools/macos-verify/mouse-probe.mm src/platform/macos/native_mouse.mm -o "$app/Contents/MacOS/MouseProbe"
cp src_assets/macos/profiles/Lumax-DeveloperID.provisionprofile "$app/Contents/embedded.provisionprofile"
sed -e '/audio-input/{N;d;}' -e 's/@LUMAX_TEAM_ID@/3PNN7QU2V7/g' -e 's/@PROJECT_FQDN@/cc.saxcave.lumax/g' src_assets/macos/entitlements.hid.plist.in > "$out/probe.plist"
cat > "$app/Contents/Info.plist" <<'PLIST'
<plist version="1.0"><dict>
<key>CFBundleIdentifier</key><string>cc.saxcave.lumax</string>
<key>CFBundleExecutable</key><string>MouseProbe</string>
<key>CFBundlePackageType</key><string>APPL</string>
</dict></plist>
PLIST
codesign --force --options runtime --timestamp=none --entitlements "$out/probe.plist" --sign "Developer ID Application: HSINWEI LIAO (3PNN7QU2V7)" "$app"
codesign --verify --strict "$app"
