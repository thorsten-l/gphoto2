#!/bin/bash
# Build a relocatable macOS package of gphoto2-webapi without Homebrew: all
# libraries are built from their release tarballs. For Intel Macs (Homebrew
# supports only Apple Silicon) and for packages that should run on older
# macOS versions. Needs only Xcode or the Command Line Tools (no sudo).
#
#   build-scripts/package-macos-source.sh
#   MACOSX_DEPLOYMENT_TARGET=12.0 build-scripts/package-macos-source.sh
#
# Built from release tarballs (downloaded with curl): pkgconf (build tool
# only), libtool's libltdl, libusb, popt, libexif, IJG libjpeg, libgphoto2
# with the patches of patches/. Without gettext (English messages only),
# libgd and readline; libxml2 and libcurl come from macOS.
#
# The repository needs a generated ./configure (autoreconf -fi) if autoconf
# and automake are not installed on this Mac: generate it on another Mac and
# copy the tree over. Output: build-scripts/dist/
#   gphoto2-webapi-<version>-macos-<arch>.tar.gz
set -euo pipefail

[ "$(uname -s)" = Darwin ] || { echo "package-macos-source.sh: macOS only" >&2; exit 1; }
xcrun --find clang >/dev/null 2>&1 || { echo "package-macos-source.sh: Xcode or the Command Line Tools are required" >&2; exit 1; }

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
REPO_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"
DIST_DIR="${DIST_DIR:-$SCRIPT_DIR/dist}"
WEBAPP_SRC="${WEBAPP_SRC:-$REPO_DIR/../gphoto2-webapp/webapp}"
WORK="$SCRIPT_DIR/build/macos-source"
STAGE="$WORK/gphoto2-webapi"
TOOLS="$WORK/tools"
JOBS="$(sysctl -n hw.ncpu)"

PKGCONF_VERSION="${PKGCONF_VERSION:-2.5.1}"
LIBTOOL_VERSION="${LIBTOOL_VERSION:-2.6.2}"
LIBUSB_VERSION="${LIBUSB_VERSION:-1.0.30}"
POPT_VERSION="${POPT_VERSION:-1.19}"
LIBEXIF_VERSION="${LIBEXIF_VERSION:-0.6.26}"
JPEG_VERSION="${JPEG_VERSION:-9f}"
LIBGPHOTO2_VERSION="${LIBGPHOTO2_VERSION:-2.5.34}"
export MACOSX_DEPLOYMENT_TARGET="${MACOSX_DEPLOYMENT_TARGET:-12.0}"

[ -d "$WEBAPP_SRC" ] || { echo "package-macos-source.sh: web app not found: $WEBAPP_SRC (set WEBAPP_SRC)" >&2; exit 1; }

rm -rf "$STAGE" "$WORK/src" "$TOOLS"
mkdir -p "$WORK/downloads" "$WORK/src" "$STAGE" "$TOOLS"

export PATH="$TOOLS/bin:$PATH"
export PKG_CONFIG_PATH="$STAGE/lib/pkgconfig"
export PKG_CONFIG_LIBDIR="$STAGE/lib/pkgconfig"
export CPPFLAGS="-I$STAGE/include"
export CFLAGS="-O2"
export LDFLAGS="-L$STAGE/lib -Wl,-headerpad_max_install_names"

# fetch <url>: download once into downloads/, unpack into src/, print the directory
fetch() {
  local url="$1" file
  file="$WORK/downloads/$(basename "$url")"
  [ -s "$file" ] || curl -fsSL -o "$file" "$url"
  tar -C "$WORK/src" -xf "$file"
  echo "$WORK/src/$(tar -tf "$file" | head -1 | cut -d/ -f1)"
}

# build <source dir> <prefix> [configure options]
build() {
  local dir="$1" prefix="$2"; shift 2
  echo "=== $(basename "$dir")"
  (
    cd "$dir"
    ./configure --prefix="$prefix" "$@" >"$WORK/configure-$(basename "$dir").log" 2>&1 \
      || { tail -30 "$WORK/configure-$(basename "$dir").log"; exit 1; }
    make -j"$JOBS" >"$WORK/make-$(basename "$dir").log" 2>&1 \
      || { tail -30 "$WORK/make-$(basename "$dir").log"; exit 1; }
    make install >/dev/null
  )
}

