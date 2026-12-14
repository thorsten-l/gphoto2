#!/bin/bash
# Native (non-Docker) build of libgphoto2 + gphoto2/gphoto2-webapi (thorsten-l fork)
# and the gphoto2-webapp, for Debian/Ubuntu. Same result as the Dockerfile.
#
#   build-scripts/build-native.sh               # deps + build + install to $PREFIX
#   SKIP_DEPS=1 build-scripts/build-native.sh
#   GPHOTO2_SRC= build-scripts/build-native.sh  # git clone of the fork instead of this checkout
#
# Sources: this repository; the web app from ../gphoto2-webapp/webapp next to
# it if present, otherwise a git clone. Build files go to build-scripts/build/.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
REPO_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"
PREFIX="${PREFIX:-/opt/gphoto2}"
LIBGPHOTO2_VERSION="${LIBGPHOTO2_VERSION:-2.5.34}"
GPHOTO2_REPO="${GPHOTO2_REPO:-https://github.com/thorsten-l/gphoto2-webapi.git}"
GPHOTO2_REF="${GPHOTO2_REF:-master}"
GPHOTO2_SRC="${GPHOTO2_SRC-$REPO_DIR}"
WEBAPP_REPO="${WEBAPP_REPO:-https://github.com/thorsten-l/gphoto2-webapp.git}"
WEBAPP_REF="${WEBAPP_REF:-main}"
if [ -z "${WEBAPP_SRC+set}" ] && [ -d "$REPO_DIR/../gphoto2-webapp/webapp" ]; then
  WEBAPP_SRC="$REPO_DIR/../gphoto2-webapp/webapp"
fi
WEBAPP_SRC="${WEBAPP_SRC:-}"
BUILD_DIR="${BUILD_DIR:-$SCRIPT_DIR/build/linux}"
JOBS="$(nproc)"

if [ -z "${SKIP_DEPS:-}" ]; then
  sudo apt-get update -qq
  sudo DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
    build-essential pkg-config autoconf automake libtool autopoint gettext \
    ca-certificates curl git \
    libltdl-dev libusb-1.0-0-dev libxml2-dev libcurl4-gnutls-dev \
    libgd-dev libexif-dev libjpeg-dev \
    libpopt-dev libcdk5-dev libreadline-dev libncurses-dev
fi

mkdir -p "$BUILD_DIR"
cd "$BUILD_DIR"
sudo mkdir -p "$PREFIX"
sudo chown "$(id -u):$(id -g)" "$PREFIX"

# --- libgphoto2
if [ ! -d "libgphoto2-$LIBGPHOTO2_VERSION" ]; then
  curl -fsSL -o "libgphoto2-$LIBGPHOTO2_VERSION.tar.gz" \
    "https://github.com/gphoto/libgphoto2/releases/download/v$LIBGPHOTO2_VERSION/libgphoto2-$LIBGPHOTO2_VERSION.tar.gz"
  tar xf "libgphoto2-$LIBGPHOTO2_VERSION.tar.gz"
fi
"$SCRIPT_DIR/patches/apply-libgphoto2-patches.sh" "libgphoto2-$LIBGPHOTO2_VERSION"
(
  cd "libgphoto2-$LIBGPHOTO2_VERSION"
  ./configure --prefix="$PREFIX"
  make -j"$JOBS"
  make install
)

# --- gphoto2 + gphoto2-webapi
rm -rf gphoto2-webapi-src
if [ -n "$GPHOTO2_SRC" ]; then
  GPHOTO2_SRC="$(cd "$GPHOTO2_SRC" && pwd)"
  echo "using local gphoto2 source: $GPHOTO2_SRC"
  mkdir gphoto2-webapi-src
  (cd "$GPHOTO2_SRC" && git ls-files -z --cached --others --exclude-standard | xargs -0 cp --parents -t "$BUILD_DIR/gphoto2-webapi-src")
else
  git clone --depth 1 --branch "$GPHOTO2_REF" "$GPHOTO2_REPO" gphoto2-webapi-src
fi
(
  cd gphoto2-webapi-src
  autoreconf --install --symlink
  PKG_CONFIG_PATH="$PREFIX/lib/pkgconfig" ./configure --prefix="$PREFIX" \
    CFLAGS="-I$PREFIX/include" \
    LDFLAGS="-L$PREFIX/lib -Wl,-rpath,$PREFIX/lib"
  make -j"$JOBS"
  make install
)

# --- web app (static files)
rm -rf gphoto2-webapp-src "$PREFIX/share/gphoto2-webapp"
mkdir -p "$PREFIX/share"
if [ -n "$WEBAPP_SRC" ]; then
  cp -a "$(cd "$WEBAPP_SRC" && pwd)" "$PREFIX/share/gphoto2-webapp"
else
  git clone --depth 1 --branch "$WEBAPP_REF" "$WEBAPP_REPO" gphoto2-webapp-src
  cp -a gphoto2-webapp-src/webapp "$PREFIX/share/gphoto2-webapp"
fi

echo
"$PREFIX/bin/gphoto2" --version | head -1
ls -1 "$PREFIX/bin"
echo "web app: $PREFIX/share/gphoto2-webapp (edit config.js for the API URL)"
