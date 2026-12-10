#!/bin/bash
# Build a release DMG (signed + notarized), then verify it ourselves at the end.
#
#   double-click                     pick a profile, then package a DMG from the existing
#                                    build (re-runs cmake + build if the signing identity changed)
#   ./lumax-dmg.command --full       re-run cmake + build + dmg (after changing code)
#   ./lumax-dmg.command --unsigned   no signing, no notarization (check the pipeline runs first)
#   ./lumax-dmg.command --release    use the Developer ID profile + notarization
#   ./lumax-dmg.command --dev        use the Apple Development profile (test Virtual HID locally)
#   ./lumax-dmg.command --profile=X  pick a profile (release / dev / a name under profiles / a path)
#   ./lumax-dmg.command --pixi       build against ~/.lumax-pixi (macOS 15+ compatible deps)
#   ./lumax-dmg.command --no-pixi    force system Homebrew deps even on macOS 16+ release builds
#
# Why this has to run in a desktop session: signing needs the login keychain, and a
# background session cannot unlock it. Measured from an SSH session whose console user is
# logged in, codesign returned errSecInternalComponent for every file, notarytool reported
# its keychain profile unusable, and cpack died signing libboost_atomic.dylib only after the
# build had already succeeded. The DMG window layout is not the problem: the AppleScript that
# drives Finder finished in 7.5 s from that same session and produced a correctly laid out
# image, because Apple events reach a Finder that is already running. So the blocker is the
# keychain, and --unsigned is the way to check the pipeline without it.
#
# Why --step=dmg is enough: signing is not a compile-time step, it happens in the
# install/CPack scripts behind the SHOULD_SIGN environment variable (macos_build.sh sets it
# for the dmg step). As long as APPLE_CODESIGN_IDENTITY in CMakeCache.txt matches this run,
# the same build directory can be repackaged straight into a DMG.
set -uo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]:-$0}")" && pwd)"
REPO="$(cd "$SCRIPT_DIR/../.." && pwd)"
BUILD_DIR="$REPO/cmake-build-macos-app"
DMG="$BUILD_DIR/cpack_artifacts/Lumax.dmg"
PROFILES_DIR="$REPO/src_assets/macos/profiles"
PROFILE_KIND_SH="$SCRIPT_DIR/profile-kind.sh"
PROFILE_FILE=""
IDENTITY="${APPLE_CODESIGN_IDENTITY:-}"
STEP="dmg"
SIGN="yes"
NOTARIZE=""
PROFILE_ARG=""
PIXI_MODE="auto"
PIXI_DIR="$HOME/.lumax-pixi"

for a in "$@"; do
  case "$a" in
    --full) STEP="all" ;;
    --unsigned) SIGN="" ;;
    --dev) PROFILE_ARG="dev" ;;
    --release) PROFILE_ARG="release" ;;
    --profile=*) PROFILE_ARG="${a#*=}" ;;
    --pixi) PIXI_MODE="on" ;;
    --no-pixi) PIXI_MODE="off" ;;
    -h|--help) sed -n '2,22p' "$0"; exit 0 ;;
    *) echo "不認識的參數：${a}（可用：--full --unsigned --dev --release --profile=... --pixi --no-pixi）"; exit 1 ;;
  esac
done

echo "──────────────────────────────────────────────"
echo "  Lumax 正式版 DMG"
echo "──────────────────────────────────────────────"

# 1) Print the session for context only. It is not the test: a locked keychain still
# answers read requests, and an unlocked one is what signing needs, so the keychain is
# probed with a real signature once the identity is known, below.
SESSION="$(launchctl managername 2>/dev/null || echo '?')"
# The braces matter: a full-width parenthesis after a bare $name is absorbed into it.
echo "ℹ️  launchd session：${SESSION}（簽章：$([ -n "$SIGN" ] && echo 是 || echo 否)）"

# 1.5) Pick a provisioning profile (src_assets/macos/profiles/)
_profile_kind() {
  if [ -x "$PROFILE_KIND_SH" ]; then
    "$PROFILE_KIND_SH" "$1" 2>/dev/null || echo "unknown"
  else
    echo "unknown"
  fi
}

