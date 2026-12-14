#!/bin/bash
# Build a relocatable Linux package of gphoto2-webapi in a Debian container:
# bin/, the shared libraries it needs, the libgphoto2 camera drivers, the
# web app and start scripts. Unpack it anywhere on a Linux system of the same
# architecture (glibc of Debian bookworm or newer) and run ./run-webapi.sh.
#
#   build-scripts/package-linux.sh            # architecture of the Docker host
#   build-scripts/package-linux.sh amd64      # x86_64 (emulated on an arm64 host: slow)
#   build-scripts/package-linux.sh arm64      # aarch64, e.g. Raspberry Pi 4/5 (64 bit OS)
#
# Needs Docker. Sources: this repository and ../gphoto2-webapp/webapp next to
# it (WEBAPP_SRC=<dir> to override). Output: build-scripts/dist/
#   gphoto2-webapi-<version>-linux-<arch>.tar.gz
# Overrides: LIBGPHOTO2_VERSION (default 2.5.34), DEBIAN_IMAGE (default debian:bookworm).
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
REPO_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"
LIBGPHOTO2_VERSION="${LIBGPHOTO2_VERSION:-2.5.34}"
DEBIAN_IMAGE="${DEBIAN_IMAGE:-debian:bookworm}"
WEBAPP_SRC="${WEBAPP_SRC:-$REPO_DIR/../gphoto2-webapp/webapp}"
DIST_DIR="${DIST_DIR:-$SCRIPT_DIR/dist}"

command -v docker >/dev/null || { echo "package-linux.sh: Docker is required" >&2; exit 1; }
[ -d "$WEBAPP_SRC" ] || { echo "package-linux.sh: web app not found: $WEBAPP_SRC (set WEBAPP_SRC)" >&2; exit 1; }

ARCH="${1:-}"
if [ -z "$ARCH" ]; then
  case "$(docker version --format '{{.Server.Arch}}')" in
    amd64|x86_64) ARCH=amd64 ;;
    arm64|aarch64) ARCH=arm64 ;;
    *) echo "package-linux.sh: unknown Docker architecture, give amd64 or arm64" >&2; exit 1 ;;
  esac
fi
case "$ARCH" in amd64|arm64) ;; *) echo "usage: $0 [amd64|arm64]" >&2; exit 1 ;; esac

mkdir -p "$DIST_DIR"
echo "building gphoto2-webapi package for linux/$ARCH in $DEBIAN_IMAGE ..."
docker run --rm --platform "linux/$ARCH" \
  -e LIBGPHOTO2_VERSION="$LIBGPHOTO2_VERSION" -e HOST_UID="$(id -u)" -e HOST_GID="$(id -g)" \
  -v "$REPO_DIR:/src:ro" \
  -v "$(cd "$WEBAPP_SRC" && pwd):/webapp:ro" \
  -v "$DIST_DIR:/dist" \
  "$DEBIAN_IMAGE" bash /src/build-scripts/linux/package-in-container.sh
