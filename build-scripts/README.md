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

## macOS notes

- `ptpcamerad` (Image Capture, Photos) claims a PTP camera when it is
  plugged in ("Could not claim the USB device"). `run-webapi.sh` stops it;
  in Image Capture set "Connecting this camera opens: No application".
- The LaunchAgent logs to `~/Library/Logs/gphoto2-webapi.log`.
- Docker Desktop cannot pass USB devices to containers, so a camera works
  only with the native build.
