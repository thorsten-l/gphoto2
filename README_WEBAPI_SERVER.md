# GPhoto2 WEBAPI Server

I need to control my camera via a small embedded controller so i decided to implement this little server direct into the wonderful gphoto2 application. 

2022-2026, Thorsten Ludewig (t.ludewig@gmail.com)

`gphoto2-webapi` is the gphoto2 command line tool plus an embedded
[mongoose](https://github.com/cesanta/mongoose) HTTP server. It is built
together with `gphoto2` from this repository.

Current versions: WebAPI server 1.3.1, gphoto2 2.5.32.1, mongoose 7.24
(bundled in `gphoto2/server/mongoose`), tested with libgphoto2 2.5.34 and a
Canon EOS 550D on Linux (Ubuntu, x86_64) and macOS (Apple Silicon).

A browser front end is available as
[gphoto2-webapp](https://github.com/thorsten-l/gphoto2-webapp).

Changes: [CHANGELOG_WEBAPI_SERVER.md](CHANGELOG_WEBAPI_SERVER.md).
How the server works inside: [DEVELOPMENT_WEBAPI_SERVER.md](DEVELOPMENT_WEBAPI_SERVER.md).
Tests: [tests/server](tests/server/README.md).

## Build

Requires libgphoto2 >= 2.5.17 (with development files) and popt.

```sh
autoreconf --install --symlink
./configure --prefix=/opt/gphoto2 PKG_CONFIG_PATH=/opt/gphoto2/lib/pkgconfig
make
make install
```

This installs `gphoto2` and `gphoto2-webapi` to `/opt/gphoto2/bin`.

`build-scripts/build-native.sh` builds libgphoto2 and this repository on
Debian/Ubuntu in one go (see [build-scripts/README.md](build-scripts/README.md)).

The server sources are in `gphoto2/server/` (one module per topic, see
[DEVELOPMENT_WEBAPI_SERVER.md](DEVELOPMENT_WEBAPI_SERVER.md)).

### macOS (Apple Silicon and Intel)

`build-scripts/build-macos.sh` does all of this (see
[build-scripts/README.md](build-scripts/README.md)); the steps by hand:

Homebrew provides libgphoto2 and the other libraries. No sudo is needed,
the example installs to `~/.local/gphoto2`:

```sh
brew install libgphoto2 popt libexif jpeg-turbo readline gettext \
             autoconf automake libtool pkgconf

BREW=$(brew --prefix)
export PATH="$BREW/opt/gettext/bin:$PATH"
export PKG_CONFIG_PATH="$BREW/lib/pkgconfig:$BREW/opt/readline/lib/pkgconfig"
export CPPFLAGS="-I$BREW/include -I$BREW/opt/readline/include"
export LDFLAGS="-L$BREW/lib -L$BREW/opt/readline/lib"

autoreconf --install --symlink
./configure --prefix=$HOME/.local/gphoto2 --without-cdk --without-aalib
make -j$(sysctl -n hw.ncpu)
make install
```

When a PTP camera is plugged in, macOS starts `ptpcamerad` (Image Capture,
Photos), which claims the camera ("Could not claim the USB device"; the
server logs a hint). Stop it before you start the server, and set
"Connecting this camera opens: No application" for the camera in Image
Capture:

```sh
killall -9 ptpcamerad
~/.local/gphoto2/bin/gphoto2-webapi --keep --server-url=http://0.0.0.0:8866 --server
```

`ptpcamerad` comes back when Image Capture or Photos is opened. Stop it
again; the server connects the camera by itself as soon as it is free.
macOS asks once whether the server may accept incoming connections.

## Run server

`gphoto2-webapi --server` default port 8866

binding to a different port 

`gphoto2-webapi --server-url=http://0.0.0.0:9999 --server`

binding to a specific ip and or port

`gphoto2-webapi --server-url=http://127.0.0.1:8866 --server`

keep the images on the camera after capturing

`gphoto2-webapi --keep --server`

### options

| option | description |
|---|---|
| `--server` | start the server. **Must be the last option**: `--server-url`, `--auth-*` and `--html-root` after it are not applied |
| `--server-url=URL` | listen address, default `http://0.0.0.0:8866` |
| `--keep` / `--keep-raw` / `--no-keep` | keep images (or only RAW images) on the camera after downloading them, or delete them |
| `--auth-enabled` | require authentication for all `/api/...` calls (see [authentication](#authentication)) |
| `--auth-disabled` | no authentication (default) |
| `--auth-user=USER` | user name for basic authentication |
| `--auth-password=PASSWORD` | password for basic authentication |
| `--html-root=DIR` | serve static files (e.g. the gphoto2-webapp) from `DIR` for all non-API paths |

All other gphoto2 options (e.g. `--camera`, `--port`, `--debug`) work as usual.

### config file

The server settings (`server_url`, `auth_enabled`, `auth_user`,
`auth_password`, `html_root`) are read from `$HOME/.gphoto/webapi.config` on
startup and written back when the server starts, so options given once on the
command line are kept for the next start. The password is stored base64
encoded (not encrypted).

```
server_url=http://0.0.0.0:8866
auth_enabled=false
auth_user=
auth_password=
html_root=
```

### notes

- The server starts without a camera and connects one as soon as it is
  plugged in or switched on. While idle it checks the camera every
  3 seconds; a camera that was switched off or unplugged is searched again
  (`/api/camera/status`, log lines `camera: lost ...` / `camera: connected ...`).
  (Before 1.2.0 the server exited without a camera.)
- A camera that keeps answering "camera busy" (`-110`, 3 requests in a row
  over at least 5 seconds, not caused by a running capture) is reconnected
  (log `camera: busy for ... reconnecting`).
- On Linux desktops the gvfs camera monitor (`gvfs-gphoto2-volume-monitor`)
  claims the camera. Stop and mask it, otherwise the server cannot access
  the camera ("Could not claim the USB device"). On macOS the same is done
  by `ptpcamerad` (see "macOS" above).
- Stop the server with SIGTERM/SIGINT (`kill`, Ctrl-C) or
  `/api/server/shutdown`: it finishes a running capture, releases a pressed
  shutter and closes the camera. A second signal terminates it at once.
  (Before 1.1.0 the server ignored SIGTERM.)
- The server runs in one thread. Long running captures (`trigger-capture`,
  `capture-bulb`, `shutter/release` after a full press) run as a *job* in
  the main loop: while the job waits for the camera, the server answers
  other requests (`shutter/state`, `config`, `file`, ...); the response of
  the job comes when it is done. Only one job at a time: other captures get
  HTTP 409 with `return_code: -110` (camera busy), also while the shutter is
  fully pressed. Short actions (`capture-image`, `file/get`, `config`) still
  block the server while they run.
- Before a capture the server drops camera events left over from earlier
  actions (e.g. a photo taken at the camera body), so a capture reports only
  its own files.
- All responses carry `Access-Control-Allow-Origin: *`, so a web app from a
  different origin can use the API. `OPTIONS` requests (CORS preflight)
  are answered with `204` and allow the `Authorization` header.
- Numbers in query parameters use a decimal point (`interval=1.5`), also
  when the server runs with a German locale.

### authentication

Without `--auth-enabled` everybody who can reach the server can take
photos, delete files and stop the server (it prints a warning at start).
With `--auth-enabled` every `/api/...` call needs one of:

- HTTP Basic authentication with `--auth-user` / `--auth-password`
  (`curl -u user:password ...`),
- the session token of `/api/auth/token` as header
  `Authorization: Bearer <token>`,
- the session token as query parameter `?token=<token>` - for
  `<img src>` (e.g. the `capture-movie` stream) and links, which can not
  send a header.

The token is random and valid until the server stops. Wrong or missing
credentials get HTTP 401 (with CORS header, JSON body
`{ error_message: "authentication required", return_code: -1 }`).
Static files of `--html-root` need no authentication.

```sh
gphoto2-webapi --keep --auth-enabled --auth-user=camera --auth-password='secret' --server
# later starts read the settings from ~/.gphoto/webapi.config:
gphoto2-webapi --keep --server
# switch it off again:
gphoto2-webapi --keep --auth-disabled --server
```

- `http://<server ip>:8866/api/auth/token`

  `{ auth_enabled: true, token: "3f9c...", return_code: 0 }`; without
  `--auth-enabled`: `{ auth_enabled: false, token: "", return_code: 0 }`.

## API Calls - all HTTP GET

Nearly all responses are [JSON](https://json.org) formated. `return_code` is
a gphoto2 result code, `0` means OK, a negative value is an error
(e.g. `-1` generic error, `-2` bad parameters, `-10` timeout,
`-105` unknown camera model / no camera, `-108` file not found).

### general

- `http://<server ip>:8866/` 

  version information (if no `--html-root` is set)

- `http://<server ip>:8866/api/version` 

  version information

  ```jsonc
  {
    result: [
      { name: "webapi_server", version: "1.3.1" },
      { name: "gphoto2", version: "2.5.32.1", libs: "gcc, popt(m), exif, cdk, no aa, jpeg, readline, mongoose" },
      { name: "libgphoto2", version: "2.5.34", libs: "standard camlibs, gcc, no ltdl, EXIF" },
      { name: "libgphoto2_port", version: "0.12.2", libs: "iolibs: disk ptpip serial usb1 usbdiskdirect usbscsi, ..." },
      { name: "mongoose", version: "7.24", libs: "webserver lib" }
    ]
  }
  ```

- `http://<server ip>:8866/api/auto-detect` 

  show detected camera info
  ```jsonc
  {
    result: [
              {
                model: "Canon EOS 550D",
                port: "usb:003,005"
              }
            ],
    return_code: 0
  }
  ```

- `http://<server ip>:8866/api/camera/reconnect`

  closes and opens the camera connection; the answer is the same as
  `camera/status`. Canon EOS cameras report most properties (date/time,
  time zone, daylight saving time) only when they are connected, so a change
  in the camera menu is seen only after a reconnect. Closes running
  `capture-movie` streams; HTTP 409 (`-110`) while a capture job, a sequence
  or a pressed shutter is active.

- `http://<server ip>:8866/api/camera/status`

  connection state of the camera (see notes)
  ```jsonc
  { connected: true, model: "Canon EOS 550D", port: "usb:003,002",
    server_time: 1797161010,    // seconds since 1970, server clock
    server_utc_offset: 3600,    // server's local time zone, seconds east of UTC
    clock_read_at: 1797161006,  // when the camera last reported its date/time
    write_blocked: [],          // settings config/set refuses for this model (they hang it)
    return_code: 0 }
  ```

  Canon EOS cameras report their date/time (`/main/settings/datetime`) only
  when they are connected or the time is set; `config/get` returns that
  value until then. The camera's current time is about
  `datetime + (server_time - clock_read_at)`. libgphoto2 converts the
  camera's local `datetime` with the server's time zone
  (`server_utc_offset`); newer EOS cameras also report `datetimeutc`, so the
  camera's own UTC offset (time zone + daylight saving time) is
  `datetime + server_utc_offset - datetimeutc`. Set the camera clock with
  `/api/config/set/main/settings/datetime?v=<seconds since 1970>` (or `?v=now`
  for the server's time).

### capture

All capture calls return the new files in the same `images` format, see
`capture-image`. Where the camera stores the images depends on the camera
config `/main/settings/capturetarget` (internal RAM or memory card).
On an error the response has an `error_message` (libgphoto2 error text)
next to `return_code`.

- `http://<server ip>:8866/api/capture-image`

  capture an image and wait until it is stored on the camera

  response

  ```jsonc
  {
    images: [
      {
        info: {
          name: "IMG_0322.CR2",
          folder: "/store_00020001/DCIM/100CANON",
          path: "/store_00020001/DCIM/100CANON/IMG_0322.CR2",
          mtime: 1655724028,
          size: 21937775,
          type: "image/x-canon-cr2"
        },
        download: false
      },
      {
        info: {
          name: "IMG_0322.JPG",
          folder: "/store_00020001/DCIM/100CANON",
          path: "/store_00020001/DCIM/100CANON/IMG_0322.JPG",
          mtime: 1655724026,
          size: 4038986,
          height: 3456,
          width: 5184,
          type: "image/jpeg"
        },
        download: false
      }
    ],
    return_code: 0
  }
  ```

- `http://<server ip>:8866/api/capture-image-download` 

  capture an image and download it to the current directory of the server

  response
  
  ```jsonc
  {
    images: [
      {
        info: {
          name: "IMG_0321.CR2",
          folder: "/store_00020001/DCIM/100CANON",
          path: "/store_00020001/DCIM/100CANON/IMG_0321.CR2",
          mtime: 1655723756,
          size: 21888193,
          type: "image/x-canon-cr2"
        },
        download: true,
        local_folder: "/home/user/Projects/gphoto2",
        keeping_file_on_camera: true
      },
      {
        info: {
          name: "IMG_0321.JPG",
          folder: "/store_00020001/DCIM/100CANON",
          path: "/store_00020001/DCIM/100CANON/IMG_0321.JPG",
          mtime: 1655723756,
          size: 4113431,
          height: 3456,
          width: 5184,
          type: "image/jpeg"
        },
        download: true,
        local_folder: "/home/user/Projects/gphoto2",
        keeping_file_on_camera: true
      }
    ],
    return_code: 0
  }
  ```

- `http://<server ip>:8866/api/trigger-capture` 

  trigger capture image and wait for the new files (RAW+JPEG). Returns as soon
  as no further file arrived for 1 second, at the latest after `timeout` ms
  (optional, default 10000, max 60000), e.g. `/api/trigger-capture?timeout=5000`.
  The response has the same `images` format as `capture-image`.
  Runs as a job (see notes): HTTP 409 / `return_code: -110` while another
  capture runs or the shutter is fully pressed.

- `http://<server ip>:8866/api/capture-bulb?seconds=30`

  long exposure (bulb), 1..240 seconds. The camera has to be in mode M with
  shutter speed "Bulb" (otherwise HTTP 409). Uses the Canon EOS remote release
  (press with AF, hold, release). The exposure time is counted from the
  opening of the shutter (camera event `BulbExposureTime 0`), so the time
  for focusing is not part of the exposure. Then it waits for the new files
  like `trigger-capture` (with long exposure noise reduction this takes about
  as long again). Runs as a job: the server answers other requests during
  the exposure, except in its last 1.5 seconds (a request handled then would
  delay the release).

  response

  ```jsonc
  {
    images: [ /* like capture-image */ ],
    seconds: 10,                  // requested
    shutter_open_delay_ms: 65,    // press -> shutter open (focusing)
    exposure_ms: 10066,           // measured shutter open -> release
    return_code: 0
  }
  ```

  errors: HTTP 400 for invalid `seconds`, HTTP 409 if the shutter speed is not
  "Bulb" or the camera is busy (another capture, shutter fully pressed), `return_code: -10` with `error_message` if the shutter did not open
  within 15 seconds (autofocus failed?).

  Note: for bulb shots the EOS 550D writes full seconds (rounded down) as
  EXIF exposure time.

Manual shutter control like the shutter button (Canon EOS remote release):

- `http://<server ip>:8866/api/shutter/half-press`

  press the shutter half (autofocus and metering) and keep it pressed.
  Can be repeated: the camera focuses again (half release + half press).
  Not possible while the shutter is fully pressed (`return_code: -110`,
  camera busy). Response `{ return_code: 0 }`.

- `http://<server ip>:8866/api/shutter/full-press`

  press the shutter fully (with AF, or with the focus of a preceding
  half press) and keep it pressed, e.g. for bulb exposures of any length.
  `/api/shutter/press` is an alias (server 0.0.16). Response `{ return_code: 0 }`.
  The server releases the shutter automatically after `max_seconds`
  (optional, default 3600), e.g. `/api/shutter/full-press?max_seconds=7200`,
  in case the client is gone, and when it stops. While the shutter is
  fully pressed, captures and `show-preview` get HTTP 409 and the
  `capture-movie` stream pauses.

- `http://<server ip>:8866/api/shutter/release`

  release the shutter. After a full press it waits for the new files (as a
  job, see notes); after a half press or without press it returns at once.
  Response like `capture-image` plus `released_from` (`"half"`, `"full"`
  or `"released"`) and `held_ms` (time between full press and release
  command, `-1` if the shutter was not fully pressed via the API). After only
  a half press `images` is empty.

- `http://<server ip>:8866/api/shutter/state`

  shutter state as set via the API: `{ state: "released" | "half" | "full", return_code: 0 }`

### preview

- `http://<server ip>:8866/api/show-preview` 

  show preview image (live view, JPEG)

- `http://<server ip>:8866/api/capture-movie` 

  online preview as motion jpeg stream (`multipart/x-mixed-replace`), e.g.
  `<img src="http://<server ip>:8866/api/capture-movie">`. Optional `fps`
  (1..60) limits the frames per second of this stream, e.g.
  `/api/capture-movie?fps=10` (default: as fast as the camera delivers,
  about 30 fps / 8-10 MB/s with the EOS 550D). The frames are
  captured in the server's main loop; several streams at the same time get
  the same frames, other API calls are answered between the frames. While a
  capture (e.g. a long exposure) runs, the stream pauses. If the camera
  delivers no frames for about 5 seconds, the server closes the streams.

- `http://<server ip>:8866/api/preview/stop`

  close all `capture-movie` streams and end the live view, i.e. the mirror
  goes down (Canon EOS config `viewfinder` = 0). The next `capture-movie` or
  `show-preview` starts the live view again.
  Response `{ streams_closed: 1, return_code: 0 }`.

### sequence

Image sequences run on the server: the client may disconnect, the sequence
goes on. Set Tv, Av, ISO, ... with `config/set-index` before the start.
Each image is taken like `trigger-capture` or, with `bulb`, like
`capture-bulb`. While a sequence runs (also in its pauses) other captures,
shutter calls and `show-preview` get HTTP 409 / `return_code: -110`, and a
`capture-movie` stream pauses. If the camera is still busy writing the
last image (`-110`), the server tries again for up to 15 seconds.

- `http://<server ip>:8866/api/sequence/start?count=10&interval=5[&bulb=30]`

  `count` images (1..9999), `interval` = pause in seconds between the end
  of one image and the start of the next (0..86400, fraction allowed),
  optional `bulb` = bulb exposure in seconds (1..240, camera in mode M
  with shutter speed "Bulb"). Response `{ return_code: 0 }`; HTTP 400 for
  invalid parameters, HTTP 409 if the camera is busy or (with `bulb`) the
  shutter speed is not "Bulb".

- `http://<server ip>:8866/api/sequence/start?count=20&interval=0&burst=1[&download=1]`

  fast series (burst): the server takes an image every `interval` seconds
  (start to start; 0 = as fast as the camera can) without waiting for its
  files. The camera's "file added" events are read between the images;
  with `download=1` the files are saved in the working directory of the
  server in the background (one per main loop step, only while no image
  is due - a long download delays the next image; deleted on the camera
  unless the server runs with `--keep`). A busy camera (buffer full, still
  writing) is tried again every 100 ms for up to 30 s. After the last
  image (or a stop) the sequence collects the remaining files and ends 3 s
  after the last file. Not combinable with `bulb`.

  - **Canon EOS:** the images are taken with the remote release ("Press
    Full MF", "Release") **without autofocus** - focus before (e.g.
    `shutter/half-press` + `shutter/release`, or manual focus). libgphoto2's
    trigger would discard file events that are not read yet; with capture
    target "Internal RAM" the camera then waits forever for that file.
    With "Internal RAM" use `download=1`: the camera keeps each image in
    its memory until it is downloaded.
  - **Drive mode:** "Single" (one image per press).
  - Measured with an EOS 550D (RAW + L): about 1.0 s per image with capture
    target "Internal RAM" and download, about 1.5 s with the memory card
    (normal sequence: about 3 s / 6 s).

- `http://<server ip>:8866/api/sequence/status`

  ```jsonc
  {
    running: true,
    phase: "wait",             // "idle", "wait" (pause), "shot" (image in progress),
                               // "collect" (burst: collecting the last files)
    end: null,                 // after the end: "done", "aborted" or "error"
    count: 10, done: 2,
    interval_ms: 5000, bulb_seconds: 0,
    burst: false, download: false,
    stop_requested: false,
    elapsed_ms: 13355,         // since the start (until the end)
    next_image_in_ms: 3290,    // -1 if no image is pending
    shots: [
      { index: 1, started_ms: 0, duration_ms: 4649,
        files: ["/store_00020001/DCIM/100CANON/IMG_0492.CR2", "/store_00020001/DCIM/100CANON/IMG_0492.JPG"],
        return_code: 0 },
      { index: 2, started_ms: 6655, duration_ms: 4697, files: [ ... ],
        exposure_ms: 3049,     // bulb only
        return_code: 0 }
    ],
    return_code: 0             // error of the image that stopped the sequence
  }
  ```

  A burst has no `files`/`duration_ms` per shot (the files are not assigned
  to the images) but `trigger_ms` (time of the release command) and
  `busy_retries`; the files are listed separately:

  ```jsonc
  {
    ..., phase: "collect", burst: true, download: true,
    shots: [ { index: 1, started_ms: 5, trigger_ms: 57, busy_retries: 0, return_code: 0 }, ... ],
    files: [
      { path: "/capt0000.jpg", downloaded: true, local_file: "capt0000.jpg", return_code: 0 },
      { path: "/capt0001.cr2", downloaded: true, local_file: "capt0001.cr2", return_code: 0 }
    ],
    file_count: 2,             // including the files waiting for the download
    pending_downloads: 0,
    dropped: 0,                // download queue full (512 files)
    local_folder: "/home/pi",  // with download
    return_code: 0
  }
  ```

  The status (with all shots) stays available until the next start.

- `http://<server ip>:8866/api/sequence/stop`

  during a pause the sequence ends at once, during an image after it. A
  burst takes no further image but still collects (and downloads) the
  files of the images taken. Response: the status.

### server

- `http://<server ip>:8866/api/server/info`

  information about the host the server runs on; memory sizes in bytes
  ```jsonc
  { hostname: "faramir",
    os: { name: "Ubuntu 24.04.1 LTS", kernel: "Linux", kernel_release: "6.8.0-49-generic" },
    cpu: { architecture: "x86_64", model: "Intel(R) Core(TM) i5-8259U CPU @ 2.30GHz", cores: 8 },
    memory: { total: 16694710272, available: 12884901888, used: 3809808384,
              swap_total: 4294963200, swap_used: 0 },
    return_code: 0 }
  ```

  `available` is the memory usable without swapping, `used` is
  `total - available`. Unknown values are `""` or `0` (e.g. `model` on many
  ARM boards). In a Docker container `hostname` and `os.name` are those of
  the container. Like all API calls it is public unless the server runs with
  `--auth-enabled`.

- `http://<server ip>:8866/api/server/shutdown` 

  shutdown http server

### config

Config names are the paths of `/api/config/list`, e.g.
`/main/imgsettings/iso`. Labels and values are localized by libgphoto2
(server locale).

Useful config names (Canon EOS 550D):

| config name | |
|---|---|
| `/main/capturesettings/autoexposuremode` | position of the mode dial (P, TV, AV, Manual, ...), read only on bodies with a physical dial |
| `/main/capturesettings/aperture` | Av |
| `/main/capturesettings/shutterspeed` | Tv, `Bulb` in mode M |
| `/main/imgsettings/iso` | ISO |
| `/main/capturesettings/exposurecompensation` | exposure compensation |
| `/main/imgsettings/whitebalance` | white balance |
| `/main/capturesettings/meteringmode` | metering mode |
| `/main/capturesettings/focusmode` | focus mode |
| `/main/capturesettings/drivemode` | drive mode |
| `/main/capturesettings/picturestyle` | picture style |
| `/main/imgsettings/imageformat` | image format (e.g. RAW + L) |
| `/main/settings/capturetarget` | internal RAM or memory card |
| `/main/status/lensname` | lens name |

Settings that depend on the mode (e.g. Av in mode P) offer only one choice.

- `http://<server ip>:8866/api/config/list` 

  list available config names

- `http://<server ip>:8866/api/config/list-all` 

  list config including current and available config values

- `http://<server ip>:8866/api/config/get/<config name>` 

  get single config property

  sample request

  `http://localhost:8866/api/config/get/main/imgsettings/colorspace`

  response

  ```jsonc
  {
    path: "/main/imgsettings/colorspace",
    label: "Farbraum",
    readonly: false,
    type: "MENU",
    current: "sRGB",
    choice: [
        {
          index: 0,
          value: "sRGB"
        },
        {
          index: 1,
          value: "AdobeRGB"
        }
      ],
    return_code: 0
  }
  ```

- `http://<server ip>:8866/api/config/get-multi?paths=<config name>,<config name>,...`

  several `config/get` in one request; `results` holds one `config/get`
  response per path, in the same order (with its own `return_code`)

  ```jsonc
  {
    results: [
      { path: "/main/imgsettings/iso", label: "ISO-Empfindlichkeit", current: "100", choice: [ ... ], return_code: 0 },
      { path: "/main/capturesettings/aperture", ... , return_code: 0 }
    ],
    return_code: 0             // -2 without paths
  }
  ```

  Since 1.2.0 a full config path is read with libgphoto2's single config
  call (~10 ms instead of reading the whole config tree, 30-200 ms).

- `http://<server ip>:8866/api/config/set-index/<config name>?i=<index value>` 

  set the `config name` to the specified `index value` 

- `http://<server ip>:8866/api/config/set/<config name>?v=<value>` 

  set the `config name` to the specified `value` 

### file

- `http://<server ip>:8866/api/file/get/<path to file/image>` 

  response - native file, with content-type header is set to recognized image mimetype e.g. `image/jpeg`
  
- `http://<server ip>:8866/api/file/download/<path to file/image>` 

  response - native file, content-type header is allways `application/octet-stream` and the content-disposition filename header is set.

  `file/get` and `file/download` answer HTTP 404 with
  `{ error: "file not found", return_code: -1 }` for unknown files.

- `http://<server ip>:8866/api/file/exif/<path to image>` 

  all EXIF values of an image (JPEG)

  response 
  
  ```jsonc
  {
    make: "Canon",
    model: "Canon EOS 550D",
    exposuretime: "1/125 sec.",
    fnumber: "f/8,0",
    exposureprogram: "Manual",
    isospeedratings: "100",
    exposurebiasvalue: "0,00 EV",
    meteringmode: "Pattern",
    flash: "Flash did not fire, compulsory flash mode",
    focallength: "135,0 mm",
    whitebalance: "Auto white balance",
    datetimeoriginal: "2026:12:11 15:47:01",
  ...
    return_code: 0
  }
  ``` 

- `http://<server ip>:8866/api/file/list/<path to folder>` 

  `/api/file/list/` lists the root folder.

  response
  
  ```jsonc
  {
    path: "/store_00020001/DCIM/",
    files: [
             {
               name: "100CANON",
               isFolder: true
             }
           ],
    entries: 1,
    return_code: 0
  }
  ```

- `http://<server ip>:8866/api/file/delete/<path to file>` 

  remove specified file

## Mongoose HTTP Server - LICENSE

https://github.com/cesanta/mongoose


```
Copyright (c) 2004-2013 Sergey Lyubka
Copyright (c) 2013-2026 Cesanta Software Limited
All rights reserved

This software is dual-licensed: you can redistribute it and/or modify
it under the terms of the GNU General Public License version 2 as
published by the Free Software Foundation. For the terms of this
license, see <http://www.gnu.org/licenses/>.

You are free to use this software under the terms of the GNU General
Public License, but WITHOUT ANY WARRANTY; without even the implied
warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
See the GNU General Public License for more details.

Alternatively, you can license this software under a commercial
license, as set out in <https://mongoose.ws/licensing/>.
```
