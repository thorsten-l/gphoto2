# gphoto2-webapi server - developer documentation

This document explains how the `gphoto2-webapi` server works inside: the
source files, the main loop, how requests are answered, the camera access,
jobs, sequences, streams, authentication and the pitfalls found so far.
The API itself is documented in
[README_WEBAPI_SERVER.md](README_WEBAPI_SERVER.md), the changes in
[CHANGELOG_WEBAPI_SERVER.md](CHANGELOG_WEBAPI_SERVER.md).

## 1. What the server is

`gphoto2-webapi` is the gphoto2 command line tool with an embedded
[mongoose](https://github.com/cesanta/mongoose) HTTP server. It is built
from the same source tree as `gphoto2` (`gphoto2/Makefile.am`, program
`gphoto2-webapi`, compiled with `-DGPHOTO2_WEBAPI`). All gphoto2 command
line options still work; `--server` (the last option) starts the REST
server instead of a CLI action.

```
gphoto2-webapi [gphoto2 options] [--server-url=URL] [--auth-*] [--html-root=DIR] --server
```

## 2. Source files

All server sources are in `gphoto2/server/` (built by `gphoto2/Makefile.am`
together with the shared gphoto2 files in `gphoto2/`).

Headers:

| file | content |
|---|---|
| `webapi-common.h` | included first by every module: system, libgphoto2, gphoto2 and mongoose headers, helper macros (`CR`, `CHECK`, `CL`, ...), `extern GPParams gp_params` |
| `gphoto2-webapi.h` | camera side: `WEBAPI_SERVER_VERSION`, files, capture, shutter, jobs, sequences (+ the functions shared between these modules) |
| `server.h` | HTTP side: `WebAPIServerConfig` (settings), `webapi_server()`, response helpers and macros, auth, camera connection, streams, the `api_*` handlers |

Camera side:

| file | content |
|---|---|
| `webapi-main.c` | `main()` (copy of gphoto2's `main.c`): popt options, auto detection, timeout thread, signals |
| `files.c` | downloading camera files into an HTTP response or to disk (`file/get`, `file/download`) |
| `capture.c` | camera events and new files (`drain_stale_events()`, `collect_captured_files()`, `save_captured_file()`), `capture_generic()`, time helpers |
| `shutter.c` | Canon EOS remote release, half / full press, `bulb_mode_active()` |
| `jobs.c` | long running captures as jobs (`job_step()`) |
| `sequence.c` | image sequences on top of the jobs |

HTTP side:

| file | content |
|---|---|
| `server.c` | `webapi_server()`: start-up and the main loop |
| `router.c` | `handle_event()` (request routing) and `fn()` (keep-alive) |
| `http.c` | `http_match_uri()`, response headers, `http_200()`, `camera_busy()`, `parse_seconds_ms()` |
| `auth.c` | session token, `auth_ok()` |
| `camera.c` | camera connection: `camera_check()`, reconnect |
| `stream.c` | capture-movie MJPEG streams (`stream_movie_frames()`) |
| `webcfg.c` | settings and the config file `$HOME/.gphoto/webapi.config` |
| `host.c` | host name, OS, CPU and memory of the host (`host_print_info()`, Linux and macOS) |
| `api-server.c` | `/api/auth/token`, `/api/camera/status`, `/api/version`, `/api/server/info`, `/api/server/shutdown`, `/api/auto-detect` |
| `api-capture.c` | `/api/sequence/...`, `/api/trigger-capture`, `/api/shutter/...`, `/api/capture-bulb`, `/api/capture-image(-download)` |
| `api-preview.c` | `/api/show-preview`, `/api/capture-movie`, `/api/preview/stop` |
| `api-config.c` | `/api/config/...` |
| `api-file.c` | `/api/file/...` |
| `mongoose/` | mongoose 7.24 (single file library, vendored; `make update-mongoose`) |

Outside of `gphoto2/server/`:

| file | content |
|---|---|
| `gphoto2/actions.c` | gphoto2 CLI actions shared with `gphoto2`; with `GPHOTO2_WEBAPI` several of them write JSON (`auto_detect_action`, `list_config_action`, `get_config_action`, `print_exif_action`, ...) |
| `tests/server/test_webapi.py` | API test suite against a running server |

`#ifdef GPHOTO2_WEBAPI` / `#ifndef GPHOTO2_WEBAPI` in the shared files
(`actions.c`, `version.c`, ...) separates the server build from the CLI
build. The CLI keeps the upstream behaviour.

## 3. Start-up

1. `main()` (`webapi-main.c`) calls `webapi_server_initialize()`: the
   defaults and `$HOME/.gphoto/webapi.config` are loaded **before** the
   options are parsed, so options override the file.
2. popt parses the options; the server options (`--server-url`,
   `--auth-enabled`, `--auth-disabled`, `--auth-user`, `--auth-password`,
   `--html-root`) change `webcfg`.
3. Camera auto detection like gphoto2. In server mode (`--server` in
   `argv`) "no camera found" is not an error: the server starts and waits.
4. `--server` calls `webapi_server(&gp_params)` (`server.c`):
   - writes the config file (options given once are kept),
   - listens on `webcfg.server_url` (exits with `GP_ERROR` if that fails),
   - installs the SIGINT/SIGTERM handlers,
   - creates the random session token,
   - initializes the camera (`camera_connected`),
   - runs the main loop.

## 4. The main loop

Everything runs in **one thread**. There is no locking: all static state
(`job`, `seq`, `shutter_state`, the camera) is only touched from this loop.

```c
do {
    mg_mgr_poll(&mgr, wait);        /* network: accept, read, call fn() per request */
    job_step();                     /* advance a job / a sequence, auto release */
    streams = stream_movie_frames(&mgr); /* one live view frame to all streams */
    camera_check(streams);          /* lost camera? new camera? (every 3 s) */
} while (!webcfg.server_done && !server_signal);
job_shutdown();                     /* end job / sequence, release the shutter */
```

`wait` (the poll timeout) depends on what is going on:

| state | wait |
|---|---|
| a job runs | 0 ms (the job waits for camera events itself, max. 50 ms per step) |
| a sequence runs (pause) | 20 ms |
| a stream wants frames | until the next frame is due (`?fps=`), at least 1 ms |
| the last frame failed | 200 ms |
| idle | 1000 ms |

A new request always wakes up `mg_mgr_poll()` at once.

**Consequence:** a request handler that talks to the camera blocks every
other request while it runs. Short actions (`config/get` ~10 ms,
`capture-image` 2-5 s, `file/get` of a 25 MB RAW ~2.5 s) are done in
the handler. Everything that waits for the camera for a long time is a
**job** (section 7).

## 5. Answering a request

`fn()` (`router.c`) is the mongoose event handler. It calls
`handle_event()` and then marks the response as complete (see 5.2).

### 5.1 The router: `handle_event()`

For `MG_EV_HTTP_MSG` (a complete request):

1. `OPTIONS` (CORS preflight) -> `204` with
   `Access-Control-Allow-Headers: Authorization`, no authentication.
2. `/` without `--html-root` -> version JSON.
3. `/api/...` with `auth_enabled` and without valid credentials -> `401`.
4. The API handlers `api_server()`, `api_capture()`, `api_preview()`,
   `api_config()`, `api_file()` (`api-*.c`), one after the other. Each has
   one `if` / `else if (http_match_uri(hm, "/api/..."))` per API call and
   returns `TRUE` if it answered the request.
   `http_match_uri()` wraps `mg_match()` (glob: `#` matches anything,
   `*` anything but `/`).
5. Other paths with `--html-root` -> static files (`mg_http_serve_dir`).
6. Otherwise `404`.

Response styles:

- **chunked JSON** (most calls): `MG_HTTP_CHUNK_START` sends the header
  (`Transfer-Encoding: chunked`, CORS, JSON content type),
  `mg_http_printf_chunk()` / `JSON_PRINTF` send parts, `MG_HTTP_CHUNK_END`
  sends the empty last chunk. Functions in `actions.c` and the camera
  side modules that get a connection write their part of the object; the
  API handler writes `{` ... `"return_code": n}` around it.
- **binary** (`file/get`, `file/download`, `show-preview`): header with
  `Content-Length`, then `mg_send()`. The file is read completely first,
  so an error can still be answered with `404`.
- **`mg_http_reply()`** for short answers with a status other than 200
  (400, 404, 409).

`return_code` is a gphoto2 result code (`GP_OK` = 0). Most camera errors
are answered with HTTP 200 and a negative `return_code`; HTTP status codes
are used for "not found" (404), invalid parameters (400), "busy" (409) and
authentication (401).

### 5.2 Keep-alive and `c->pfn_data` (important)

Since mongoose 7.14 `c->pfn_data` means "a response is in progress": while
it is set, mongoose does not parse the next request on that keep-alive
connection. Only mongoose's own reply functions clear it
(`mg_http_reply()`, the last chunk of `mg_http_printf_chunk()`). A response
written by hand (`mg_printf` + `mg_send`) would leave it set, and the next
request of the browser on that connection would hang forever - with six
such connections the whole page blocks.

`fn()` therefore clears `c->pfn_data` after every request, **except** for
connections that are still answered later from the main loop:

| `c->data[0]` | meaning | completed by |
|---|---|---|
| `'M'` | `capture-movie` stream | never (stream until the client closes it, or `preview/stop`) |
| `'J'` | response of a running job | the job's last chunk (`job_finish()`) |

Files of the web root (`--html-root`, `mg_http_serve_dir()`) are also sent
later: mongoose sets `c->pfn = static_cb` and keeps the open file in
`c->pfn_data` until it is sent. `fn()` notices the changed `c->pfn` and
leaves `pfn_data` alone (clearing it crashed the server before).

Rule for new handlers: complete the response in the handler, or set one of
these markers and complete it later. Test keep-alive with several URLs in
one `curl` call (`curl url1 url2 url3` uses one connection).

### 5.3 Paths in the URL

File and config handlers copy the URI into a 256 byte buffer and use the
part after the prefix (`/api/file/get` -> camera path). Query parameters
are read with `mg_http_get_var()` (URL decoded).

Numbers with a fraction are parsed with `parse_seconds_ms()`, never with
`atof()`: the server calls `setlocale(LC_ALL, "")`, and in a German locale
`atof("1.5")` returns 1.

## 6. Camera access

The camera is `gp_params.camera`, the context
`gp_params.context`. libgphoto2 initializes the camera on first use.

### 6.1 Config values

`actions.c` `_find_widget_by_name()` first tries
`gp_camera_get_single_config()`; in the server build a full path
(`/main/imgsettings/iso`) is reduced to its widget name (`iso`) for this
call (`_single_config_name()`), because reading the whole config tree with
`gp_camera_get_config()` takes 30-200 ms. Setting a value uses
`gp_camera_set_single_config()` with the widget name as well.

Labels and values are localized by libgphoto2 (server locale). Code that
compares values must use libgphoto2's translation: `LIBGPHOTO2_STR("Bulb")`
(`dgettext("libgphoto2-6", ...)`).

### 6.2 Camera events and new files

After a capture the camera announces new files as `GP_EVENT_FILE_ADDED`
(RAW + JPEG = two events), read with `gp_camera_wait_for_event()`.
Nobody reads the event queue while the server is idle, so
`drain_stale_events()` drops old events before every capture - otherwise a
photo taken at the camera body would be reported as result of the next
API capture. Files are collected until no new file arrived for 1 s
(`TRIGGER_IDLE_MS`) or a timeout passed.

`save_captured_file()` reports one file as element of the `images` array.

### 6.3 Canon EOS remote release

Bulb exposures and the shutter calls use the config `eosremoterelease`
with the values `Press Half AF`, `Press Full AF`, `Release Half`,
`Release` (`set_remote_release()`, single config call so the timing is
exact). `shutter_state` remembers what was pressed via the API.

Bulb timing: while the shutter is open the camera sends
`BulbExposureTime <n>` events (n = full seconds since opening). The time
of opening is estimated from these events, so the time for focusing does
not count, and the release is sent when the counter reaches the requested
seconds. The EOS 550D writes this counter (full seconds) as EXIF exposure
time.

### 6.4 Lost camera, reconnect (`camera_check()` in `camera.c`)

- Every 3 s while idle (no job, no sequence, shutter released, no
  stream) the server polls one camera event (1 ms). An I/O error
  (`GP_ERROR_IO*`, timeout, model not found) means the camera is gone:
  `camera_connected = FALSE`.
- While disconnected it calls `camera_connect()` every 3 s: reload the
  port list (it contains the USB devices present at loading - a replugged
  camera has a new device number), auto detect, set model and port,
  `gp_camera_init()`.
- A camera with a fixed non-USB port (`--port disk:/tmp`) is only
  initialized again.
- A camera that answers "busy" (`GP_ERROR_CAMERA_BUSY`, -110) to
  `CAMERA_BUSY_RECONNECT_COUNT` (3) API results in a row over at least
  `CAMERA_BUSY_RECONNECT_MS` (5 s) is reconnected the same way (log
  `camera: busy for N s (M requests), reconnecting ...`). Seen with a
  Canon EOS R100 that was connected while it was still starting up: every
  request failed with -110 until the PTP session was opened again.
  `camera_note_result()` counts the results; it is called from `http_200()`,
  `capture_response_end()` and the config handlers. Busy results while the
  server itself keeps the camera busy (job, sequence, pressed shutter) do
  not count.
- `/api/camera/status` reports the state; the log shows
  `camera: lost (...)` and `camera: connected <model>`.

API calls while the camera is gone fail with the libgphoto2 error (e.g.
`-52` "could not find the USB device", `-53` "could not claim").

## 7. Jobs (long running captures)

A job is a state machine in the static struct `job` (`jobs.c`).
`job_step()` is called after every poll and advances it by at most
`JOB_STEP_MS` (50 ms) of waiting for camera events, so the server answers
other requests between the steps.

| job | started by | phases |
|---|---|---|
| `JOB_TRIGGER` | `trigger-capture`, sequence image | trigger -> COLLECT |
| `JOB_RELEASE` | `shutter/release`, automatic release | release -> COLLECT (only after a full press) |
| `JOB_BULB` | `capture-bulb`, bulb sequence image | press -> BULB_OPEN (wait for the shutter) -> BULB_EXPOSE -> release -> COLLECT |

Life cycle:

1. `job_start_*()` -> `job_begin()`: resets `job`, marks the connection
   `'J'`, sends the HTTP header and `{ "images":[`.
2. `job_step()` -> `job_step_bulb()` / `job_step_collect()`: wait for
   events, report files with `save_captured_file()` as they arrive.
3. `job_finish()`: writes the rest of the object (`return_code`, bulb
   times, ...), the last chunk, clears the marker. If the job belongs to a
   sequence, calls `seq_shot_done()`.

The output goes to the client connection, found by its id
(`job_conn()`). If the client is gone, or the job has no client (c ==
NULL: automatic release, sequence images), the output goes to the dummy
connection `job_sink` and is dropped.

During the last 1.5 s of a bulb exposure (`BULB_EXCLUSIVE_MS`) the job does
not return to the main loop: a request handled then could delay the
release and lengthen the exposure.

**Busy rule** (`camera_busy()` in `http.c`): while a job or a sequence
runs, other captures, shutter calls, `show-preview` and
`sequence/start` get HTTP 409 with `return_code -110`
(`GP_ERROR_CAMERA_BUSY`); while the shutter is fully pressed, captures
too. Live view streams pause.

**Automatic release**: a full press without release is released by
`job_step()` after `max_seconds` (default 3600) with a release job without
client. `job_shutdown()` (server stops) aborts a sequence, ends a running
job (a bulb exposure is released) and releases a pressed shutter.

## 8. Sequences

The static struct `seq` holds a running or the last sequence:
`state` (`SEQ_IDLE`, `SEQ_WAIT` = pause, `SEQ_SHOT` = image in progress),
counters, timing and the JSON of all images (`shots`, grown with
`realloc`).

```
seq_start()  -> SEQ_WAIT, next_at = now
seq_step()   (from job_step when no job runs)
             SEQ_WAIT and next_at reached -> SEQ_SHOT, job_start_trigger/bulb(NULL, ...)
job_finish() -> seq_shot_done(result, files, exposure_ms)
             busy (-110) without files -> retry in 500 ms (max. 30 times)
             error        -> end "error"
             last image   -> end "done"
             stop request -> end "aborted"
             otherwise    -> SEQ_WAIT, next_at = now + interval
seq_stop()   SEQ_WAIT -> end "aborted" at once; SEQ_SHOT -> stop after the image
```

`job_begin()` marks a job as sequence image (`job.seq`) when
`seq.state == SEQ_SHOT`; `job_note_file()` collects the paths of its new
files for the status. Camera settings (Tv, Av, ISO) are set by the client
before `sequence/start`; the server does not change them.

## 9. Live view streams (`capture-movie`)

`/api/capture-movie` only sends the `multipart/x-mixed-replace` header and
marks the connection `'M'`; `c->data` holds a `struct movie_state`
(`tag`, `fps`, time of the last frame). After every poll
`stream_movie_frames()`:

- counts the open streams and those that want a frame now (`?fps=`) and
  whose send buffer is below 512 KB (a slow client skips frames),
- pauses while a job or sequence runs or the shutter is fully pressed,
- captures **one** frame (`gp_camera_capture_preview()`) and sends it to
  all streams that are due - several viewers share the frames,
- closes all streams after 25 failed frames in a row (~5 s).

`/api/preview/stop` closes the streams (`is_draining`) and sets the
config `viewfinder` to 0 (mirror down on Canon EOS).

The former design used a thread per stream that kept a pointer to the
connection; mongoose frees closed connections, so the thread never
stopped and several threads used the camera at once (frozen stream).

## 10. Authentication

- `auth_ok()` accepts: `Authorization: Bearer <session token>`,
  `?token=<session token>` (for `<img src>` and links), or HTTP Basic
  auth with `auth_user` / `auth_password` (`mg_http_creds()`).
- `secret_equal()` compares in constant time.
- The session token (`auth_token`, 32 hex digits from `mg_random()`) is
  created at start and valid until the server stops; `/api/auth/token`
  returns it to a client that authenticated with Basic auth.
- The 401 answer carries the CORS header and `WWW-Authenticate: Basic`.
  Browsers do not show a login prompt for cross-origin `fetch()`, the web
  app shows its own dialog.
- The password is stored base64 encoded (not encrypted) in
  `~/.gphoto/webapi.config`.

## 11. Adding an API call

1. Add an `else if (http_match_uri(hm, "/api/your/call"))` to the
   `api_*()` handler of the matching `api-*.c` file, **before** the
   generic `#` patterns of the same prefix. A new group of calls: a new
   `api-<group>.c` with an `api_<group>()` handler, declared in `server.h`,
   called in `handle_event()` (`router.c`) and listed in
   `gphoto2/Makefile.am`.
2. Camera captures: call `camera_busy(c, TRUE)` first and return if it
   answered.
3. Complete the response in the handler (`http_200()`, chunked JSON,
   `mg_http_reply()`), or start a job.
4. Anything that may wait for the camera longer than a few seconds: make
   it a job (new `JOB_*` kind, a step function, handling in `job_step()`,
   `job_finish()` and `job_shutdown()`).
5. Document it in `README_WEBAPI_SERVER.md`, add a test to
   `tests/server/test_webapi.py`, an entry to
   `CHANGELOG_WEBAPI_SERVER.md`, and raise `WEBAPI_SERVER_VERSION`.

## 12. Building and testing

```sh
autoreconf --install --symlink
./configure --prefix=/opt/gphoto2 PKG_CONFIG_PATH=/opt/gphoto2/lib/pkgconfig
make -C gphoto2 gphoto2-webapi     # just the server
make install
```

Test against a running server with a camera (see
[tests/server/README.md](tests/server/README.md)):

```sh
tests/server/test_webapi.py --url http://<host>:8866          # read only
tests/server/test_webapi.py --url http://<host>:8866 --all    # takes photos
```

Without a camera: `gphoto2-webapi --camera "Directory Browse" --port disk:/tmp --server`.

Useful while debugging:

- `--debug --debug-logfile=log.txt` (gphoto2 debug log, very verbose)
- the server prints connection events of the camera and bulb timings to
  stdout (`camera: ...`, `bulb: ...`, `sequence: ...`)
- `mg_log_set(MG_LL_DEBUG)` in `webapi_server()` for mongoose's own log

## 13. Known limitations

- Requests are handled one after the other: `capture-image`, `file/get`
  of large files and config calls block the server while they run.
- One camera per server (the first one found).
- The shutter calls, bulb exposures and `preview/stop` use Canon EOS
  configs (`eosremoterelease`, `viewfinder`); other cameras answer with an
  error.
- HTTP only; put a reverse proxy with TLS in front of it if the network
  is not trusted.