_find_profile_by_kind() {
  local want="$1"
  local f
  for f in "$PROFILES_DIR"/*.provisionprofile; do
    [ -f "$f" ] || continue
    if [ "$(_profile_kind "$f")" = "$want" ]; then
      echo "$f"
      return 0
    fi
  done
  return 1
}

if [ -n "$SIGN" ]; then
  AVAILABLE_PROFILES=()
  if [ -d "$PROFILES_DIR" ]; then
    for f in "$PROFILES_DIR"/*.provisionprofile; do
      [ -f "$f" ] && AVAILABLE_PROFILES+=("$f")
    done
  fi

  # Prefer a distribution profile, then the first one found, then the legacy path
  DEFAULT_PROFILE="$(_find_profile_by_kind distribution || true)"
  if [ -z "$DEFAULT_PROFILE" ] && [ "${#AVAILABLE_PROFILES[@]}" -gt 0 ]; then
    DEFAULT_PROFILE="${AVAILABLE_PROFILES[0]}"
  elif [ -z "$DEFAULT_PROFILE" ] && [ -f "$REPO/src_assets/macos/Lumax.provisionprofile" ]; then
    DEFAULT_PROFILE="$REPO/src_assets/macos/Lumax.provisionprofile"
  fi

  if [ -n "$PROFILE_ARG" ]; then
    case "$PROFILE_ARG" in
      dev|development)
        PROFILE_FILE="$(_find_profile_by_kind development || true)"
        if [ -z "$PROFILE_FILE" ]; then
          echo "❌ 在 $PROFILES_DIR 找不到 Apple Development profile。"
          exit 1
        fi
        ;;
      release|dist|distribution)
        PROFILE_FILE="$(_find_profile_by_kind distribution || true)"
        if [ -z "$PROFILE_FILE" ]; then
          echo "❌ 在 $PROFILES_DIR 找不到 Developer ID（distribution）profile。"
          exit 1
        fi
        ;;
      *)
        if [ -f "$PROFILE_ARG" ]; then
          PROFILE_FILE="$PROFILE_ARG"
        elif [ -f "$PROFILES_DIR/$PROFILE_ARG" ]; then
          PROFILE_FILE="$PROFILES_DIR/$PROFILE_ARG"
        else
          echo "❌ 找不到指定的 profile：${PROFILE_ARG}"
          exit 1
        fi
        ;;
    esac
  elif [ -t 0 ] && [ "${#AVAILABLE_PROFILES[@]}" -gt 1 ]; then
    DEFAULT_NAME="$(basename "${DEFAULT_PROFILE:-none}")"
    echo "偵測到多個 provisioning profile，請選擇（直接按 Enter 預設：${DEFAULT_NAME}）："
    idx=1
    for f in "${AVAILABLE_PROFILES[@]}"; do
      kind="$(_profile_kind "$f")"
      echo "  [$idx] $(basename "$f")  (${kind})"
      idx=$((idx + 1))
    done
    printf "請輸入編號 [1-%d / Enter=預設]：" "${#AVAILABLE_PROFILES[@]}"
    read -r choice
    if [ -n "$choice" ]; then
      if [[ "$choice" =~ ^[0-9]+$ ]] && [ "$choice" -ge 1 ] && [ "$choice" -le "${#AVAILABLE_PROFILES[@]}" ]; then
        PROFILE_FILE="${AVAILABLE_PROFILES[$((choice - 1))]}"
      else
        echo "❌ 無效的編號：${choice}"
        exit 1
      fi
    else
      PROFILE_FILE="$DEFAULT_PROFILE"
    fi
  else
    PROFILE_FILE="$DEFAULT_PROFILE"
  fi

  if [ -n "$PROFILE_FILE" ]; then
    export APPLE_PROVISION_PROFILE="$PROFILE_FILE"
    echo "✅ 使用 profile：$(basename "$PROFILE_FILE")"
  fi
fi

# 2) Signing identity: choose Apple Development or Developer ID from the type embedded in the profile
PROFILE_KIND="$(_profile_kind "${PROFILE_FILE:-}")"
if [ -n "$SIGN" ]; then
  # What we need is the name inside the quotes. find-identity's second field is the SHA-1, and
  # passing that to --sign selects an identity you cannot see.
  if [ -z "$IDENTITY" ] && [ "$PROFILE_KIND" = "development" ]; then
    IDENTITY="$(security find-identity -p codesigning -v 2>/dev/null \
      | sed -n 's/.*"\(Apple Development:[^"]*\)".*/\1/p' | head -1)"
    if [ -n "$IDENTITY" ]; then
      echo "ℹ️  偵測到 Development profile（$(basename "$PROFILE_FILE")），選用 Apple Development 憑證以啟用 Virtual HID"
    fi
  fi
  if [ -z "$IDENTITY" ]; then
    IDENTITY="$(security find-identity -p codesigning -v 2>/dev/null \
      | sed -n 's/.*"\(Developer ID Application:[^"]*\)".*/\1/p' | head -1)"
  fi
  if [ -z "$IDENTITY" ]; then
    echo "❌ keychain 裡沒有「Developer ID Application」憑證。要準備的是：(Account Holder 才能建)"
    echo "   1) 鑰匙圈存取 → 憑證輔助程式 → 向憑證授權單位要求憑證（CA 電子郵件位址留空、勾「儲存到磁碟」→ 存成 .certSigningRequest）"
    echo "   2) developer.apple.com → Certificates, IDs & Profiles → Certificates → + → 選 Developer ID Application → 上傳 CSR → 下載後雙擊安裝"
    echo "   3) 公證還需要一把 App 專用密碼（account.apple.com → 登入與安全性 → App 專用密碼）"
    echo "      然後存成鑰匙圈設定檔（名字是寫死的）："
    echo "      xcrun notarytool store-credentials \"notarytool-password\" \\"
    echo "        --apple-id 你的AppleID --team-id 團隊ID --password xxxx-xxxx-xxxx-xxxx"
    echo "   （先想看看管線就跑 ./lumax-dmg.command --unsigned）"
    exit 1
  fi
  TEAM="${IDENTITY##*(}"; TEAM="${TEAM%%)}"
  echo "✅ 簽名身分：${IDENTITY}（profile 類型：${PROFILE_KIND}）"
  # Only Developer ID Application can be notarized; Apple Development skips notarization.
  if [[ "$IDENTITY" != Developer\ ID\ Application:* ]]; then
    NOTARIZE=""
    echo "ℹ️  Apple Development 憑證不送 Apple 公證，僅做本機簽名。"
  elif xcrun notarytool history --keychain-profile notarytool-password >/dev/null 2>&1; then
    NOTARIZE="yes"
    echo "✅ 公證設定檔：notarytool-password（team ${TEAM}）"
  else
    NOTARIZE=""
    echo "⚠️  notarytool-password 這個 profile 不能用（沒存或認證失敗），這次只簽名、不送公證。"
    echo "    補法：xcrun notarytool store-credentials notarytool-password --apple-id ... --team-id ${TEAM} --password xxxx-xxxx-xxxx-xxxx"
  fi
  export APPLE_CODESIGN_IDENTITY="$IDENTITY"

  # Sign one throwaway file before spending minutes on a build that would fail at this
  # same point. The session name is only a proxy for the keychain, and probing the
  # keychain by reading it would pass while locked: security find-generic-password still
  # answers, and only using the private key fails.
  probe_file="$(mktemp)"
  printf 'lumax keychain probe' > "$probe_file"
  probe_ok="yes"
  codesign --sign "$IDENTITY" "$probe_file" >/dev/null 2>&1 || probe_ok=""
  rm -f "$probe_file"

  if [ -z "$probe_ok" ]; then
    echo "❌ 無法用「${IDENTITY}」簽章 —— keychain 沒有解開（session：${SESSION}）。"
    echo "   背景 session 解不開登入鑰匙圈。實測：codesign 對任何檔案都回"
    echo "   errSecInternalComponent，notarytool 說它的 keychain profile 不能用，cpack 在"
    echo "   build 已經成功之後死在簽章 libboost_atomic.dylib。"
    echo "   請在登入桌面開終端機（或雙擊本檔案）。"
    echo "   只想驗 pipeline 而不簽章：./lumax-dmg.command --unsigned"
    exit 1
  fi
  echo "✅ keychain 可簽章"
fi

# Nothing configured yet, so run all instead
if [ "$STEP" = "dmg" ] && [ ! -f "$BUILD_DIR/CPackConfig.cmake" ]; then
  STEP="all"
  echo "ℹ️  尚未建置過 → 改跑 cmake + build + dmg"
fi

# The signing identity is expanded into cmake_install.cmake at configure time, so all only has
# to be re-run when APPLE_CODESIGN_IDENTITY in CMakeCache.txt differs from this run.
if [ -n "$SIGN" ] && [ "$STEP" = "dmg" ]; then
  CACHED_IDENTITY=""
  if [ -f "$BUILD_DIR/CMakeCache.txt" ]; then
    CACHED_IDENTITY="$(sed -n 's/^APPLE_CODESIGN_IDENTITY:STRING=//p' "$BUILD_DIR/CMakeCache.txt" | head -1)"
  fi
  if [ "$CACHED_IDENTITY" != "$IDENTITY" ]; then
    STEP="all"
    echo "ℹ️  簽名身分與上次 configure 不同 → 改跑 cmake + build + dmg"
  fi
fi

# PROJECT_VERSION comes from `git describe` at configure time and is baked into Info.plist, so
# a tag added after the last configure would otherwise be packaged as the previous version.
# The --match, both --exclude patterns and the v-strip have to stay identical to
# cmake/prep/build_version.cmake, or this compares against a version CMake would never pick and
# forces a full rebuild on every run.
VERSION="$(tr -d '[:space:]' < "$REPO/LUMAX_VERSION" 2>/dev/null || echo unknown)"

if [ "$STEP" = "dmg" ] && [ -f "$BUILD_DIR/CMakeCache.txt" ]; then
  CACHED_VERSION="$(sed -n 's/^SUNSHINE_REBASE_VERSION:INTERNAL=//p' "$BUILD_DIR/CMakeCache.txt" | head -1)"
  CURRENT_VERSION="$(git -C "$REPO" describe --tags --abbrev=0 --match 'v*' \
    --exclude 'v[0-9].[0-9]*' --exclude 'v[0-9][0-9].[0-9]*' 2>/dev/null)"
  CURRENT_VERSION="${CURRENT_VERSION#v}"
  CACHED_LUMAX_VERSION="$(sed -n 's/^CMAKE_PROJECT_VERSION:STATIC=//p' "$BUILD_DIR/CMakeCache.txt" | head -1)"
  if { [ -n "$CURRENT_VERSION" ] && [ "$CACHED_VERSION" != "$CURRENT_VERSION" ]; } ||
     { [ "$VERSION" != "unknown" ] && [ "$CACHED_LUMAX_VERSION" != "$VERSION" ]; }; then
    STEP="all"
    echo "ℹ️  版本與上次 configure 不同（${CACHED_LUMAX_VERSION:-未記錄} / ${CACHED_VERSION:-未記錄} → ${VERSION} / ${CURRENT_VERSION}）→ 改跑 cmake + build + dmg"
  fi
fi
if [ -n "$SIGN" ]; then
  if [ -n "$NOTARIZE" ]; then SIGN_TEXT="是（送公證）"; else SIGN_TEXT="是（只簽名，不送公證）"; fi
else
  SIGN_TEXT="否"
fi

# 2.5) Decide whether to use ~/.lumax-pixi (macOS 15+ compatible deps)
USE_PIXI=""
HOST_OS_MAJOR="$(sw_vers -productVersion 2>/dev/null | cut -d. -f1)"
if [ "$PIXI_MODE" = "on" ]; then
  USE_PIXI="yes"
elif [ "$PIXI_MODE" = "auto" ] && [ -n "$NOTARIZE" ] && [ "${HOST_OS_MAJOR:-0}" -ge 16 ] && command -v pixi >/dev/null 2>&1; then
  USE_PIXI="yes"
fi

if [ -n "$USE_PIXI" ]; then
  if ! command -v pixi >/dev/null 2>&1; then
    echo "❌ 指定了 --pixi，但找不到 pixi（請先執行 brew install pixi）。"
    exit 1
  fi
  PIXI_PREFIX="$PIXI_DIR/.pixi/envs/default"
  if [ ! -d "$PIXI_PREFIX" ] || [ ! -f "$PIXI_PREFIX/lib/libminiupnpc.dylib" ]; then
    echo "ℹ️  正在初始化 macOS 15 相容依賴環境（${PIXI_DIR}）..."
    mkdir -p "$PIXI_DIR"
    if [ ! -f "$PIXI_DIR/pixi.toml" ]; then
      pixi init "$PIXI_DIR"
    fi
    (cd "$PIXI_DIR" && pixi add libboost-devel openssl icu libopus libcurl pkg-config) || exit 1
    if [ ! -f "$PIXI_PREFIX/lib/libminiupnpc.dylib" ]; then
      MINIUPNP_TMP="$(mktemp -d /tmp/lumax-miniupnp.XXXXXX)"
      curl -sL "https://github.com/miniupnp/miniupnp/archive/refs/tags/miniupnpc_2_3_3.tar.gz" | tar -xz -C "$MINIUPNP_TMP" &&
        cmake -S "$MINIUPNP_TMP/miniupnp-miniupnpc_2_3_3/miniupnpc" -B "$MINIUPNP_TMP/build" \
          -DCMAKE_OSX_DEPLOYMENT_TARGET=15.0 \
          -DCMAKE_INSTALL_PREFIX="$PIXI_PREFIX" \
          -DCMAKE_INSTALL_NAME_DIR="$PIXI_PREFIX/lib" \
          -DUPNPC_BUILD_SHARED=ON -DUPNPC_BUILD_STATIC=OFF -DUPNPC_BUILD_TESTS=OFF -DUPNPC_BUILD_SAMPLE=OFF &&
        cmake --build "$MINIUPNP_TMP/build" -j8 &&
        cmake --install "$MINIUPNP_TMP/build"
      MINIUPNP_RC=$?
      rm -rf "$MINIUPNP_TMP"
      [ $MINIUPNP_RC -eq 0 ] || exit $MINIUPNP_RC
    fi
  fi
  export LUMAX_PIXI_PREFIX="$PIXI_PREFIX"
  BUILD_DIR="$REPO/cmake-build-macos-app-pixi"
  DMG="$BUILD_DIR/cpack_artifacts/Lumax.dmg"
  export LUMAX_BUILD_DIR="$BUILD_DIR"
  echo "✅ 依賴模式：Pixi（macOS 15+ 相容：${PIXI_PREFIX}）"
  if [ ! -f "$BUILD_DIR/CPackConfig.cmake" ]; then
    STEP="all"
  fi
else
  echo "ℹ️  依賴模式：系統 Homebrew"
fi

echo "版本：${VERSION}    步驟：${STEP}    簽名：${SIGN_TEXT}"
echo

cd "$REPO" || exit 1
ARGS=(--step="${STEP}" --skip-tests)
if [ -z "$SIGN" ]; then
  ARGS+=(--skip-codesign --skip-notarize)
elif [ -z "$NOTARIZE" ]; then
  ARGS+=(--skip-notarize)  # 沒有可用的 profile 時 notarytool 一定失敗，先別送
fi

./scripts/macos_build.sh "${ARGS[@]}"
STATUS=$?
echo
if [ $STATUS -ne 0 ]; then
  echo "❌ 打包失敗（exit ${STATUS}）。上面是原始錯誤。"
  exit $STATUS
fi

# 3) Verify it ourselves: signing, Gatekeeper, and whether notarization was stapled
if [ ! -f "$DMG" ]; then
  echo "❌ 找不到 $DMG"
  exit 1
fi
APP="$BUILD_DIR/cpack_artifacts/_CPack_Packages/Darwin/DragNDrop/Lumax/.Lumax/Lumax.app"
OUT="$HOME/Desktop/Lumax-$VERSION-$(uname -m).dmg"
cp -f "$DMG" "$OUT"

echo "── 產物 ─────────────────────────────"
ls -lh "$OUT" | awk '{print $5, $NF}'
if [ -n "$SIGN" ]; then
  echo "── codesign ─────────────────────────"
  codesign -dvv "$APP" 2>&1 | grep -E "^(Identifier|Authority|TeamIdentifier|Runtime)" | sed 's/^/  /'
  codesign --verify --deep --strict --verbose=1 "$APP" 2>&1 | tail -1 | sed 's/^/  /'
  if [ -n "$NOTARIZE" ]; then
    echo "── Gatekeeper ───────────────────────"
    spctl -a -vv "$APP" 2>&1 | sed 's/^/  /'
    echo "── 公證 staple ──────────────────────"
    xcrun stapler validate "$OUT" 2>&1 | tail -2 | sed 's/^/  /'
  else
    echo "ℹ️  本次未送 Apple 公證，略過 Gatekeeper / stapler 驗證。"
  fi
fi
echo
echo "拿到另一台 Mac 就拖這個：$OUT"
echo "（未簽名或僅 Apple Development 簽名的話，對方要用 right-click → Open，或 xattr -d com.apple.quarantine 那個 dmg）"
