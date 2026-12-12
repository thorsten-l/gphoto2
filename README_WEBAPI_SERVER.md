# GPhoto2 WEBAPI Server

I need to control my camera via a small embedded controller so i decided to implement this little server direct into the wonderful gphoto2 application. 

2022-2026, Thorsten Ludewig (t.ludewig@gmail.com)

`gphoto2-webapi` is the gphoto2 command line tool plus an embedded
[mongoose](https://github.com/cesanta/mongoose) HTTP server. It is built
together with `gphoto2` from this repository.

Current versions: WebAPI server 1.1.0, gphoto2 2.5.32.1, mongoose 7.24
(bundled in `gphoto2/mongoose`), tested with libgphoto2 2.5.34 and a
Canon EOS 550D.

A browser front end is available as
[gphoto2-web-app](https://github.com/thorsten-l/gphoto2-web-app).

## Build

Requires libgphoto2 >= 2.5.17 (with development files) and popt.

```sh
autoreconf --install --symlink
./configure --prefix=/opt/gphoto2 PKG_CONFIG_PATH=/opt/gphoto2/lib/pkgconfig
make
make install
```

This installs `gphoto2` and `gphoto2-webapi` to `/opt/gphoto2/bin`.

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
| `--auth-enabled` | require HTTP basic authentication for all `/api/...` calls |
| `--auth-user=USER` | user name for basic authentication |
| `--auth-password=PASSWORD` | password for basic authentication |
| `--html-root=DIR` | serve static files (e.g. the gphoto2-web-app) from `DIR` for all non-API paths |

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

- A camera has to be connected when the server starts, otherwise it exits
  with "Could not detect any camera". Run it in a restart loop or as a
  service with automatic restart.
- On Linux desktops the gvfs camera monitor (`gvfs-gphoto2-volume-monitor`)
  claims the camera. Stop and mask it, otherwise the server cannot access
  the camera ("Could not claim the USB device").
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
  different origin can use the API.
- All responses carry `Access-Control-Allow-Origin: *`, so a web app from a
  different origin can use the API.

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
      { name: "webapi_server", version: "1.1.0" },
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

### capture

All capture calls return the new files in the same `images` format, see
`capture-image`. Where the camera stores the images depends on the camera
config `/main/settings/capturetarget` (internal RAM or memory card).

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
  `<img src="http://<server ip>:8866/api/capture-movie">`. The frames are
  captured in the server's main loop; several streams at the same time get
  the same frames, other API calls are answered between the frames. While a
  capture (e.g. a long exposure) runs, the stream pauses. If the camera
  delivers no frames for about 5 seconds, the server closes the streams.

- `http://<server ip>:8866/api/preview/stop`

  close all `capture-movie` streams and end the live view, i.e. the mirror
  goes down (Canon EOS config `viewfinder` = 0). The next `capture-movie` or
  `show-preview` starts the live view again.
  Response `{ streams_closed: 1, return_code: 0 }`.

### server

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
