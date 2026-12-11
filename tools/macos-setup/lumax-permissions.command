#!/bin/bash
# Lumax macOS permission guide (two TCC permissions, plus the walkthrough)
#
# Why this tool exists: macOS grants a permission to the program that asks for it, not to
# the install you meant to configure. A script run from outside therefore reports its own
# permissions, or Terminal's, and only what Lumax itself reports counts. Division of work:
#   app (lumax --permissions): query, ask the system, decide the order, one item at a time
#   this script: everything you see -- explanations, which pane to open now, progress, and
#                what to do at the end
# The two communicate through a report file: the guide process writes active=<key> to record
# which item is current.
#
# Usage: double-click, or run this file from a terminal.

set -u

APP="/Applications/Lumax.app"
BREW="/opt/homebrew/opt/lumax/bin/lumax"
REPORT="$(mktemp /tmp/lumax-permissions.XXXXXX)"
trap 'rm -f "$REPORT" "$REPORT.tmp"' EXIT

# Order and contents must match the identifiers in src/platform/macos/permissions.mm.
# This build injects with CGEventPost only (needs Accessibility); Input Monitoring is not
# required. Do not add it back.
KEYS=(screen_recording input)
NAMES=(
  "屏幕录制      截取桌面画面（视频流）"
  "辅助功能      送出键盘、鼠标、滚动事件"
)
ACTIONS=(
  "在列表里把 Lumax 的开关打开"
  "在列表里把 Lumax 的开关打开（若 macOS 要求先退出 Lumax，同意，之后再开一次）"
)

# Five minutes per item is the ceiling.
WAIT_PER_ITEM="${LUMAX_PERMS_WAIT:-300}"   # 测试时可以缩短

green() { printf '\033[32m%s\033[0m\n' "$1"; }
red() { printf '\033[31m%s\033[0m\n' "$1"; }
dim() { printf '\033[2m%s\033[0m\n' "$1"; }
bold() { printf '\033[1m%s\033[0m\n' "$1"; }

# Index of a key in the array, or -1.
index_of() {
  local i
  for i in "${!KEYS[@]}"; do
    [ "${KEYS[$i]}" = "$1" ] && { echo "$i"; return; }
  done
  echo "-1"
}

# ── Session check ─────────────────────────────────────────────────────────
# Authorization dialogs, System Settings panes, and a Finder selection only exist in a
# logged-in desktop (Aqua). Run over SSH (a Background session) and all of it lands in a
# session nobody sees: the guide process still polls and still updates its report file, but
# nothing appears on screen, so it looks like the tool never ran.
# Set LUMAX_PERMS_ALLOW_ANY_SESSION=1 to skip this when testing the script's logic (nothing
# will appear on screen).
SESSION="$(launchctl managername 2>/dev/null || echo unknown)"
if [ "$SESSION" != "Aqua" ] && [ "${LUMAX_PERMS_ALLOW_ANY_SESSION:-0}" != "1" ]; then
  bold "现在的位置不是登录桌面（工作階段：${SESSION}）"
  dim "请双击本档案，或在你自己登录的桌面里开「终端机」执行它。"
  dim "从 SSH 跑的话系统设置和授权窗都不会出现，引导会一直等。"
  exit 1
fi

# ── Clear leftover guide instances ────────────────────────────────────────
# An instance left running from an earlier attempt holds the TCC request with nobody to
# answer it, and macOS settles the timeout as "denied". From then on it will not prompt
# again, and the pane will stop listing Lumax at all.
stale="$(pgrep -f -- '-[-]permissions --report' | tr '\n' ' ')"
if [ -n "$stale" ]; then
  dim "发现上次没结束的引导实例（pid: ${stale}），先收掉——不然它们会把授权要求握在手里。"
  pkill -f -- '-[-]permissions --report' 2>/dev/null
  sleep 1
fi
echo

