#!/bin/bash
# Compare every recording under var/scroll-data together, or only the ones you name.
#
#   double-click / run directly    → compare all recordings
#   ./lumax-scroll-compare.command lumax_*.csv native_*.csv   → compare only those
#   ./lumax-scroll-compare.command --gestures                → also list each gesture in detail
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]:-$0}")" && pwd)"
DIR="${LUMAX_SCROLL_DATA:-$SCRIPT_DIR/../../var/scroll-data}"
SCRIPT="$SCRIPT_DIR/lumax-scroll-compare.py"

if [ ! -f "$SCRIPT" ]; then
  echo "找不到 $SCRIPT"
  exit 1
fi

if [ $# -eq 0 ]; then
  if ! ls "$DIR"/*.csv >/dev/null 2>&1; then
    echo "$DIR 裡還沒有記錄。先跑 lumax-scroll-profile.command（repo: tools/scroll-prof）"
    echo "建議順序：native → lumax → rustdesk（同一個視窗、同一組動作、各 60 秒）"
    exit 1
  fi
  python3 "$SCRIPT" --gestures "$DIR"/*.csv
else
  python3 "$SCRIPT" "$@"
fi
