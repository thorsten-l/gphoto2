#!/bin/bash
# Install / remove gphoto2-webapi as a LaunchAgent (runs as the logged-in user,
# starts at login, restarted by launchd when it exits).
#
#   macos/launchagent.sh install     # write the plist and start the server
#   macos/launchagent.sh uninstall   # stop it and remove the plist
#   macos/launchagent.sh status
set -euo pipefail

LABEL=com.github.thorsten-l.gphoto2-webapi
DIR="$(cd "$(dirname "$0")" && pwd)"
PREFIX="${PREFIX:-$HOME/.local/gphoto2}"
PLIST="$HOME/Library/LaunchAgents/$LABEL.plist"
DOMAIN="gui/$(id -u)"

case "${1:-}" in
  install)
    [ -x "$PREFIX/bin/gphoto2-webapi" ] || { echo "not built: $PREFIX/bin/gphoto2-webapi (run ./build-macos.sh)" >&2; exit 1; }
    mkdir -p "$HOME/Library/LaunchAgents" "$HOME/Library/Logs"
    launchctl bootout "$DOMAIN/$LABEL" 2>/dev/null || true
    sed -e "s|@RUN_SCRIPT@|$DIR/run-webapi.sh|" -e "s|@PREFIX@|$PREFIX|" -e "s|@HOME@|$HOME|g" \
      "$DIR/gphoto2-webapi.plist.in" > "$PLIST"
    plutil -lint "$PLIST" >/dev/null
    launchctl bootstrap "$DOMAIN" "$PLIST"
    echo "installed $PLIST, log: ~/Library/Logs/gphoto2-webapi.log"
    ;;
  uninstall)
    launchctl bootout "$DOMAIN/$LABEL" 2>/dev/null || true
    rm -f "$PLIST"
    echo "removed $LABEL"
    ;;
  status)
    launchctl print "$DOMAIN/$LABEL" 2>/dev/null | grep -E '^\s*(state|pid|last exit code) =' || echo "$LABEL not loaded"
    ;;
  *)
    echo "usage: $0 install|uninstall|status" >&2; exit 2 ;;
esac
