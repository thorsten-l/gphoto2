# Security audit: gphoto2-webapi server and GPhoto2WebApp

- **Date:** 2026-12-14
- **Scope:** the server code in `gphoto2/server/`, the JSON output in
  `gphoto2/actions.c`, the bundled mongoose 7.24 usage, and the web app
  (`gphoto2-webapp/webapp/app.js`).
- **Version:** gphoto2-webapi 1.3.1 plus the unreleased changes on `master`
  (commit `6801b31`), GPhoto2WebApp 1.3.0 (unreleased).
- **Method:** code review and tests against a running server (Linux and
  macOS, "Directory Browse" camera for the path tests).

## Summary

No memory corruption bug that can be triggered over the network was found.
The main risks come from the defaults:

- Authentication is off by default.
- The build scripts listen on all interfaces.
- Every response allows any origin (CORS `*`).
- Every action, including the ones that change data, is a plain GET request.

With these defaults, anyone on the network can control the camera, and so
can any web page that a user on the same network opens in a browser.

| # | Finding | Severity |
|---|---|---|
| 1 | Open to the network and to foreign web pages (no auth by default, CORS `*`) | High |
| 2 | State-changing actions are GET requests (CSRF) | High |
| 3 | No TLS | High |
| 4 | Stored XSS through unescaped camera strings | Medium |
| 5 | One shared session token without expiry, token in URLs | Medium |
| 6 | Password stored readable (base64, file mode 0644/0664, command line) | Medium |
| 7 | Buffer overflows when reading the config file | Low |
| 8 | Denial of service | Low |
| 9 | Minor issues | Low |

## High

### 1. Open to the network and to foreign web pages

- Authentication is disabled by default (`auth_enabled=false`). The build
  scripts and the documentation start the server on `0.0.0.0:8866`. The server
  prints a warning at startup, but anyone on the network can still:
  - read and delete photos;
  - change camera settings;
  - take pictures;
  - stop the server.
- Every response contains `Access-Control-Allow-Origin: *`. Any web page that a
  user on the same network opens can therefore read the API responses with
  `fetch()`, including the image data from `/api/file/get/...`, and send them
  elsewhere. The page only needs to know or guess the address (for example
  `192.168.4.243:8866`). Without authentication no further step is needed.

**Recommendation:**
- Enable authentication by default, or listen on `127.0.0.1` by default.
- Replace `*` with a configurable allowed origin (the address of the web app),
  sent only if the request's `Origin` matches.

### 2. State-changing actions are GET requests (CSRF)

`/api/server/shutdown`, `/api/file/delete/...`, `/api/config/set*`,
`/api/capture-*`, `/api/shutter/*`, `/api/sequence/*` and
`/api/camera/reconnect` are GET requests. Any web page can trigger them without
JavaScript, for example with
`<img src="http://192.168.4.243:8866/api/server/shutdown">`.

This also works with authentication enabled once the browser has stored HTTP
Basic credentials, because the browser sends them with such requests
automatically.

**Recommendation:**
- Accept state-changing calls only as POST.
- Require the session token in the `Authorization` header for them.
- Do not accept Basic credentials or `?token=` for state-changing calls.

### 3. No TLS

The server speaks plain HTTP. The Basic auth password and the session token go
over the network in cleartext. mongoose supports TLS, but it is not enabled in
the build.

**Recommendation:** build mongoose with TLS (`MG_TLS`) and support an
`https://` server URL, or document a reverse proxy with HTTPS in front of the
server.

## Medium

### 4. Stored XSS through unescaped camera strings

The server writes strings that come from the camera into the JSON without
escaping. Only the current value of TEXT settings is escaped (`%m` with
`MG_ESC`, `actions.c:1873`). Not escaped are:

- EXIF tag values (`actions.c:519`), for example Artist, Copyright and
  UserComment;
- widget labels (`actions.c:1859`) and choice values (`actions.c:1986`);
- model and port names of `/api/auto-detect` (`actions.c:737`);
- config paths (`actions.c:1656`), and the path echoed by `config/get` and
  `config/get-multi` (`server/api-config.c`).

The web app inserts several of these values with `innerHTML`, for example:
- the EXIF table (`app.js:474`);
- labels (`app.js:638`) and the mode wheel (`app.js:655`, `app.js:656`);
- auto-detect (`app.js:209`, `app.js:210`).

