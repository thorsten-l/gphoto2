# gphoto2-webapi server tests

`test_webapi.py` tests the REST API of a running `gphoto2-webapi` server
with a camera attached. It needs only Python 3 (standard library).

```sh
./test_webapi.py --url http://<server>:8866              # read-only tests
./test_webapi.py --url http://<server>:8866 --all        # + write, capture, preview, bulb
./test_webapi.py --help
```

| group | option | what it does to the camera |
|---|---|---|
| basic | always | nothing: version, auto-detect, config/list/get, file list/get/download/exif, errors (404, 400, missing parameters), keep-alive with mixed requests, one response per request, CORS |
| write | `--write` | `config/set-index` and `config/set` with the current ISO value (no real change) |
| preview | `--preview` | live view (mirror up): show-preview, capture-movie stream (frame rate, frames change, reopen, two streams, API during streams), preview/stop closes the streams; mirror down at the end |
| capture | `--capture` | takes about 6 photos: capture-image, trigger-capture (also `?timeout=0`), half press x3 + release, full press + busy answers (409) + release, requests during a capture job; `--slow` adds the automatic release (`max_seconds`) |
| bulb | `--bulb` | one bulb exposure of `--bulb-seconds` (default 5); camera in mode M with shutter speed Bulb, otherwise skipped. Checks the measured exposure and that the server answers other requests during the exposure |
| download | `--download` | capture-image-download: the server saves the photo in its working directory (and deletes it on the camera unless it runs with `--keep`) |
| shutdown | `--shutdown` | stops the server (`/api/server/shutdown`) |

`--full` reads every config setting, `-x` stops at the first failure,
`--user`/`--password` for a server with `auth_enabled`.

Each test prints `PASS`, `FAIL` or `SKIP` with its duration; the exit code
is 0 when no test failed. Photos taken by the tests stay on the card if the
server runs with `--keep`.

Not covered: signals (SIGTERM releases the shutter and stops the server),
memory use - check those on the server host, e.g.

```sh
ps -o rss= -p $(pgrep -x gphoto2-webapi)   # before/after many file/get
pkill -TERM -x gphoto2-webapi              # log: "Signal 15 received, stopping."
```
