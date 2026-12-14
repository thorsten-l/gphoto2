#!/bin/bash
# Runs inside the Debian container of package-linux.sh (do not call directly).
# /src = this repository (read-only), /webapp = the web app, /dist = output.
set -euo pipefail

LIBGPHOTO2_VERSION="${LIBGPHOTO2_VERSION:-2.5.34}"
NAME=gphoto2-webapi
STAGE=/build/stage/$NAME        # becomes the top directory of the archive
JOBS="$(nproc)"

export DEBIAN_FRONTEND=noninteractive
apt-get update -qq
# Only the libraries the package needs: no libgd, libcurl, libxml2,
# readline or cdk (they would add dozens of bundled libraries).
apt-get install -y -qq --no-install-recommends \
  build-essential pkg-config autoconf automake libtool autopoint gettext \
  ca-certificates curl patchelf file \
  libltdl-dev libusb-1.0-0-dev libexif-dev libjpeg-dev libpopt-dev >/dev/null

mkdir -p /build && cd /build

# --- libgphoto2 (release tarball) into the stage directory
curl -fsSL -o libgphoto2.tar.gz \
  "https://github.com/gphoto/libgphoto2/releases/download/v$LIBGPHOTO2_VERSION/libgphoto2-$LIBGPHOTO2_VERSION.tar.gz"
tar xf libgphoto2.tar.gz
sh /src/build-scripts/patches/apply-libgphoto2-patches.sh "libgphoto2-$LIBGPHOTO2_VERSION"
(
  cd "libgphoto2-$LIBGPHOTO2_VERSION"
  ./configure --prefix="$STAGE" --disable-static >/dev/null
  make -j"$JOBS" >/dev/null
  make install >/dev/null
)

# --- gphoto2 + gphoto2-webapi from /src (without build output and .git)
mkdir gphoto2-webapi-src
tar -C /src --exclude=./.git --exclude=./build-scripts/build --exclude=./build-scripts/dist -cf - . \
  | tar -C gphoto2-webapi-src -xf -
(
  cd gphoto2-webapi-src
  autoreconf --install --symlink >/dev/null 2>&1
  PKG_CONFIG_PATH="$STAGE/lib/pkgconfig" ./configure --prefix="$STAGE" \
    --without-cdk --without-aalib --without-readline \
    CFLAGS="-O2 -I$STAGE/include" LDFLAGS="-L$STAGE/lib" >/dev/null
  make -j"$JOBS" >/dev/null
  make install >/dev/null
)
VERSION="$(sed -n 's/^#define WEBAPI_SERVER_VERSION "\(.*\)"/\1/p' gphoto2-webapi-src/gphoto2/server/gphoto2-webapi.h)"

# --- web app
mkdir -p "$STAGE/share"
cp -a /webapp "$STAGE/share/gphoto2-webapp"

# --- udev rules (USB access for normal users), generated from the drivers
CAMLIB_DIR="$STAGE/lib/libgphoto2/$LIBGPHOTO2_VERSION"
IOLIB_DIR="$(ls -d "$STAGE"/lib/libgphoto2_port/*/ | head -1)"; IOLIB_DIR="${IOLIB_DIR%/}"
mkdir -p "$STAGE/udev"
CAMLIBS="$CAMLIB_DIR" IOLIBS="$IOLIB_DIR" LD_LIBRARY_PATH="$STAGE/lib" \
  "$STAGE/lib/libgphoto2/print-camera-list" udev-rules version 175 group plugdev mode 0660 \
  > "$STAGE/udev/60-gphoto2-webapi.rules"

# --- remove what the package does not need
rm -rf "$STAGE/include" "$STAGE/lib/pkgconfig" "$STAGE/share/man" "$STAGE/share/doc" \
       "$STAGE/share/locale" "$STAGE/share/libgphoto2" "$STAGE/share/libgphoto2_port" \
       "$STAGE/lib/udev" "$STAGE/bin/gphoto2-config" "$STAGE/bin/gphoto2-port-config"
find "$STAGE" -name '*.la' -delete
find "$STAGE/lib" -name '*.a' -delete

