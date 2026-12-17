# Changelog - gphoto2-webapi server

All notable changes of the `gphoto2-webapi` REST server
(`WEBAPI_SERVER_VERSION` in `gphoto2/server/gphoto2-webapi.h`).
The API documentation is in [README_WEBAPI_SERVER.md](README_WEBAPI_SERVER.md).

## 1.3.2 - 2026-12-17

### Added

- **`/api/server/info`**: host name, operating system and kernel, CPU
  (architecture, model, cores), memory and swap of the host the server runs
  on (`host.c`; Linux from `/proc`, macOS from `sysctl`/Mach). Shown on the
  new server page of the web app.

- **Fast series (burst):** `sequence/start?burst=1[&download=1]` takes an
  image every `interval` (start to start, 0 = as fast as the camera can)
  without waiting for its files; the files are collected between the
  images and, with `download=1`, saved on the server in the background.
  `sequence/status` lists them in `files` (`downloaded`, `local_file`,
  `pending_downloads`), phase `collect` after the last image. Canon EOS
  bodies are released with the remote release without autofocus, because
  libgphoto2's trigger discards file events not read yet (with capture
  target "Internal RAM" the camera then stays busy). EOS 550D (RAW + L):
  about 1 s per image instead of about 3 s.

- **Shutter control and `capture-bulb` for cameras without the Canon EOS
  remote release** (tested with a Panasonic DC-GH5): `set_remote_release()`
  falls back to the `bulb` toggle when `eosremoterelease` does not exist.
  Full press and bulb set it on, release sets it off; the shutter opens at
  once, so `capture-bulb` times the exposure from the press
  (`shutter_open_delay_ms` 0, no release slack). Half press answers
  `GP_ERROR_NOT_SUPPORTED` (-6). The test suite skips the half press test
  then, and `config/get-multi` no longer needs the Canon-only
  `autoexposuremode`.

- **Reconnect a camera that stays busy.** A camera that answers "camera
  busy" (-110) to 3 API calls in a row over at least 5 s is reconnected
  (`camera_note_result()` and `camera_check()` in `camera.c`). Seen with a
  Canon EOS R100 connected while it was still starting up. Busy results
  caused by the server itself (job, sequence, pressed shutter) do not count.

- `/api/camera/status` reports `server_time`, `server_utc_offset` and
  `clock_read_at` (when the
  camera last reported its date/time: connect, or `config/set` of a
  `datetime` setting), so a client can estimate the camera's current time
  (Canon EOS cameras do not report their clock continuously).

- **`/api/camera/reconnect`**: close and open the camera connection, so a
  Canon EOS camera reports its properties afresh (e.g. the date/time after
  daylight saving time was switched in the camera menu - libgphoto2 keeps
  returning the value of the last report).

- **Write block list for camera models** (`write_blocked` in `camera.c`):
  `config/set` and `config/set-index` refuse settings that hang a camera
  model with `-6` (not supported) without touching the camera;
  `/api/camera/status` lists them in `write_blocked`. First entry: Canon EOS
  R100 (firmware 1.0.2 and 1.3.0) - writing `artist` gets no response to
  EOS_SetDevicePropValueEx (0x9110), fails with PTP error 0x02ff and hangs
  the camera until its battery is removed (also plain ASCII text);
  `ownername` and `copyright` are blocked as well.

### Fixed

- **Camera "busy" forever after it was missing once.** When the server
  started while the last used camera (`~/.gphoto/settings`) was switched
  off, every call answered `-110` after the camera came back, and the
  reconnects failed with "claimed by another program" and leaked file
  descriptors. Cause: libgphoto2 2.5.34 drops its use count below 0 when
  `gp_camera_init()` does not find the USB device. The server now takes a new
  camera object whenever the camera is closed (`camera_close()`,
  `camera_renew()`), and the patched libgphoto2 builds get
  `libgphoto2-camera-init-use-count.patch`. Calls without a camera now
  answer `-105` (no camera) instead of `-110`.

- `file/list`: invalid JSON (missing comma) for a folder that has both
  subfolders and files, e.g. the root folder of a Canon EOS camera with
  captures in "Internal RAM".
- `capture-image-download`: a file that already exists in the server's
  working directory made the server ask "Overwrite? [y|n]" on stdin (the
  CLI prompt), which failed; the capture was lost and the response was
  invalid JSON. The new file is now saved as `name-1.ext`, `name-2.ext`, ...
  (`--force-overwrite` still overwrites). An error after the start of an
  image element now closes the element, so the JSON stays valid.
