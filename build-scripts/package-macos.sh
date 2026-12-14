#!/bin/bash
# Build a relocatable macOS package of gphoto2-webapi: bin/, the Homebrew
# libraries it needs (libgphoto2 with its camera drivers, libusb, libexif,
# popt, jpeg, gettext, ...), the web app and start scripts. Unpack it
# anywhere on a Mac of the same architecture and run ./run-webapi.sh -
# Homebrew is needed only to build the package, not to run it.
#
#   build-scripts/package-macos.sh
#   SKIP_DEPS=1 build-scripts/package-macos.sh     # skip "brew install"
#
# The package runs on the macOS version of the Homebrew bottles it was built
# from and newer (README.txt names it). Output: build-scripts/dist/
#   gphoto2-webapi-<version>-macos-<arm64|x86_64>.tar.gz
set -euo pipefail

[ "$(uname -s)" = Darwin ] || { echo "package-macos.sh: macOS only (use package-linux.sh for Linux)" >&2; exit 1; }
command -v brew >/dev/null || { echo "package-macos.sh: Homebrew is required" >&2; exit 1; }

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
REPO_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"
DIST_DIR="${DIST_DIR:-$SCRIPT_DIR/dist}"
NAME=gphoto2-webapi
WORK="$SCRIPT_DIR/build/macos-package"
STAGE="$WORK/$NAME"
ARCH="$(uname -m)"

rm -rf "$WORK"
mkdir -p "$WORK" "$DIST_DIR"

# --- build gphoto2 + gphoto2-webapi + web app into the stage directory
# (room in the Mach-O headers for the rewritten library paths)
PREFIX="$STAGE" BUILD_DIR="$WORK/build" \
  LDFLAGS="-Wl,-headerpad_max_install_names" \
  "$SCRIPT_DIR/build-macos.sh"
rm -rf "$STAGE/share/man" "$STAGE/share/doc" "$STAGE/share/locale" "$STAGE/include" "$STAGE/lib"
VERSION="$(sed -n 's/^#define WEBAPI_SERVER_VERSION "\(.*\)"/\1/p' "$REPO_DIR/gphoto2/server/gphoto2-webapi.h")"

# --- libgphoto2's camera drivers (camlibs) and port drivers (iolibs)
LIBGPHOTO2="$(brew --prefix libgphoto2)"
CAMLIB_SRC="$(ls -d "$LIBGPHOTO2"/lib/libgphoto2/*/ | head -1)"; CAMLIB_SRC="${CAMLIB_SRC%/}"
IOLIB_SRC="$(ls -d "$LIBGPHOTO2"/lib/libgphoto2_port/*/ | head -1)"; IOLIB_SRC="${IOLIB_SRC%/}"
mkdir -p "$STAGE/lib/libgphoto2" "$STAGE/lib/libgphoto2_port"
cp -R "$CAMLIB_SRC" "$STAGE/lib/libgphoto2/"
cp -R "$IOLIB_SRC" "$STAGE/lib/libgphoto2_port/"
find "$STAGE/lib" -name '*.la' -delete
chmod -R u+w "$STAGE"

# --- copy all non-system dylibs and rewrite the load paths to @rpath
python3 "$SCRIPT_DIR/macos/bundle-dylibs.py" "$STAGE"

# --- start scripts
cat > "$STAGE/env.sh" <<'EOF'
# sourced by the start scripts: where libgphoto2 finds its drivers
GPHOTO2_WEBAPI_HOME="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
CAMLIBS="$(ls -d "$GPHOTO2_WEBAPI_HOME"/lib/libgphoto2/*/ | head -1)"
IOLIBS="$(ls -d "$GPHOTO2_WEBAPI_HOME"/lib/libgphoto2_port/*/ | head -1)"
export CAMLIBS="${CAMLIBS%/}" IOLIBS="${IOLIBS%/}"
EOF
cat > "$STAGE/run-webapi.sh" <<'EOF'
#!/bin/bash
# Start the gphoto2-webapi server with the web app on port 8866.
#   ./run-webapi.sh [extra gphoto2-webapi options]
#   GPHOTO2_WEBAPI_BIND=127.0.0.1 GPHOTO2_WEBAPI_PORT=8866 ./run-webapi.sh
# ptpcamerad (Image Capture / Photos) claims a camera as soon as it is
# plugged in; it is stopped here, the server reconnects by itself.
. "$(dirname "$0")/env.sh"
PORT="${GPHOTO2_WEBAPI_PORT:-8866}"
BIND="${GPHOTO2_WEBAPI_BIND:-0.0.0.0}"
killall -9 ptpcamerad 2>/dev/null && echo "stopped ptpcamerad"
exec "$GPHOTO2_WEBAPI_HOME/bin/gphoto2-webapi" --keep "$@" \
  --server-url="http://$BIND:$PORT" \
  --html-root="$GPHOTO2_WEBAPI_HOME/share/gphoto2-webapp" \
  --server
EOF
cat > "$STAGE/gphoto2.sh" <<'EOF'
#!/bin/bash
# The gphoto2 command line tool of this package, e.g. ./gphoto2.sh --auto-detect
. "$(dirname "$0")/env.sh"
exec "$GPHOTO2_WEBAPI_HOME/bin/gphoto2" "$@"
EOF
chmod 755 "$STAGE"/*.sh

# oldest macOS the package runs on: the highest "minos" of all its files
MINOS="$(find "$STAGE/bin" "$STAGE/lib" -type f | while read -r f; do
  otool -l "$f" 2>/dev/null | awk '/LC_BUILD_VERSION/{b=1} b&&/minos/{print $2; b=0}'
done | sort -uV | tail -1)"
cat > "$STAGE/README.txt" <<EOF
gphoto2-webapi $VERSION for macOS ($ARCH), libgphoto2 $(basename "$CAMLIB_SRC")
Needs macOS ${MINOS:-?} or newer. Homebrew is not needed.

  ./run-webapi.sh            start the server and the web app: http://<host>:8866/
  ./gphoto2.sh --auto-detect the gphoto2 command line tool

The directory can be moved anywhere; the start scripts find the libraries and
camera drivers relative to themselves.

Downloaded with a browser, macOS blocks the unsigned programs. Allow them once:
  xattr -dr com.apple.quarantine <this directory>
EOF

ARCHIVE="$DIST_DIR/$NAME-$VERSION-macos-$ARCH.tar.gz"
tar -C "$WORK" -czf "$ARCHIVE" "$NAME"
echo
echo "bundled libraries: $(ls "$STAGE/lib" | grep -c '\.dylib$')"
echo "needs macOS ${MINOS:-?}"
ls -l "$ARCHIVE"
