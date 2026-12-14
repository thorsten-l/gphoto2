#!/bin/sh
# Apply the libgphoto2 patches of this directory to an unpacked libgphoto2
# release (used by build-native.sh, linux/package-in-container.sh and the
# Dockerfile):
#
#   apply-libgphoto2-patches.sh <libgphoto2 source directory>
#
# libgphoto2-*.patch are upstream commits that are not in a release yet.
# A patch that is already in the source (a newer release) is skipped.
#
#   libgphoto2-libusb1-close-cleanup.patch
#     upstream 05e369d45f (2026-10-28, issue #1262): gp_libusb1_close returned
#     early when libusb_release_interface failed and never closed the USB
#     device. A camera that answers "busy" after power-on then stays open
#     in the server, every reconnect fails with "claimed by another
#     program" and leaks one more file descriptor (seen with a Canon EOS
#     R100 on libgphoto2 2.5.34).
set -e

PATCH_DIR="$(cd "$(dirname "$0")" && pwd)"
cd "$1"

for p in "$PATCH_DIR"/libgphoto2-*.patch; do
  [ -e "$p" ] || continue
  name="$(basename "$p")"
  if patch -p1 -N -s --dry-run < "$p" >/dev/null 2>&1; then
    patch -p1 -N -s < "$p"
    echo "libgphoto2: applied $name"
  elif patch -p1 -R -s --dry-run < "$p" >/dev/null 2>&1; then
    echo "libgphoto2: $name is already in this source, skipped"
  else
    echo "libgphoto2: $name does not fit this source" >&2
    exit 1
  fi
done
