#!/bin/bash
# Native macOS (Apple Silicon / Intel) build of gphoto2 + gphoto2-webapi
# (thorsten-l fork) and the gphoto2-webapp, on top of Homebrew's libgphoto2.
# macOS counterpart of build-native.sh; no sudo needed.
#
#   build-scripts/build-macos.sh               # brew deps + build + install to $PREFIX
#   SKIP_DEPS=1 build-scripts/build-macos.sh
#   GPHOTO2_SRC= build-scripts/build-macos.sh  # git clone of the fork instead of this checkout
#   PREFIX=/usr/local/gphoto2 build-scripts/build-macos.sh
#
# Sources: this repository; the web app from ../gphoto2-webapp/webapp next to
# it if present, otherwise a git clone. Build files go to build-scripts/build/.
set -euo pipefail

[ "$(uname -s)" = Darwin ] || { echo "build-macos.sh: macOS only (use build-native.sh on Linux)" >&2; exit 1; }
command -v brew >/dev/null || { echo "build-macos.sh: Homebrew is required (https://brew.sh)" >&2; exit 1; }

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
REPO_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"
PREFIX="${PREFIX:-$HOME/.local/gphoto2}"
GPHOTO2_REPO="${GPHOTO2_REPO:-https://github.com/thorsten-l/gphoto2-webapi.git}"
GPHOTO2_REF="${GPHOTO2_REF:-master}"
GPHOTO2_SRC="${GPHOTO2_SRC-$REPO_DIR}"
WEBAPP_REPO="${WEBAPP_REPO:-https://github.com/thorsten-l/gphoto2-webapp.git}"
WEBAPP_REF="${WEBAPP_REF:-main}"
if [ -z "${WEBAPP_SRC+set}" ] && [ -d "$REPO_DIR/../gphoto2-webapp/webapp" ]; then
  WEBAPP_SRC="$REPO_DIR/../gphoto2-webapp/webapp"
fi
WEBAPP_SRC="${WEBAPP_SRC:-}"
BUILD_DIR="${BUILD_DIR:-$SCRIPT_DIR/build/macos}"
JOBS="$(sysctl -n hw.ncpu)"

if [ -z "${SKIP_DEPS:-}" ]; then
  brew install libgphoto2 popt libexif jpeg-turbo readline gettext \
    autoconf automake libtool pkgconf
fi

# Homebrew outside of its build shims: tools, pkg-config files, headers, libs
BREW="$(brew --prefix)"
export PATH="$BREW/opt/gettext/bin:$BREW/opt/libtool/libexec/gnubin:$PATH"
export PKG_CONFIG_PATH="$BREW/lib/pkgconfig:$BREW/opt/readline/lib/pkgconfig${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}"
export CPPFLAGS="-I$BREW/include -I$BREW/opt/readline/include ${CPPFLAGS:-}"
export LDFLAGS="-L$BREW/lib -L$BREW/opt/readline/lib ${LDFLAGS:-}"

mkdir -p "$BUILD_DIR" "$PREFIX"
cd "$BUILD_DIR"

# --- gphoto2 + gphoto2-webapi
rm -rf gphoto2-webapi-src
if [ -n "$GPHOTO2_SRC" ]; then
  GPHOTO2_SRC="$(cd "$GPHOTO2_SRC" && pwd)"
  echo "using local gphoto2 source: $GPHOTO2_SRC"
  mkdir gphoto2-webapi-src
  (cd "$GPHOTO2_SRC" && git ls-files -z --cached --others --exclude-standard \
     | tar --null -T - -cf -) | tar -xf - -C gphoto2-webapi-src
else
  git clone --depth 1 --branch "$GPHOTO2_REF" "$GPHOTO2_REPO" gphoto2-webapi-src
fi
(
  cd gphoto2-webapi-src
  autoreconf --install --symlink
  ./configure --prefix="$PREFIX" --without-cdk --without-aalib
  make -j"$JOBS"
  make install
)

# --- web app (static files)
rm -rf gphoto2-webapp-src "$PREFIX/share/gphoto2-webapp"
mkdir -p "$PREFIX/share"
if [ -n "$WEBAPP_SRC" ]; then
  cp -R "$(cd "$WEBAPP_SRC" && pwd)" "$PREFIX/share/gphoto2-webapp"
else
  git clone --depth 1 --branch "$WEBAPP_REF" "$WEBAPP_REPO" gphoto2-webapp-src
  cp -R gphoto2-webapp-src/webapp "$PREFIX/share/gphoto2-webapp"
fi

echo
"$PREFIX/bin/gphoto2-webapi" --version | head -1
otool -L "$PREFIX/bin/gphoto2-webapi" | grep -E 'gphoto2|popt|exif|jpeg|intl'
echo "installed to $PREFIX (bin, share/gphoto2-webapp)"
echo "start: build-scripts/macos/run-webapi.sh   (stops ptpcamerad, which otherwise claims the camera)"
