# Build scripts

Scripts that build `gphoto2` and `gphoto2-webapi` from this repository and
install them together with the web app
([gphoto2-webapp](https://github.com/thorsten-l/gphoto2-webapp)).

| Script | Platform | Result |
|---|---|---|
| `build-native.sh` | Debian / Ubuntu | builds libgphoto2 (release tarball) and this repository into `/opt/gphoto2` (apt dependencies, needs sudo) |
| `build-macos.sh` | macOS (Apple Silicon, Intel) | builds this repository on top of Homebrew's libgphoto2 into `~/.local/gphoto2` (no sudo) |
| `macos/run-webapi.sh` | macOS | stops `ptpcamerad`, starts the server on port 8866 with the web app |
| `macos/launchagent.sh` | macOS | `install` / `uninstall` / `status` of a LaunchAgent that starts the server at login and restarts it |
| `package-linux.sh [amd64\|arm64]` | any Docker host | relocatable Linux package, built in a Debian bookworm container: `dist/gphoto2-webapi-<version>-linux-<arch>.tar.gz` |
| `package-macos.sh` | macOS (Apple Silicon) | relocatable macOS package from Homebrew's libgphoto2: `dist/gphoto2-webapi-<version>-macos-<arch>.tar.gz` |
| `package-macos-source.sh` | macOS (Intel, Apple Silicon) | the same without Homebrew: all libraries built from release tarballs, libgphoto2 patched, runs on macOS 12 and newer |

```sh
build-scripts/build-native.sh        # Linux
build-scripts/build-macos.sh         # macOS
build-scripts/macos/run-webapi.sh    # macOS: start the server by hand
build-scripts/macos/launchagent.sh install
```

## Sources

- gphoto2 / gphoto2-webapi: this checkout (also uncommitted changes).
  `GPHOTO2_SRC=` (empty) clones `GPHOTO2_REPO` / `GPHOTO2_REF` instead.
- Web app: `../gphoto2-webapp/webapp` next to this repository if it
  exists, else a clone of `WEBAPP_REPO` / `WEBAPP_REF`. `WEBAPP_SRC=<dir>`
  sets the directory.

Build files go to `build-scripts/build/` (ignored by git).

## libgphoto2 patches

The Linux builds (`build-native.sh`, `package-linux.sh` and the Dockerfile of
the workspace) apply `patches/libgphoto2-*.patch` to the libgphoto2 release
with `patches/apply-libgphoto2-patches.sh`. These are upstream commits that
are not in a release yet; a patch that is already in the source is skipped.

| Patch | Upstream | Fixes |
|---|---|---|
| `libgphoto2-libusb1-close-cleanup.patch` | `05e369d45f` (issue #1262) | the USB device was never closed when releasing its interface failed: a reconnect then failed with "claimed by another program" and leaked a file descriptor every 3 s |
| `libgphoto2-camera-init-use-count.patch` | own patch, not upstream yet | `gp_camera_init()` dropped the use count below 0 when the USB device was missing: every later call then answered "camera busy" (-110) and the port was never closed |

`package-macos-source.sh` applies them too; `build-macos.sh` and
`package-macos.sh` use Homebrew's libgphoto2 without these patches.

## Options (environment)

| Variable | Default | Meaning |
|---|---|---|
| `PREFIX` | `/opt/gphoto2` (Linux), `~/.local/gphoto2` (macOS) | install directory |
| `SKIP_DEPS` | unset | `1`: do not install the apt / brew packages |
| `LIBGPHOTO2_VERSION` | `2.5.34` | Linux only: libgphoto2 release to build |
| `BUILD_DIR` | `build-scripts/build/<linux\|macos>` | build directory |

`run-webapi.sh` also reads `GPHOTO2_WEBAPI_PORT` (8866) and
`GPHOTO2_WEBAPI_BIND` (`0.0.0.0`; `127.0.0.1` for local use only).
Extra arguments are passed to `gphoto2-webapi`, e.g. `--auth-enabled`.

## Packages (unpack and run, no build on the target)

`package-linux.sh` and `package-macos.sh` build a directory that runs from
wherever it is unpacked, on another computer of the same architecture,
without libgphoto2 or Homebrew installed there:

```
gphoto2-webapi/
├── bin/                       gphoto2-webapi, gphoto2
├── lib/                       libgphoto2, libgphoto2_port, libusb, libexif, popt, jpeg, ...
├── lib/libgphoto2/<ver>/      camera drivers (camlibs)
├── lib/libgphoto2_port/<ver>/ port drivers (iolibs)
├── share/gphoto2-webapp/      the web app
├── run-webapi.sh              start the server and the web app (port 8866)
├── gphoto2.sh                 the gphoto2 command line tool
├── udev/, install-udev-rules.sh   Linux only: USB access for normal users
└── README.txt                 version, minimum glibc / macOS version
```

How it works:
- The programs find their libraries relative to themselves: rpath
  `$ORIGIN/../lib` set with `patchelf` on Linux; `@rpath` load paths and
  `@executable_path/../lib` set with `install_name_tool` on macOS
  (`macos/bundle-dylibs.py`, which also signs the changed files ad hoc).
- The start scripts set `CAMLIBS` and `IOLIBS`, the environment variables
  that tell libgphoto2 where its drivers are.

Notes:
- **Not fully static:** libgphoto2 loads its camera and port drivers at run
  time, so they are shipped as files next to it.
- **Linux:**
  - Built on Debian bookworm, so the package needs glibc 2.34 or newer
    (Debian 12, Ubuntu 22.04, Raspberry Pi OS bookworm and later).
  - Without libxml2 and libcurl, so the `docupen` and `lumix` (Panasonic
    over Wi-Fi) drivers are missing.
  - `package-linux.sh arm64` builds for a Raspberry Pi 4/5 with a 64 bit OS.
  - A normal user needs the udev rules for USB access: run
    `./install-udev-rules.sh` once, and be a member of the group `plugdev`.
  - On an arm64 Docker host, `amd64` runs emulated and is slow: better build
    it on an x86_64 host.
- **macOS with Homebrew (`package-macos.sh`):** the package runs on the
  macOS version of the Homebrew bottles it was built from and newer
  (`README.txt` names it; 26.0 when built on macOS 26). Homebrew supports
  only Apple Silicon.
- **macOS from source (`package-macos-source.sh`):**
  - Needs only Xcode or the Command Line Tools, no Homebrew and no sudo. It
    downloads and builds pkgconf (build tool), libtool's libltdl, libusb,
    popt, libexif, IJG libjpeg and libgphoto2 with the patches below, into
    `build/macos-source/`.
  - `MACOSX_DEPLOYMENT_TARGET` (default `12.0`) sets the oldest macOS the
    package runs on.
  - Without gettext (English messages), libgd and readline; libxml2 and
    libcurl come from macOS.
  - The repository needs a generated `./configure`. Without autoconf and
    automake on the build Mac, run `autoreconf -fi` on another Mac and copy
    the tree over.
  - Built and tested for Intel on macOS 15 (`x86_64`, runs on a Mac without
    Homebrew or Command Line Tools).
- **macOS (both):**
  - A package downloaded with a browser is blocked by Gatekeeper until
    `xattr -dr com.apple.quarantine gphoto2-webapi` (the programs are signed
    ad hoc, not notarized).
- **Config file:** the server writes its options, including `--html-root`,
  to `~/.gphoto/webapi.config` on every start. `run-webapi.sh` always passes
  them, but a plain `gphoto2-webapi --server` afterwards uses the paths of
  the last start.

Output goes to `build-scripts/dist/` (ignored by git).

## macOS notes

- `ptpcamerad` (Image Capture, Photos) claims a PTP camera when it is
  plugged in ("Could not claim the USB device"). `run-webapi.sh` stops it;
  in Image Capture set "Connecting this camera opens: No application".
- The LaunchAgent logs to `~/Library/Logs/gphoto2-webapi.log`.
- Docker Desktop cannot pass USB devices to containers, so a camera works
  only with the native build.