# ── Pick the installation to check ────────────────────────────────────────
TARGET=""
if [ -d "$APP" ]; then
  TARGET="app"
  bold "要检查的安装：$APP"
  dim "（以 app 自己的身份跑检查，权限才会归给 app）"
elif [ -x "$BREW" ]; then
  TARGET="brew"
  bold "要检查的安装：$BREW"
  dim "注意：从终端机跑，权限会归给终端机（不是 LaunchAgent 里的服务）。"
  dim "服务自己缺什么会在 ~/.config/lumax/lumax.log 里写出来。"
else
  bold "找不到 Lumax 安装。"
  dim "先装 DMG（拖进「应用程序」）。"
  exit 1
fi
echo

# Run one check/guide pass and record the state in $REPORT (active=<key>, and
# <key>=granted or <key>=missing).
probe() {
  : > "$REPORT"
  if [ "$TARGET" = "app" ]; then
    # The app has no terminal to print to, so it has to write its state to a file. -n opens a
    # separate instance, which exits once it has printed or finished guiding rather than
    # taking over the app's identity (-na returns immediately).
    open -na "$APP" --args --permissions --report "$REPORT" "$@"
  else
    "$BREW" --permissions --report "$REPORT" "$@" >/dev/null 2>&1 &
  fi

  # Wait for the file to appear; the app takes a moment to start.
  local _
  for _ in $(seq 1 60); do
    [ -s "$REPORT" ] && return 0
    sleep 0.5
  done
  return 1
}

# Render $REPORT as a table; pass quiet to omit the "N missing" line.
show() {
  local i missing=0
  for i in "${!KEYS[@]}"; do
    if grep -q "^${KEYS[$i]}=granted\$" "$REPORT" 2>/dev/null; then
      green "  ✅ ${NAMES[$i]}"
    else
      red "  ❌ ${NAMES[$i]}"
      missing=$((missing + 1))
    fi
  done
  if [ "${1:-}" != "quiet" ]; then
    echo -n "  缺 $missing 项"
    echo
  fi
  MISSING=$missing
}

# ── Step 1: status only ───────────────────────────────────────────────────
bold "第 1 步：看现在的状态"
if ! probe; then
  bold "❌ 检查没跑起来。"
  dim "如果 Lumax 是刚装好的，先开过一次 app（或在终端机跑一次 lumax --permissions）再试。"
  exit 1
fi
show
echo

if [ "${MISSING:-0}" -eq 0 ]; then
  green "全部都已经给了，不用动作。"
  dim "换版本（重装 DMG / 换签名）之后权限会重置，那时候再跑本工具。"
  exit 0
fi

bold "第 2 步：开始引导"
dim "一次只处理一项，也只开那一项的系统设置面板（macOS 同时只会显示一个面板）。"
dim "没弹授权窗是正常的：macOS 对同一项只弹一次，直接在面板里把开关打开就好。"
dim "每项最多等 ${WAIT_PER_ITEM} 秒，你打开开关这边就会多一个 ✅，然后才进下一项。"
echo
if [ -t 0 ]; then
  read -r -p "按 Enter 开始（Ctrl+C 离开）..." _
else
  sleep 1
fi
echo

# ── Step 3: follow the guide ──────────────────────────────────────────────
bold "第 3 步：现在照画面做（系统设置会一项一项开给你）"
probe --grant --wait "$WAIT_PER_ITEM" || true