**Example:** someone with API access sets the artist of a camera that accepts
it (the EOS 550D does) to `<img src=x onerror=...>`. Every photo then carries
this value in its EXIF data. When a user opens the photo values in the web app,
the script runs in the web app's origin. It can read the session token from
`sessionStorage` and use the API with it.

A `"` or `\` in such a string also breaks the JSON response.

**Recommendation:**
- In the server, print every string that comes from the camera or the request
  with `%m` / `MG_ESC()`.
- In the web app, use `textContent` instead of `innerHTML` for data from the
  server.

### 5. Session token

- There is one token for all clients. It never expires, is valid until the
  server stops, and cannot be revoked.
- For `<img src>` and links the web app sends it in the URL (`?token=`). It
  then ends up in the browser history, in opened tabs and in the URLs of
  downloaded files.

**Recommendation:**
- Issue a token per login, with an expiry time and a logout call that revokes
  it.
- Use short-lived tokens for image URLs, or fetch images with the header and
  show them as blob URLs.

### 6. Password stored readable

- `~/.gphoto/webapi.config` holds the password only base64 encoded, which is
  not encryption.
- The file is created with the default umask. It is world-readable: mode
  `-rw-r--r--` on the Mac, `-rw-rw-r--` on faramir (umask 0002).
- `$HOME/.gphoto` is created with mode 0755.
- `--auth-password` on the command line is visible to all local users in `ps`.

**Recommendation:**
- Create the directory with 0700 and the file with 0600.
- Store a salted hash instead of the password.
- Read the password from the config file or from an environment variable
  instead of the command line.

## Low

### 7. Buffer overflows when reading the config file

`server/webcfg.c` copies with `strcpy`:
- `$HOME` into a 256 byte buffer (`get_cfgfolder()`);
- the values of the config file lines into fixed size buffers
  (`webcfg.server_url`, `auth_user`, `html_root` and the 256 byte
  `cfgbuffer`).

A long line or a long `$HOME` overflows them. This can only be exploited
locally, by someone who can write the config file or set the environment.

**Recommendation:** use `snprintf` with the buffer size, and reject or
truncate long values.

### 8. Denial of service

- The server handles one request at a time. Long camera calls (downloads,
  `config/list`) block every other client.
- There is no limit on connections or on `capture-movie` streams (about
  8–10 MB/s each).
- Without authentication anyone can stop the server with
  `/api/server/shutdown`.

**Recommendation:**
- Limit the number of connections and streams.
- Disable `/api/server/shutdown` unless authentication is enabled.

### 9. Minor issues

- `secret_equal()` in `server/auth.c` compares in constant time, but the run
  time still depends on the length of the input, which can reveal the length
  of the secret. Compare fixed-length hashes instead.
- `Content-Disposition: attachment; filename=%s` in `server/files.c` does not
  quote the file name. A name with spaces or `;` gives a wrong file name. It
  cannot inject headers, because the name must exist on the camera and comes
  from the URI without decoding.

## Checked and found fine

- **Path traversal to the server's file system:** tested with the
  "Directory Browse" camera (`--port disk:<dir>`).
  - Tested requests: `/api/file/get/../outside.jpg`,
    `/api/file/get/%2e%2e/outside.jpg`, `/api/file/get/x/../../outside.jpg`
    and `/api/file/list/../`.
  - libgphoto2 rejects all of them, so no file outside the camera folder can
    be read.
- **Static files:** `mg_http_serve_dir` protects `--html-root` against path
  traversal.
- **Input length:**
  - URI paths are copied into 256 byte buffers with a length limit.
  - Query values are read with `mg_http_get_var` and a buffer size.
  - Numbers are parsed strictly (`parse_seconds_ms()`, with an upper limit).
- **Session token:** 128 bit from `mg_random()`, compared without an early
  exit.
- **Unauthenticated calls:** with authentication enabled, every `/api/...` call
  needs credentials, including `/api/auth/token`. Only the CORS preflight
  (`OPTIONS`) and the static files of `--html-root` are open.

## Suggested order of fixes

1. Escape all strings in the JSON output, and use `textContent` in the web app
   (finding 4).
2. Make the config file and directory private, and replace `strcpy` in
   `webcfg.c` (findings 6 and 7).
3. Allow only the configured origin instead of `*` (part of finding 1).
4. Make state-changing calls POST and require the token header for them
   (finding 2). This changes the API, so the web app and
   `tests/server/test_webapi.py` have to change with it.
5. Enable authentication by default or listen on `127.0.0.1`, and add TLS or
   document a reverse proxy (findings 1 and 3).
