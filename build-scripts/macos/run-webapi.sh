#!/bin/bash
# Start gphoto2-webapi on macOS (used by the LaunchAgent, also fine by hand).
#
#   macos/run-webapi.sh [extra gphoto2-webapi options]
#
# ptpcamerad (Image Capture / Photos) claims a PTP camera as soon as it is
# plugged in; libgphoto2 then fails with "Could not claim the USB device".
# It is stopped before the start; the server reconnects to the camera by
# itself (every 3 s) once it is free again.
set -u

PREFIX="${PREFIX:-$HOME/.local/gphoto2}"
PORT="${GPHOTO2_WEBAPI_PORT:-8866}"
BIND="${GPHOTO2_WEBAPI_BIND:-0.0.0.0}"

killall -9 ptpcamerad 2>/dev/null && echo "stopped ptpcamerad"

exec "$PREFIX/bin/gphoto2-webapi" --keep "$@" \
  --server-url="http://$BIND:$PORT" \
  --html-root="$PREFIX/share/gphoto2-webapp" \
  --server