active=""
frozen=0
previous="$(cat "$REPORT" 2>/dev/null)"
while pgrep -f "[-]-permissions --report" >/dev/null 2>&1; do   # bracket class keeps pgrep from matching itself
  current="$(cat "$REPORT" 2>/dev/null)"

  # Whichever item is current now, so we can name the pane to open.
  new_active="$(printf '%s\n' "$current" | sed -n 's/^active=//p')"
  if [ "$new_active" != "$active" ]; then
    idx="$(index_of "$new_active")"
    if [ "$idx" != "-1" ]; then
      echo
      bold "  → 现在：${NAMES[$idx]}"
      dim "     ${ACTIONS[$idx]}"
    fi
    active="$new_active"
  fi

  # The moment an item turns green.
  for i in "${!KEYS[@]}"; do
    k="${KEYS[$i]}"
    was="$(printf '%s\n' "$previous" | sed -n "s/^$k=//p")"
    now="$(printf '%s\n' "$current" | sed -n "s/^$k=//p")"
    [ "$was" = "missing" ] && [ "$now" = "granted" ] && green "  ✅ ${NAMES[$i]} 好了"
  done

  # A report file that stops changing means the guide is probably stuck in a system call, or
  # the item was settled as "denied" and the pane will not prompt again. Say so rather than
  # leaving anyone guessing at a frozen screen.
  if [ "$current" = "$previous" ]; then
    frozen=$((frozen + 1))
    if [ "$frozen" -eq 45 ]; then
      dim "  （45 秒没进展。如果面板里没有 Lumax 这一项：它被记成「已拒绝」了，"
      dim "    照本档案最后的修法清一次再重跑）"
    elif [ "$frozen" -ge 180 ]; then
      dim "  （3 分钟没进展，这边先收尾；剩下的项目照下面列的手动开就好）"
      break
    fi
  else
    frozen=0
  fi

  previous="$current"
  sleep 1
done
echo

# Check once more after the guide process exits, and treat that as the verdict: macOS may
# have asked it to quit partway through.
probe
show
echo

if [ "${MISSING:-0}" -eq 0 ]; then
  green "✅ 四项授权都给了。"
  bold "  现在请正式启动 Lumax：到「应用程序」双击 Lumax（或 Spotlight 搜 Lumax）。"
  dim "菜单栏图标只有正式跑起来才会出现；如果它已经在跑，先「结束」再开一次，"
  dim "因为跑着的进程只保留启动时拿到的权限。"
  exit 0
fi

dim "如果菜单栏出现两个 Lumax 图标：绑 port 的那个才是真的在服务，另一个是某个"
dim "实例退出后残留的图画（引导必须用 open -n 才能把参数传给 app，所以过程中会短暂"
dim "出现第二个实例）。结束 Lumax 再开一次就干净。"
echo
red "❌ 还有缺的（上面列的名字）。"
echo "     手动开：系统设置 → 隐私与安全性 →"
for i in "${!KEYS[@]}"; do
  grep -q "^${KEYS[$i]}=granted\$" "$REPORT" 2>/dev/null && continue
  echo "       ${NAMES[$i]}"
  dim "         ${ACTIONS[$i]}"
done
echo
dim "如果列表里已经有 Lumax 但开关是关的：打开它；macOS 可能要求先结束 Lumax，"
dim "就照它做，然后再开一次开关并重启 Lumax，接着重跑本工具。"
dim "如果面板里连 Lumax 都看不到：它被记成「已拒绝」了（要求没被答复就会这样结算，"
dim "比如引导实例跑到一半没结束）。已拒绝的状态 macOS 不再弹窗、清单也不列出来，要这样清："
echo
echo "       1. 菜单栏 Lumax 图标 → Quit"
echo "       2. tccutil reset All cc.saxcave.lumax"
dim "          （只想清一项就换服务名：ScreenCapture / Accessibility / ListenEvent /"
dim "            SystemPolicyAllFiles，例如 tccutil reset Accessibility cc.saxcave.lumax）"
echo "       3. 到「应用程序」双击 Lumax —— 它会重新提出要求，这时弹窗才会出现 → 按【允许】"
dim "          （屏幕录制也可以在面板里按左下角「+」手动选 Lumax.app）"
echo "       4. 再跑本工具"
echo
dim "如果列表里出现的是「bash」或「Terminal」：那是以前从别的身份跑造成的，"
dim "选中它按「−」删掉，再用本工具（app 那条路）重跑。"
exit 1
