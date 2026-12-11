#!/usr/bin/env bash
#
# Regenerate the macOS application icon from its vector source.
#
# The bundle ships src_assets/macos/build/lumax.icns, and the vector that produced it is
# src_assets/macos/build/lumax.svg. Rasterising that SVG by hand is easy to get wrong: the icon is
# a squircle inset 100 px inside a 1024 px canvas with no full-canvas background, so the margin has
# to stay transparent, and the SVG drops a shadow that reaches about 24 px past the squircle.
# Flattening onto white instead of keeping the alpha channel puts a white square around the icon in
# the Dock, and a rasteriser that ignores SVG filters loses the shadow.
#
# Requires librsvg, whose renderer honours feDropShadow, feGaussianBlur and feMerge:
#
#     brew install librsvg
#
set -euo pipefail

repo_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
svg="${repo_root}/src_assets/macos/build/lumax.svg"
out="${repo_root}/src_assets/macos/build/lumax.icns"

if ! command -v rsvg-convert >/dev/null 2>&1; then
  echo "rsvg-convert is not installed. Run: brew install librsvg" >&2
  exit 1
fi

# iconutil only accepts a directory whose name ends in .iconset, so the scratch directory has to be
# named rather than randomly suffixed.
work="$(mktemp -d)"
iconset="${work}/lumax.iconset"
mkdir -p "${iconset}"

trap 'rm -rf "${work}"' EXIT

# Apple expects every point size at both scales. icon_512x512@2x.png is the 1024 px master.
for size in 16 32 128 256 512; do
  rsvg-convert --width "${size}" --height "${size}" "${svg}" -o "${iconset}/icon_${size}x${size}.png"
  rsvg-convert --width "$((size * 2))" --height "$((size * 2))" "${svg}" -o "${iconset}/icon_${size}x${size}@2x.png"
done

iconutil -c icns "${iconset}" -o "${out}"

echo "wrote ${out}"