#!/bin/bash
# Quick inertia check: 20 seconds, one motion, prints a verdict when it is done.
#
#   ./lumax-inertia.command          # 20 seconds (about 6 flings)
#   ./lumax-inertia.command 30       # 30 seconds
#
# Only one thing to do: every 3 seconds, flick quickly and then release, and let it coast to a
# stop on its own. No slow scrolling, no horizontal scrolling, no three-way comparison.
#
# What gets recorded is the events the system actually received; at the end any stutter is
# attributed to the client or to Lumax. The file lives in tools/scroll-prof/ in the repo, and
# there is usually a symlink of the same name on the Desktop so you can double-click it.
set -uo pipefail

DUR="${1:-20}"
DIR="$(cd "$(dirname "${BASH_SOURCE[0]:-$0}")" && pwd)"

echo "──────────────────────────────────────────────"
echo "  慣性檢測（${DUR} 秒）"
echo "  動作只有一個：每 3 秒「快速滑一下放開」，做 $((DUR / 3)) 次"
echo "  每次之間等它完全停住再滑下一次"
echo "──────────────────────────────────────────────"

"$DIR/lumax-scroll-profile.command" lumax "$DUR" --free || true

NEW=$(ls -t "$DIR/scroll-data"/lumax_*.csv 2>/dev/null | head -1)
if [ -z "$NEW" ]; then
  echo "沒有找到 CSV，無法分析。"
  exit 1
fi
python3 "$DIR/lumax-inertia.py" "$NEW"
echo
echo "原始檔：$NEW"