# --- build tool: pkg-config (pkgconf)
d="$(fetch "https://distfiles.ariadne.space/pkgconf/pkgconf-$PKGCONF_VERSION.tar.xz")"
build "$d" "$TOOLS"
ln -sf pkgconf "$TOOLS/bin/pkg-config"

# --- libraries
d="$(fetch "https://ftp.gnu.org/gnu/libtool/libtool-$LIBTOOL_VERSION.tar.xz")"
build "$d" "$STAGE" --disable-static --enable-ltdl-install
d="$(fetch "https://github.com/libusb/libusb/releases/download/v$LIBUSB_VERSION/libusb-$LIBUSB_VERSION.tar.bz2")"
build "$d" "$STAGE" --disable-static
d="$(fetch "https://ftp.osuosl.org/pub/rpm/popt/releases/popt-1.x/popt-$POPT_VERSION.tar.gz")"
build "$d" "$STAGE" --disable-static --disable-nls
d="$(fetch "https://github.com/libexif/libexif/releases/download/v$LIBEXIF_VERSION/libexif-$LIBEXIF_VERSION.tar.bz2")"
build "$d" "$STAGE" --disable-static --disable-nls --disable-docs

# IJG libjpeg (autotools; libjpeg-turbo would need cmake): used by the ptp2,
# ax203 and jl2005c camera drivers. Built here, so no libjpeg of /usr/local
# (an old Homebrew) ends up in the package.
d="$(fetch "https://www.ijg.org/files/jpegsrc.v$JPEG_VERSION.tar.gz")"
build "$d" "$STAGE" --disable-static

d="$(fetch "https://github.com/gphoto/libgphoto2/releases/download/v$LIBGPHOTO2_VERSION/libgphoto2-$LIBGPHOTO2_VERSION.tar.gz")"
sh "$SCRIPT_DIR/patches/apply-libgphoto2-patches.sh" "$d"
build "$d" "$STAGE" --disable-static --disable-nls

# --- gphoto2 + gphoto2-webapi from this repository
echo "=== gphoto2-webapi"
mkdir "$WORK/src/gphoto2-webapi"
tar -C "$REPO_DIR" --exclude=./.git --exclude=./build-scripts/build --exclude=./build-scripts/dist -cf - . \
  | tar -C "$WORK/src/gphoto2-webapi" -xf -
(
  cd "$WORK/src/gphoto2-webapi"
  [ -x configure ] || autoreconf -fi
  # --without-jpeg: only the ASCII art preview of gphoto2 uses it
  ./configure --prefix="$STAGE" --disable-nls --without-cdk --without-aalib \
    --without-readline --without-jpeg >"$WORK/configure-gphoto2-webapi.log" 2>&1 \
    || { tail -30 "$WORK/configure-gphoto2-webapi.log"; exit 1; }
  make -j"$JOBS" >"$WORK/make-gphoto2-webapi.log" 2>&1 \
    || { grep -E 'error|Error' "$WORK/make-gphoto2-webapi.log" | head -30; exit 1; }
  make install >/dev/null
)
VERSION="$(sed -n 's/^#define WEBAPI_SERVER_VERSION "\(.*\)"/\1/p' "$REPO_DIR/gphoto2/server/gphoto2-webapi.h")"

# --- web app, clean up
mkdir -p "$STAGE/share"
cp -R "$WEBAPP_SRC" "$STAGE/share/gphoto2-webapp"
rm -rf "$STAGE/include" "$STAGE/lib/pkgconfig" "$STAGE/share/man" "$STAGE/share/doc" \
       "$STAGE/share/locale" "$STAGE/share/aclocal" "$STAGE/share/info" "$STAGE/share/libtool" \
       "$STAGE/share/libgphoto2" "$STAGE/share/libgphoto2_port" "$STAGE/lib/udev" \
       "$STAGE/bin/libtool" "$STAGE/bin/libtoolize" "$STAGE/bin/gphoto2-config" \
       "$STAGE/bin/gphoto2-port-config"
find "$STAGE/lib" -name '*.la' -delete
rm -f "$STAGE/lib/libgphoto2/print-camera-list"

# --- relocatable, start scripts, README.txt, tar.gz
"$SCRIPT_DIR/macos/finish-package.sh" "$STAGE" "$DIST_DIR" "$VERSION" \
  "$LIBGPHOTO2_VERSION" "built from source, patched"