# --- bundle the shared libraries that are not part of every glibc system
is_system_lib() {
  case "$1" in
    linux-vdso*|linux-gate*|ld-linux*|ld64.so*|libc.so*|libm.so*|libpthread.so*|libdl.so*|librt.so*|libresolv.so*|libgcc_s.so*|libutil.so*) return 0 ;;
  esac
  return 1
}
elf_files() {
  find "$STAGE/bin" "$STAGE/lib" -type f | while read -r f; do
    file -b "$f" | grep -q '^ELF' && echo "$f"
  done
}
while :; do
  added=0
  for f in $(elf_files); do
    while read -r name _ path _; do
      [ -n "${path:-}" ] && [ "$path" != "not" ] || continue
      is_system_lib "$name" && continue
      case "$path" in "$STAGE"/*) continue ;; esac
      if [ ! -e "$STAGE/lib/$name" ]; then
        cp -L "$path" "$STAGE/lib/$name"
        echo "bundled $name"
        added=1
      fi
    done < <(LD_LIBRARY_PATH="$STAGE/lib" ldd "$f" 2>/dev/null | grep '=>' || true)
  done
  [ "$added" = 0 ] && break
done

# --- relative library search paths (rpath)
for f in $(elf_files); do
  case "$f" in
    "$STAGE"/bin/*)                       rp='$ORIGIN/../lib' ;;
    "$STAGE"/lib/libgphoto2/*/*|"$STAGE"/lib/libgphoto2_port/*/*) rp='$ORIGIN/../..' ;;
    "$STAGE"/lib/libgphoto2/print-camera-list) rp='$ORIGIN/..' ;;
    *)                                    rp='$ORIGIN' ;;
  esac
  patchelf --set-rpath "$rp" "$f"
  strip --strip-unneeded "$f" 2>/dev/null || true
done

# --- start scripts
cat > "$STAGE/env.sh" <<'EOF'
# sourced by the start scripts: where libgphoto2 finds its drivers
GPHOTO2_WEBAPI_HOME="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
export CAMLIBS="$(ls -d "$GPHOTO2_WEBAPI_HOME"/lib/libgphoto2/*/ | head -1)"
export IOLIBS="$(ls -d "$GPHOTO2_WEBAPI_HOME"/lib/libgphoto2_port/*/ | head -1)"
export CAMLIBS="${CAMLIBS%/}" IOLIBS="${IOLIBS%/}"
EOF
cat > "$STAGE/run-webapi.sh" <<'EOF'
#!/bin/bash
# Start the gphoto2-webapi server with the web app on port 8866.
#   ./run-webapi.sh [extra gphoto2-webapi options]
#   GPHOTO2_WEBAPI_BIND=127.0.0.1 GPHOTO2_WEBAPI_PORT=8866 ./run-webapi.sh
# On desktops gvfs may claim the camera: stop gvfs-gphoto2-volume-monitor.
. "$(dirname "$0")/env.sh"
PORT="${GPHOTO2_WEBAPI_PORT:-8866}"
BIND="${GPHOTO2_WEBAPI_BIND:-0.0.0.0}"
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
cat > "$STAGE/install-udev-rules.sh" <<'EOF'
#!/bin/bash
# Allow members of the group plugdev to use USB cameras (needs sudo):
#   ./install-udev-rules.sh && sudo usermod -aG plugdev "$USER"   (then log in again)
set -e
sudo install -m 0644 "$(dirname "$0")/udev/60-gphoto2-webapi.rules" /etc/udev/rules.d/
sudo udevadm control --reload-rules
sudo udevadm trigger --subsystem-match=usb
echo "installed /etc/udev/rules.d/60-gphoto2-webapi.rules - reconnect the camera"
EOF
chmod 755 "$STAGE"/*.sh

GLIBC="$(for f in $(elf_files); do objdump -T "$f" 2>/dev/null; done \
  | grep -o 'GLIBC_[0-9.]*' | sort -uV | tail -1)"
ARCH="$(dpkg --print-architecture)"
cat > "$STAGE/README.txt" <<EOF
gphoto2-webapi $VERSION for Linux ($ARCH), libgphoto2 $LIBGPHOTO2_VERSION
Needs glibc ${GLIBC#GLIBC_} or newer (Debian 12 / Ubuntu 22.04 / Raspberry Pi OS bookworm and later).

  ./run-webapi.sh            start the server and the web app: http://<host>:8866/
  ./gphoto2.sh --auto-detect the gphoto2 command line tool
  ./install-udev-rules.sh    once, so a normal user may access USB cameras (sudo)

The directory can be moved anywhere; the start scripts find the libraries and
camera drivers relative to themselves.
EOF

ARCHIVE="/dist/$NAME-$VERSION-linux-$ARCH.tar.gz"
tar -C "$(dirname "$STAGE")" -czf "$ARCHIVE" "$NAME"
chown "$HOST_UID:$HOST_GID" "$ARCHIVE" 2>/dev/null || true
echo
echo "bundled libraries: $(ls "$STAGE/lib" | grep -c '\.so')"
echo "needs ${GLIBC:-glibc ?}"
ls -l "$ARCHIVE"