- `config/get` of a TEXT setting: the value is JSON-escaped (a `"` or `\`
  in e.g. the artist name broke the JSON).
- `config/set?v=` accepts an empty value, so a text setting (owner, artist,
  copyright) can be cleared.

### Build

- **Relocatable packages:** `build-scripts/package-linux.sh [amd64|arm64]`
  (built in a Debian bookworm container, glibc 2.34 or newer) and
  `build-scripts/package-macos.sh` (from Homebrew's libgphoto2) build a
  `tar.gz` that runs from wherever it is unpacked: the libraries, the
  libgphoto2 camera and port drivers, the web app, start scripts that set
  `CAMLIBS`/`IOLIBS`, and on Linux udev rules for USB access.

- `build-scripts/package-macos-source.sh`: the macOS package without
  Homebrew, for Intel Macs (Homebrew supports only Apple Silicon) and older
  macOS versions. Builds pkgconf, libltdl, libusb, popt, libexif, IJG libjpeg
  and the patched libgphoto2 from release tarballs; runs on macOS 12 and
  newer (`MACOSX_DEPLOYMENT_TARGET`). The common last step of both macOS
  package scripts is `build-scripts/macos/finish-package.sh`.

- **libgphoto2 patch in the Linux builds** (`build-native.sh`,
  `package-linux.sh`, the Dockerfile): upstream commit `05e369d45f`
  (issue #1262, not in a release yet), applied by
  `build-scripts/patches/apply-libgphoto2-patches.sh`. libgphoto2 2.5.34
  never closed the USB device when releasing its interface failed: a Canon
  EOS R100 that answered busy after power-on stayed open in the server, every
  reconnect failed with "USB device claimed by another program" and leaked one
  more file descriptor every 3 s. `package-macos-source.sh` applies it as
  well; the Homebrew based macOS builds use the unpatched libgphoto2.

- Second libgphoto2 patch, `libgphoto2-camera-init-use-count.patch` (not
  reported upstream yet): when `gp_camera_init()` fails because the USB
  device is missing, libgphoto2 2.5.34 drops the use count of the caller,
  so `camera->pc->used` wraps around to 255. Every later call then answers
  "camera busy" at once, and `gp_camera_exit()` never closes the port.
  Applied in the same builds as the first patch.

### Documentation

- `SECURITY_AUDIT.md`: findings of a security audit of the server and the
  web app (open by default to the network and to foreign web pages, GET for
  actions that change data, no TLS, unescaped camera strings in the web app)
  with recommendations.

## 1.3.1 - 2026-12-13

### Added

- **macOS.** Build instructions for macOS with Homebrew's libgphoto2
  (README, "macOS"), and a `build-macos` job in the C/C++ CI with a smoke
  test against the "Directory Browse" camera.
- **`build-scripts/`**: `build-native.sh` (Debian/Ubuntu, into
  `/opt/gphoto2`), `build-macos.sh` (Homebrew, into `~/.local/gphoto2`),
  `macos/run-webapi.sh` and `macos/launchagent.sh` (LaunchAgent). They build
  this checkout and the web app next to it.
- The server logs a hint when another program holds the camera
  (`ptpcamerad` on macOS, the gvfs monitor on Linux).

### Fixed

- **Crash when serving the web app** (`--html-root`, since 1.0.0): the
  keep-alive fix in `fn()` cleared `pfn_data` also while mongoose was
  sending a file (`mg_http_serve_dir`), which then read a NULL file handle.
  `fn()` now leaves `pfn_data` alone when the protocol handler changed.
- Driver timeout threads: the thread id was truncated to `unsigned int`
  (`pthread_t` is a pointer on macOS, 64 bits wide on Linux); they are now
  kept in a table. On macOS this was a compile error.

## 1.3.0 - 2026-12-12

### Changed

- **Source layout.** The server sources moved to `gphoto2/server/` and
  are split into modules: `webapi-main.c`, `files.c`, `capture.c`,
  `shutter.c`, `jobs.c`, `sequence.c` (camera side), `server.c`,
  `router.c`, `http.c`, `auth.c`, `camera.c`, `stream.c`, `webcfg.c` and
  `api-server.c`, `api-capture.c`, `api-preview.c`, `api-config.c`,
  `api-file.c` (HTTP side); mongoose is in `gphoto2/server/mongoose/`.
  No change of the API or of the behaviour.
- New header `webapi-common.h` (includes and helper macros of all modules);
  the internal interfaces are declared in `gphoto2-webapi.h` (camera
  side) and `server.h` (HTTP side).
- `make update-mongoose` copies to `gphoto2/server/mongoose/`,
  `MONGOOSE_RELEASE` is 7.24.

## 1.2.0 - 2026-12-12

### Added

- **Authentication with session token.** With `--auth-enabled` every
  `/api/...` call needs HTTP Basic auth or the session token of the new
  `/api/auth/token` (as `Authorization: Bearer <token>` or `?token=<token>`
  for `<img src>` and links). The token is random and valid until the
  server stops. Credentials are compared in constant time.
- `--auth-disabled` switches authentication off again (the setting is kept
  in `~/.gphoto/webapi.config`).
- CORS preflight: `OPTIONS` requests are answered with `204` and allow the
  `Authorization` header, so a web app from another origin can log in.
- **Camera reconnect.** The server starts without a camera and connects one
  as soon as it appears. While idle it checks the camera every 3 seconds;
  a camera that was switched off or unplugged is searched again by auto
  detection (the USB device number changes). New `/api/camera/status`.
- **Server side image sequences**: `/api/sequence/start?count=&interval=[&bulb=]`,
  `/api/sequence/status`, `/api/sequence/stop`. A sequence keeps running
  when the client disconnects; each image is a trigger capture or a bulb
  exposure; "camera busy" after an image is retried.
- `/api/capture-movie?fps=<1..60>`: frames per second per stream (less
  bandwidth over WLAN).
- `/api/config/get-multi?paths=a,b,c`: several config values in one request.

### Changed

- `config/get`, `config/set-index` and `config/set` with a full path
  (`/main/imgsettings/iso`) use libgphoto2's single config call: ~10 ms
  instead of 30-200 ms for reading the whole config tree.
- Capture responses with an error carry `error_message` (the libgphoto2
  error text) next to `return_code`.
- The server prints a warning at startup when authentication is disabled.
- The 401 response carries the CORS header and a JSON body.

### Fixed

- `capture-image` errors produced invalid JSON
  (`"images":["error_message": ...,]`).
- Number parameters with a fraction (`interval=1.5`) were read with the
  server locale (German: decimal comma) and lost the fraction.
- The three `const` compiler warnings in `gphoto2-webapi.c`.

## 1.1.0 - 2026-12-12

### Added

- **Jobs** for long captures: `trigger-capture`, `capture-bulb` and
  `shutter/release` after a full press run step by step in the server main
  loop. The server answers other requests while a job waits for the
  camera; other captures get HTTP 409 / `return_code -110` (camera busy).
- `shutter/full-press?max_seconds=`: automatic release (default 3600 s) and
  release when the server stops.
- SIGTERM/SIGINT stop the server cleanly (finish a job, release the
  shutter, close the camera); a second signal kills at once.
- Test suite `tests/server/test_webapi.py` (Python 3, standard library).

### Fixed

- Memory leak of the whole file in `file/get` and `file/download`.
- `file/delete` sent two responses (keep-alive desynchronisation).
- `file/list/` (root folder) and short `file/*` paths got no response.
- One byte buffer overflow in `file/list`.
- Stale camera events made a capture report files of earlier actions.
- `capture-image` waited 3 s (now at most 1 s) for further files.
- `show-preview` freed the data of a libgphoto2 file object.
- `capture-movie` streams are closed after ~5 s without frames.
- The server exits with an error if it can not listen (address in use).
- The timeout thread no longer busy-waits.

### Build

- CI: aalib code is excluded from `gphoto2-webapi` (link error
  `undefined reference to gp_cmd_capture_preview` with `libaa1-dev`).
- The Checkmarx workflow of the upstream project was removed (it needs
  secrets of the upstream project).

## 1.0.2 - 2026-12-11

### Added

- `/api/preview/stop`: closes all `capture-movie` streams and ends the live
  view (mirror down).

### Fixed

- `capture-movie` showed only a still image after the first stream: the
  stream thread kept a pointer to a closed connection. The frames are now
  sent from the main loop to all open streams; several streams at the same
  time get the same frames.
- The multipart boundary of `capture-movie` did not match its header.

## 1.0.0 - 2026-12-11

### Added

- `capture-bulb?seconds=`: long exposures (Canon EOS remote release). The
  exposure time is counted from the opening of the shutter, so focusing
  does not shorten it; the response reports the measured time.
- Manual shutter control: `shutter/half-press` (repeatable),
  `shutter/full-press` (alias `shutter/press`), `shutter/release`,
  `shutter/state`.

### Fixed

- Keep-alive connections hung after responses written by hand
  (`file/get`, `show-preview`, 401) since mongoose 7.14; browsers blocked
  after "show image".
- `config/set-index` and `config/set` without `?i=` / `?v=` crashed the
  server.

## 0.0.16 - 2026-12-11

### Changed

- `trigger-capture` waits for the new files and returns them in `images`
  (optional `?timeout=`), like `capture-image`.

## 0.0.15 - 2026-12-11

### Changed

- Based on gphoto2 2.5.32.1 (merge of upstream master), built and tested
  with libgphoto2 2.5.34.
- mongoose updated from 7.7 to 7.24 (API changes adapted).
- Author line: 2022-2026, Thorsten Ludewig.

## 0.0.14 and earlier - 2022

First versions of the server: gphoto2 2.5.28 with an embedded mongoose 7.7
HTTP server; capture, preview, config, file and EXIF calls, HTTP Basic
authentication, static web root.
