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
# from and newer (README.txt names it). For older macOS versions and Intel
# Macs (no Homebrew any more) use package-macos-source.sh.
# Output: build-scripts/dist/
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

# --- relocatable, start scripts, README.txt, tar.gz
"$SCRIPT_DIR/macos/finish-package.sh" "$STAGE" "$DIST_DIR" "$VERSION" \
  "$(basename "$CAMLIB_SRC")" "Homebrew"
