#!/usr/bin/env python3
"""
Test suite for the gphoto2-webapi REST server.

Runs against a running server with a camera attached. Python 3 standard
library only.

    ./test_webapi.py --url http://localhost:8866            # read-only tests
    ./test_webapi.py --url http://camera-host:8866 --all    # everything

Test groups (the read-only group always runs):

  basic     version, auto-detect, config, files, errors, keep-alive, CORS
            (does not change the camera: no capture, no config change)
  write     config/set-index with the current value (no real change)
  capture   capture-image, trigger-capture, shutter half/full/release,
            busy answers (409) - takes photos (they stay on the card with
            --keep)
  preview   show-preview, capture-movie stream (also ?fps=), preview/stop
            (mirror up/down)
  sequence  /api/sequence/* (server side image sequences and bursts; the
            burst downloads files into the server working directory) - takes photos
  auth      authentication (server started with --auth-enabled; needs
            --user and --password): 401, Basic auth, session token as
            Bearer header and ?token=, CORS preflight
  bulb      capture-bulb with --bulb-seconds (camera in mode M, shutter
            speed "Bulb"); checks that the server answers other requests
            during the exposure
  download  capture-image-download (the server saves the file in its
            working directory; without --keep it deletes it on the camera)
  shutdown  /api/server/shutdown (stops the server, always last)

Exit code 0 if no test failed.
"""

import argparse
import hashlib
import http.client
import json
import socket
import sys
import threading
import time
import urllib.parse

# ---------------------------------------------------------------- helpers


class SkipTest(Exception):
    pass


class Server:
    """HTTP client for the server; keeps one keep-alive connection."""

    def __init__(self, url, user=None, password=None, timeout=60):
        u = urllib.parse.urlparse(url)
        self.host = u.hostname
        self.port = u.port or 80
        self.timeout = timeout
        self.headers = {}
        if user:
            import base64
            token = base64.b64encode(f"{user}:{password or ''}".encode()).decode()
            self.headers["Authorization"] = "Basic " + token
        self.conn = None

    def connection(self, fresh=False):
        if fresh or self.conn is None:
            if self.conn is not None:
                self.conn.close()
            self.conn = http.client.HTTPConnection(self.host, self.port, timeout=self.timeout)
        return self.conn

    def request(self, path, timeout=None, conn=None):
        """GET path -> (status, headers, body bytes, seconds)"""
        own = conn is None
        c = conn or self.connection()
        if timeout is not None:
            c.timeout = timeout
            if c.sock is not None:
                c.sock.settimeout(timeout)
        start = time.monotonic()
        try:
            c.request("GET", path, headers=self.headers)
            r = c.getresponse()
            body = r.read()
        except (http.client.HTTPException, OSError):
            if own:
                self.conn = None  # next request opens a new connection
            raise
        finally:
            if timeout is not None:
                c.timeout = self.timeout
                if c.sock is not None:
                    c.sock.settimeout(self.timeout)
        return r.status, {k.lower(): v for k, v in r.getheaders()}, body, time.monotonic() - start

    def json(self, path, timeout=None, expect_status=200, conn=None):
        status, headers, body, secs = self.request(path, timeout=timeout, conn=conn)
        check(status == expect_status, f"{path}: HTTP {status}, expected {expect_status}: {body[:200]!r}")
        try:
            data = json.loads(body.decode("utf-8", "replace"))
        except ValueError as e:
            raise AssertionError(f"{path}: invalid JSON ({e}): {body[:300]!r}")
        return data, headers, secs

    def raw(self, request_bytes, read_seconds=2.0):
        """send raw bytes on a new socket, read everything for read_seconds"""
        s = socket.create_connection((self.host, self.port), timeout=self.timeout)
        s.sendall(request_bytes)
        s.settimeout(0.2)
        data = b""
        end = time.monotonic() + read_seconds
        while time.monotonic() < end:
            try:
                chunk = s.recv(65536)
                if not chunk:
                    break
                data += chunk
            except socket.timeout:
                pass
        s.close()
        return data

    def auth_header_lines(self):
        return "".join(f"{k}: {v}\r\n" for k, v in self.headers.items())


def check(condition, message):
    if not condition:
        raise AssertionError(message)


def rc(data):
    return data.get("return_code")


def jpeg(body):
    return body[:3] == b"\xff\xd8\xff"


def image_paths(data):
    return [img["info"]["path"] for img in data.get("images", []) if "info" in img]


def jpg_path(data):
    for p in image_paths(data):
        if p.lower().endswith((".jpg", ".jpeg")):
            return p
    return None


def quote_path(path):
    return urllib.parse.quote(path, safe="/")


# ------------------------------------------------------------------ runner


class Runner:
    def __init__(self, server, args):
        self.s = server
        self.args = args
        self.results = []  # (group, name, status, message, seconds)
        self.state = {}  # values shared between tests

    def run(self, group, name, func):
        start = time.monotonic()
        try:
            func()
            status, msg = "PASS", ""
        except SkipTest as e:
            status, msg = "SKIP", str(e)
        except AssertionError as e:
            status, msg = "FAIL", str(e)
        except Exception as e:  # network errors, timeouts, ...
            status, msg = "FAIL", f"{type(e).__name__}: {e}"
        secs = time.monotonic() - start
        self.results.append((group, name, status, msg, secs))
        line = f"{status:4}  {group:9} {name:48} {secs:6.2f}s"
        if msg:
            line += f"  {msg}"
        print(line, flush=True)
        if status == "FAIL" and self.args.stop_on_failure:
            self.summary()
            sys.exit(1)

    def summary(self):
        n = {k: sum(1 for r in self.results if r[2] == k) for k in ("PASS", "FAIL", "SKIP")}
        print(f"\n{len(self.results)} tests: {n['PASS']} passed, {n['FAIL']} failed, {n['SKIP']} skipped")
        return n["FAIL"]


# ------------------------------------------------------------------- basic


def basic_tests(t):
    s = t.s

    def version():
        data, headers, _ = s.json("/api/version")
        names = {m["name"]: m["version"] for m in data["result"]}
        check("webapi_server" in names, f"no webapi_server entry: {data}")
        check("gphoto2" in names and "libgphoto2" in names, f"missing modules: {list(names)}")
        t.state["version"] = names["webapi_server"]
        print(f"      server {names['webapi_server']}, gphoto2 {names['gphoto2']}, "
              f"libgphoto2 {names['libgphoto2']}")

    def cors():
        _, headers, _ = s.json("/api/version")
        check(headers.get("access-control-allow-origin") == "*", f"CORS header missing: {headers}")

    def auto_detect():
        data, _, _ = s.json("/api/auto-detect")
        check(rc(data) == 0, f"return_code {rc(data)}")
        cams = data.get("result", [])
        check(len(cams) >= 1, f"no camera detected: {data}")
        t.state["camera"] = cams[0].get("model")
        print(f"      camera: {cams[0].get('model')} at {cams[0].get('port')}")

    def not_found():
        status, _, _, _ = s.request("/api/does-not-exist")
        check(status == 404, f"HTTP {status}")

    def config_list():
        data, _, _ = s.json("/api/config/list")
        check(rc(data) == 0, f"return_code {rc(data)}")
        paths = data.get("result", [])
        check(len(paths) > 10 and all(p.startswith("/main/") for p in paths), f"unexpected list: {paths[:5]}")
        t.state["config_paths"] = paths

    def config_list_all():
        data, _, _ = s.json("/api/config/list-all")
        check(rc(data) == 0, f"return_code {rc(data)}")

    def config_get_all():
        paths = t.state.get("config_paths") or []
        if not paths:
            raise SkipTest("no config list")
        if not t.args.full:
            wanted = ["/main/capturesettings/autoexposuremode", "/main/capturesettings/aperture",
                      "/main/capturesettings/shutterspeed", "/main/imgsettings/iso",
                      "/main/settings/capturetarget", "/main/status/batterylevel"]
            paths = [p for p in paths if p in wanted] or paths[:6]
        slow = []
        for p in paths:
            data, _, secs = s.json("/api/config/get" + p)
            check(rc(data) == 0, f"{p}: return_code {rc(data)}")
            check(data.get("path") == p, f"{p}: path {data.get('path')}")
            check("type" in data and "current" in data or data.get("type") in ("SECTION", "WINDOW", "BUTTON"),
                  f"{p}: no type/current: {data}")
            if data.get("type") in ("MENU", "RADIO"):
                check(isinstance(data.get("choice"), list), f"{p}: no choice list")
            if secs > 2:
                slow.append(f"{p} {secs:.1f}s")
        check(not slow, "slow: " + ", ".join(slow))
        print(f"      {len(paths)} settings read" + ("" if t.args.full else " (--full: all)"))

    def config_get_unknown():
        data, _, _ = s.json("/api/config/get/main/does/not/exist")
        check(rc(data) < 0, f"return_code {rc(data)}")

    def config_set_without_value():
        # crashed the server before 1.0.1
        for path in ("/api/config/set-index/main/imgsettings/iso", "/api/config/set/main/imgsettings/iso",
                     "/api/config/set-index/main/imgsettings/iso?x", "/api/config/set/main/imgsettings/iso?"):
            data, _, _ = s.json(path)
            check(rc(data) == -1, f"{path}: return_code {rc(data)}")
        data, _, _ = s.json("/api/version")  # still alive

    def file_list_root():
        data, _, _ = s.json("/api/file/list/")
        check(rc(data) == 0, f"return_code {rc(data)}")
        check(data.get("path") == "/", f"path {data.get('path')}")

    def find_jpeg():
        # depth first search for the last JPEG on the camera
        found = []

        def walk(folder, depth):
            if depth > 5 or found:
                return
            data, _, _ = s.json("/api/file/list" + quote_path(folder))
            if rc(data) != 0:
                return
            files = data.get("files", [])
            jpgs = [f["name"] for f in files if not f["isFolder"] and f["name"].lower().endswith((".jpg", ".jpeg"))]
            if jpgs:
                found.append(folder.rstrip("/") + "/" + sorted(jpgs)[-1])
                return
            for f in reversed(files):
                if f["isFolder"]:
                    walk(folder.rstrip("/") + "/" + f["name"] + "/", depth + 1)

        walk("/", 0)
        if not found:
            raise SkipTest("no JPEG on the camera (run with --capture to take one)")
        t.state["jpeg"] = found[0]
        print(f"      {found[0]}")

    def file_get():
        path = t.state.get("jpeg")
        if not path:
            raise SkipTest("no JPEG")
        status, headers, body, secs = s.request("/api/file/get" + quote_path(path))
        check(status == 200, f"HTTP {status}")
        check(jpeg(body), "not a JPEG")
        check(int(headers.get("content-length", -1)) == len(body), "Content-Length mismatch")
        check(headers.get("content-type", "").startswith("image/"), f"Content-Type {headers.get('content-type')}")
        print(f"      {len(body)} bytes in {secs:.2f}s ({len(body) / secs / 1e6:.1f} MB/s)")

    def file_download():
        path = t.state.get("jpeg")
        if not path:
            raise SkipTest("no JPEG")
        status, headers, body, _ = s.request("/api/file/download" + quote_path(path))
        check(status == 200, f"HTTP {status}")
        check("attachment" in headers.get("content-disposition", ""), f"no attachment header: {headers}")
        check(jpeg(body), "not a JPEG")

    def file_exif():
        path = t.state.get("jpeg")
        if not path:
            raise SkipTest("no JPEG")
        status, _, body, _ = s.request("/api/file/exif" + quote_path(path))
        if status == 404 and b"file not found" not in body:
            raise SkipTest("server built without libexif")
        check(status == 200, f"HTTP {status}")
        data = json.loads(body)
        check(rc(data) == 0, f"return_code {rc(data)}")

    def file_get_missing():
        for prefix in ("/api/file/get", "/api/file/download"):
            status, _, _, _ = s.request(prefix + "/store_00010001/DCIM/NOPE/NOFILE.JPG")
            check(status == 404, f"{prefix}: HTTP {status}")
        for path in ("/api/file/get/", "/api/file/download/", "/api/file/exif/", "/api/file/delete/"):
            status, _, _, _ = s.request(path, timeout=10)
            check(status in (200, 404), f"{path}: HTTP {status}")
        s.json("/api/version")  # same keep-alive connection still works

    def file_delete_one_response():
        # before 1.1.0 file/delete sent two responses (keep-alive desync)
        req = (f"GET /api/file/delete/store_00010001/DCIM/NOPE/NOFILE.JPG HTTP/1.1\r\nHost: x\r\n"
               f"{s.auth_header_lines()}\r\n"
               f"GET /api/shutter/state HTTP/1.1\r\nHost: x\r\n{s.auth_header_lines()}\r\n").encode()
        data = s.raw(req, 2.0)
        n = data.count(b"HTTP/1.1 ")
        check(n == 2, f"{n} responses for 2 requests")
        check(b'"state"' in data.split(b"HTTP/1.1 ")[-1], "second response is not shutter/state")

    def keep_alive():
        # several requests on one connection, including the handlers that
        # write their response by hand (file/get, 404, ...)
        conn = http.client.HTTPConnection(s.host, s.port, timeout=30)
        paths = ["/api/version", "/api/shutter/state", "/api/does-not-exist", "/api/config/get/main/imgsettings/iso"]
        if t.state.get("jpeg"):
            paths[2:2] = ["/api/file/get" + quote_path(t.state["jpeg"])]
        for p in paths + paths:
            conn.request("GET", p, headers=s.headers)
            r = conn.getresponse()
            r.read()
            check(r.status in (200, 404), f"{p}: HTTP {r.status}")
        conn.close()

    def shutter_state():
        data, _, _ = s.json("/api/shutter/state")
        check(data.get("state") in ("released", "half", "full"), f"state {data}")
        check(data["state"] == "released", f"shutter is {data['state']} (release it before the tests)")

    def bulb_bad_parameters():
        for q in ("", "?seconds=0", "?seconds=-5", "?seconds=100000", "?seconds=abc"):
            status, _, body, _ = s.request("/api/capture-bulb" + q)
            check(status == 400, f"capture-bulb{q}: HTTP {status}")
            check(json.loads(body)["return_code"] < 0, f"capture-bulb{q}: {body!r}")

    def preview_stop_idle():
        data, _, _ = s.json("/api/preview/stop")
        check(rc(data) == 0, f"return_code {rc(data)}")
        check(data.get("streams_closed") == 0, f"streams_closed {data.get('streams_closed')}")

    def camera_status():
        data, _, _ = s.json("/api/camera/status")
        check(rc(data) == 0, f"return_code {rc(data)}")
        check(data.get("connected") is True, f"camera not connected: {data}")
        check(data.get("model"), f"no model: {data}")

    def server_info():
        data, _, _ = s.json("/api/server/info")
        check(rc(data) == 0, f"return_code {rc(data)}")
        check(data.get("hostname"), f"no hostname: {data}")
        check(data["os"].get("name") and data["os"].get("kernel_release"), f"os {data['os']}")
        check(data["cpu"].get("architecture") and data["cpu"].get("cores", 0) >= 1, f"cpu {data['cpu']}")
        mem = data["memory"]
        check(0 < mem["available"] <= mem["total"], f"memory {mem}")
        check(mem["used"] == mem["total"] - mem["available"], f"memory {mem}")
        check(0 <= mem["swap_used"] <= mem["swap_total"], f"swap {mem}")
        print(f"      {data['hostname']}: {data['os']['name']}, {data['cpu']['architecture']}, "
              f"{mem['total'] / 2**30:.1f} GiB")

    def config_get_multi():
        paths = ["/main/status/cameramodel", "/main/imgsettings/iso", "/main/does/not/exist"]
        data, _, secs = s.json("/api/config/get-multi?paths=" + urllib.parse.quote(",".join(paths)))
        check(rc(data) == 0, f"return_code {rc(data)}")
        res = data.get("results", [])
        check([r.get("path") for r in res] == paths, f"paths {[r.get('path') for r in res]}")
        check(rc(res[0]) == 0 and rc(res[1]) == 0, f"results {res[:2]}")
        check(rc(res[2]) != 0, "unknown path without error")
        single, _, _ = s.json("/api/config/get" + paths[1])
        check(single.get("current") == res[1].get("current"), "get-multi differs from config/get")
        empty, _, _ = s.json("/api/config/get-multi")
        check(rc(empty) != 0 and empty.get("results") == [], f"no paths: {empty}")
        print(f"      3 paths in {secs:.2f}s")

    def config_get_speed():
        # full paths use the single config call (server >= 1.2.0)
        _, _, _, secs = s.request("/api/config/get/main/imgsettings/iso")
        check(secs < 1.0, f"config/get took {secs:.2f}s")
        print(f"      config/get {secs * 1000:.0f} ms")

    def cors_preflight():
        c = http.client.HTTPConnection(s.host, s.port, timeout=10)
        c.request("OPTIONS", "/api/version",
                  headers={"Origin": "http://example.test", "Access-Control-Request-Method": "GET",
                           "Access-Control-Request-Headers": "authorization"})
        r = c.getresponse()
        r.read()
        h = {k.lower(): v for k, v in r.getheaders()}
        c.close()
        check(r.status == 204, f"HTTP {r.status}")
        check(h.get("access-control-allow-origin") == "*", f"headers {h}")
        check("authorization" in h.get("access-control-allow-headers", "").lower(), f"headers {h}")

    def auth_token_info():
        data, _, _ = s.json("/api/auth/token")
        check(rc(data) == 0 and "auth_enabled" in data, f"{data}")
        print(f"      auth_enabled: {data['auth_enabled']}")

    def sequence_status_and_bad_params():
        data, _, _ = s.json("/api/sequence/status")
        for k in ("running", "phase", "count", "done", "shots", "return_code"):
            check(k in data, f"{k} missing: {data}")
        check(data["running"] is False, "a sequence is running")
        for q in ("count=0&interval=1", "count=2&interval=-1", "count=2&interval=abc", "count=2&interval=1&bulb=9999", ""):
            bad, _, _ = s.json("/api/sequence/start?" + q, expect_status=400)
            check(rc(bad) != 0, f"{q}: {bad}")
        stop, _, _ = s.json("/api/sequence/stop")
        check(stop.get("running") is False, f"stop when idle: {stop}")

    def web_root():
        status, headers, body, _ = s.request("/")
        check(status == 200, f"HTTP {status}")
        if headers.get("content-type", "").startswith("application/json"):
            check(b"webapi_server" in body, "/ without --html-root should return the version")

    for name, func in [
        ("version", version), ("cors header", cors), ("auto-detect", auto_detect),
        ("unknown url -> 404", not_found), ("web root /", web_root),
        ("config/list", config_list), ("config/list-all", config_list_all),
        ("config/get", config_get_all), ("config/get unknown", config_get_unknown),
        ("config/set without value (no crash)", config_set_without_value),
        ("shutter/state released", shutter_state),
        ("file/list root", file_list_root), ("find a JPEG", find_jpeg),
        ("file/get", file_get), ("file/download", file_download), ("file/exif", file_exif),
        ("file/* missing file -> 404", file_get_missing),
        ("file/delete: one response", file_delete_one_response),
        ("keep-alive, mixed requests", keep_alive),
        ("capture-bulb bad parameters -> 400", bulb_bad_parameters),
        ("preview/stop without stream", preview_stop_idle),
        ("camera/status", camera_status), ("server/info", server_info),
        ("config/get-multi", config_get_multi),
        ("config/get with full path is fast", config_get_speed),
        ("CORS preflight (OPTIONS)", cors_preflight), ("auth/token info", auth_token_info),
        ("sequence/status, bad parameters -> 400", sequence_status_and_bad_params),
    ]:
        t.run("basic", name, func)


# ------------------------------------------------------------------- write


def write_tests(t):
    s = t.s

    def set_index_same_value():
        path = "/main/imgsettings/iso"
        data, _, _ = s.json("/api/config/get" + path)
        if rc(data) != 0:
            raise SkipTest(f"{path} not available")
        values = [c["value"] for c in data["choice"]]
        idx = values.index(data["current"])
        res, _, _ = s.json(f"/api/config/set-index{path}?i={idx}")
        check(rc(res) == 0, f"set-index return_code {rc(res)}")
        after, _, _ = s.json("/api/config/get" + path)
        check(after["current"] == data["current"], f"value changed: {data['current']} -> {after['current']}")

    def set_value_same_value():
        path = "/main/imgsettings/iso"
        data, _, _ = s.json("/api/config/get" + path)
        if rc(data) != 0:
            raise SkipTest(f"{path} not available")
        res, _, _ = s.json(f"/api/config/set{path}?v=" + urllib.parse.quote(data["current"]))
        check(rc(res) == 0, f"set return_code {rc(res)}")

    t.run("write", "config/set-index (same value)", set_index_same_value)
    t.run("write", "config/set (same value)", set_value_same_value)


# ----------------------------------------------------------------- capture


def capture_tests(t):
    s = t.s

    def check_images(data, what):
        check(rc(data) == 0, f"{what}: return_code {rc(data)} {data.get('error_message', '')}")
        paths = image_paths(data)
        check(paths, f"{what}: no images reported")
        check(len(set(paths)) == len(paths), f"{what}: duplicate files {paths}")
        old = t.state.setdefault("seen_files", set())
        check(not (set(paths) & old), f"{what}: reports old files {set(paths) & old}")
        old.update(paths)
        return paths

    def capture_image():
        data, _, secs = s.json("/api/capture-image", timeout=60)
        paths = check_images(data, "capture-image")
        p = jpg_path(data)
        if p:
            status, _, body, _ = s.request("/api/file/get" + quote_path(p))
            check(status == 200 and jpeg(body), f"file/get {p}: HTTP {status}")
            t.state["jpeg"] = p
        print(f"      {', '.join(paths)} in {secs:.1f}s")

    def trigger_capture():
        data, _, secs = s.json("/api/trigger-capture", timeout=60)
        paths = check_images(data, "trigger-capture")
        print(f"      {', '.join(paths)} in {secs:.1f}s")

    def half_press_release():
        for i in range(3):  # repeatable
            data, _, _ = s.json("/api/shutter/half-press", timeout=30)
            if i == 0 and rc(data) == -6:
                raise SkipTest("no half press (camera without eosremoterelease)")
            check(rc(data) == 0, f"half-press #{i + 1}: return_code {rc(data)}")
            st, _, _ = s.json("/api/shutter/state")
            check(st["state"] == "half", f"state {st['state']}")
        data, _, secs = s.json("/api/shutter/release", timeout=30)
        check(rc(data) == 0, f"release: return_code {rc(data)}")
        check(data.get("released_from") == "half", f"released_from {data.get('released_from')}")
        check(data.get("images") == [], f"images after half press: {data.get('images')}")
        check(secs < 3, f"release after half press took {secs:.1f}s")

    def release_when_released():
        data, _, secs = s.json("/api/shutter/release", timeout=30)
        check(rc(data) == 0, f"return_code {rc(data)}")
        check(data.get("released_from") == "released", f"released_from {data.get('released_from')}")
        check(secs < 3, f"took {secs:.1f}s (should not wait for files)")

    def full_press_release():
        data, _, _ = s.json("/api/shutter/full-press?max_seconds=120", timeout=30)
        check(rc(data) == 0, f"full-press: return_code {rc(data)}")
        try:
            st, _, _ = s.json("/api/shutter/state")
            check(st["state"] == "full", f"state {st['state']}")
            # captures are refused while the shutter is open
            for path in ("/api/capture-image", "/api/trigger-capture", "/api/show-preview"):
                status, _, body, _ = s.request(path, timeout=30)
                check(status == 409, f"{path} while pressed: HTTP {status}")
                check(json.loads(body)["return_code"] == -110, f"{path}: {body!r}")
            data, _, _ = s.json("/api/shutter/half-press")
            check(rc(data) == -110, f"half-press while full: return_code {rc(data)}")
            time.sleep(1.5)
        finally:
            data, _, secs = s.json("/api/shutter/release", timeout=60)
        check(data.get("released_from") == "full", f"released_from {data.get('released_from')}")
        check(data.get("held_ms", 0) >= 1500, f"held_ms {data.get('held_ms')}")
        check_images(data, "release")
        st, _, _ = s.json("/api/shutter/state")
        check(st["state"] == "released", f"state {st['state']}")

    def full_press_auto_release():
        if not t.args.slow:
            raise SkipTest("--slow")
        data, _, _ = s.json("/api/shutter/full-press?max_seconds=3", timeout=30)
        check(rc(data) == 0, f"full-press: return_code {rc(data)}")
        deadline = time.monotonic() + 20
        state = "full"
        while time.monotonic() < deadline and state != "released":
            time.sleep(0.5)
            state = s.json("/api/shutter/state")[0]["state"]
        check(state == "released", "no automatic release after max_seconds")
        # the release job collects the files; wait until the camera is free again
        deadline = time.monotonic() + 40
        while time.monotonic() < deadline:
            status, _, _, _ = s.request("/api/shutter/release")
            if status != 409:
                break
            time.sleep(1)
        check(status != 409, "camera still busy after the automatic release")

    def trigger_timeout_parameter():
        # returns before the files are written; the camera is busy for a few
        # seconds afterwards, so this runs last and waits at the end. The
        # files it does not report are dropped as stale before the next capture.
        start = time.monotonic()
        data, _, _ = s.json("/api/trigger-capture?timeout=0", timeout=60)
        check(time.monotonic() - start < 15, "timeout=0 not respected")
        check(rc(data) == 0, f"return_code {rc(data)}")
        time.sleep(10)

    def concurrent_requests_during_job():
        # trigger-capture runs as a job: other requests are answered meanwhile
        result = {}

        def run():
            result["data"] = Server(t.args.url, t.args.user, t.args.password).json("/api/trigger-capture", timeout=60)[0]

        th = threading.Thread(target=run)
        th.start()
        time.sleep(0.3)
        other = Server(t.args.url, t.args.user, t.args.password)
        latencies, busy = [], 0
        while th.is_alive():
            _, _, _, secs = other.request("/api/shutter/state", timeout=30)
            latencies.append(secs)
            # refused while the job runs, harmless (nothing pressed) otherwise
            status, _, _, _ = other.request("/api/shutter/release", timeout=30)
            busy += status == 409
            time.sleep(0.2)
        th.join()
        check_images(result["data"], "trigger-capture")
        if latencies:
            print(f"      {len(latencies)} requests during the capture, max latency {max(latencies):.2f}s, "
                  f"{busy} x 409 busy")
            check(max(latencies) < 2.0, f"slow answer during the job: {max(latencies):.2f}s")

    for name, func in [
        ("capture-image", capture_image),
        ("trigger-capture", trigger_capture),
        ("shutter half-press x3, release", half_press_release),
        ("shutter release when released", release_when_released),
        ("shutter full-press, busy, release", full_press_release),
        ("shutter full-press auto release", full_press_auto_release),
        ("requests during a capture job", concurrent_requests_during_job),
        ("trigger-capture ?timeout=0", trigger_timeout_parameter),
    ]:
        t.run("capture", name, func)


# ----------------------------------------------------------------- preview


def preview_tests(t):
    s = t.s

    def show_preview():
        for i in range(3):
            status, headers, body, _ = s.request("/api/show-preview", timeout=30)
            check(status == 200, f"HTTP {status}")
            check(jpeg(body), "not a JPEG")
            check(int(headers.get("content-length", -1)) == len(body), "Content-Length mismatch")

    def read_stream(seconds):
        req = f"GET /api/capture-movie HTTP/1.1\r\nHost: x\r\n{s.auth_header_lines()}\r\n".encode()
        return s.raw(req, seconds)

    def movie_stream():
        data = read_stream(3.0)
        head, _, body = data.partition(b"\r\n\r\n")
        check(b"200 OK" in head and b"multipart/x-mixed-replace" in head, f"header {head[:200]!r}")
        boundary = b"--" + head.split(b"boundary=")[1].split(b"\r\n")[0].strip()
        parts = [p for p in body.split(boundary) if b"\r\n\r\n" in p]
        frames = [p.split(b"\r\n\r\n", 1)[1].rstrip(b"\r\n") for p in parts]
        frames = [f for f in frames if jpeg(f)]
        distinct = len({hashlib.md5(f).hexdigest() for f in frames})
        print(f"      {len(frames)} frames in 3 s ({len(frames) / 3:.0f} fps), {distinct} distinct")
        check(len(frames) >= 10, f"only {len(frames)} frames")
        check(distinct >= 2, "frames do not change (still image)")

    def movie_fps_limit():
        req = f"GET /api/capture-movie?fps=5 HTTP/1.1\r\nHost: x\r\n{s.auth_header_lines()}\r\n".encode()
        start = time.monotonic()
        data = s.raw(req, 5.0)
        frames = data.count(b"\xff\xd8\xff")
        print(f"      ?fps=5: {frames} frames in {time.monotonic() - start:.1f} s")
        check(5 <= frames <= 27, f"{frames} frames")

    def movie_reopen():
        # the stream must work again after the client closed it
        for i in range(2):
            data = read_stream(1.5)
            check(data.count(b"\xff\xd8\xff") >= 3, f"round {i + 1}: no frames")

    def two_streams_and_api():
        results = []

        def run():
            results.append(read_stream(3.0))

        threads = [threading.Thread(target=run) for _ in range(2)]
        for th in threads:
            th.start()
        time.sleep(1.0)
        _, _, secs = s.json("/api/version", timeout=10)
        for th in threads:
            th.join()
        counts = [r.count(b"\xff\xd8\xff") for r in results]
        check(all(c >= 10 for c in counts), f"frames per stream: {counts}")
        check(secs < 1.0, f"/api/version took {secs:.2f}s during the streams")

    def preview_stop_closes_stream():
        received = {}

        def run():
            req = f"GET /api/capture-movie HTTP/1.1\r\nHost: x\r\n{s.auth_header_lines()}\r\n".encode()
            sock = socket.create_connection((s.host, s.port), timeout=10)
            sock.sendall(req)
            sock.settimeout(1.0)
            end = time.monotonic() + 8
            total, closed = 0, False
            while time.monotonic() < end:
                try:
                    chunk = sock.recv(65536)
                except socket.timeout:
                    continue
                if not chunk:
                    closed = True
                    break
                total += len(chunk)
            sock.close()
            received.update(total=total, closed=closed)

        th = threading.Thread(target=run)
        th.start()
        time.sleep(1.5)
        data, _, _ = s.json("/api/preview/stop", timeout=30)
        th.join()
        check(rc(data) == 0, f"return_code {rc(data)}")
        check(data.get("streams_closed", 0) >= 1, f"streams_closed {data.get('streams_closed')}")
        check(received.get("closed"), "the server did not close the stream")

    for name, func in [
        ("show-preview x3", show_preview),
        ("capture-movie stream", movie_stream),
        ("capture-movie ?fps=5", movie_fps_limit),
        ("capture-movie reopen", movie_reopen),
        ("two streams + API", two_streams_and_api),
        ("preview/stop closes the stream", preview_stop_closes_stream),
    ]:
        t.run("preview", name, func)


# -------------------------------------------------------------------- bulb


def bulb_tests(t):
    s = t.s
    seconds = t.args.bulb_seconds

    def bulb_exposure():
        result = {}

        def run():
            try:
                result["resp"] = Server(t.args.url, t.args.user, t.args.password).request(
                    f"/api/capture-bulb?seconds={seconds}", timeout=seconds + 120)
            except Exception as e:
                result["error"] = e

        th = threading.Thread(target=run)
        th.start()
        time.sleep(0.5)
        other = Server(t.args.url, t.args.user, t.args.password)
        latencies, busy_ok = [], True
        while th.is_alive():
            _, _, _, secs = other.request("/api/version", timeout=30)
            latencies.append(secs)
            # shutter/release is refused while a job runs and harmless otherwise
            st, _, _, _ = other.request("/api/shutter/release", timeout=30)
            if st != 409 and th.is_alive():
                busy_ok = False
            time.sleep(0.5)
        th.join()
        if "error" in result:
            raise result["error"]
        status, _, body, _ = result["resp"]
        data = json.loads(body)
        if status == 409:
            raise SkipTest("camera is not in Bulb mode (mode M, shutter speed Bulb)")
        check(status == 200, f"HTTP {status}: {body[:200]!r}")
        check(rc(data) == 0, f"return_code {rc(data)} {data.get('error_message', '')}")
        check(image_paths(data), "no images reported")
        exp = data.get("exposure_ms", -1)
        print(f"      exposure {exp} ms (requested {seconds * 1000}), shutter opened "
              f"{data.get('shutter_open_delay_ms')} ms after press; {len(latencies)} requests answered, "
              f"max latency {max(latencies or [0]):.2f}s")
        check(abs(exp - seconds * 1000) < 600, f"exposure {exp} ms")
        check(busy_ok, "shutter/release during the exposure was not refused with 409")
        check(latencies and max(latencies) < 2.0, f"server blocked during the exposure: {latencies}")

    t.run("bulb", f"capture-bulb {seconds}s, API during exposure", bulb_exposure)


# ---------------------------------------------------------------- sequence


def wait_sequence(s, timeout):
    """poll /api/sequence/status until the sequence ended"""
    end = time.monotonic() + timeout
    while time.monotonic() < end:
        data, _, _ = s.json("/api/sequence/status", timeout=30)
        if not data["running"]:
            return data
        time.sleep(0.5)
    s.json("/api/sequence/stop")
    raise AssertionError(f"sequence still running after {timeout}s")


def sequence_tests(t):
    s = t.s

    def sequence_trigger():
        data, _, _ = s.json("/api/sequence/start?count=2&interval=1.5")
        check(rc(data) == 0, f"start: {data}")
        st = wait_sequence(s, 120)
        check(st["end"] == "done" and st["done"] == 2, f"end {st['end']}, done {st['done']}, rc {rc(st)}")
        shots = st["shots"]
        check(len(shots) == 2 and all(rc(x) == 0 and x["files"] for x in shots), f"shots {shots}")
        pause = shots[1]["started_ms"] - (shots[0]["started_ms"] + shots[0]["duration_ms"])
        print(f"      images {[x['files'][-1].rsplit('/', 1)[-1] for x in shots]}, pause {pause} ms")
        check(1400 <= pause <= 2500, f"pause {pause} ms (1500 requested)")

    def sequence_busy():
        data, _, _ = s.json("/api/sequence/start?count=2&interval=5")
        check(rc(data) == 0, f"start: {data}")
        try:
            for path in ("/api/capture-image", "/api/shutter/half-press", "/api/sequence/start?count=1&interval=0",
                         "/api/trigger-capture"):
                busy, _, _ = s.json(path, expect_status=409, timeout=30)
                check(rc(busy) == -110, f"{path}: {busy}")
            _, _, secs = s.json("/api/version")
            check(secs < 1.5, f"version took {secs:.2f}s during the sequence")
        finally:
            s.json("/api/sequence/stop")
        st = wait_sequence(s, 120)
        check(st["end"] == "aborted", f"end {st['end']}")

    def sequence_stop_in_pause():
        data, _, _ = s.json("/api/sequence/start?count=3&interval=30")
        check(rc(data) == 0, f"start: {data}")
        end = time.monotonic() + 90
        while time.monotonic() < end:
            st, _, _ = s.json("/api/sequence/status")
            if st["done"] >= 1 and st["phase"] == "wait":
                break
            time.sleep(0.3)
        check(st["phase"] == "wait", f"no pause reached: {st}")
        check(st["next_image_in_ms"] > 0, f"next_image_in_ms {st['next_image_in_ms']}")
        stop, _, secs = s.json("/api/sequence/stop")
        check(stop["running"] is False and stop["end"] == "aborted" and stop["done"] == 1, f"{stop}")
        check(secs < 1.0, f"stop took {secs:.2f}s")

    def burst_download():
        data, _, _ = s.json("/api/sequence/start?count=4&interval=0&burst=1&download=1")
        check(rc(data) == 0, f"start: {data}")
        st = wait_sequence(s, 180)
        check(st["burst"] is True and st["download"] is True, f"burst/download {st['burst']}/{st['download']}")
        check(st["end"] == "done" and st["done"] == 4, f"end {st['end']}, done {st['done']}, rc {rc(st)}")
        shots = st["shots"]
        check(len(shots) == 4 and all(rc(x) == 0 for x in shots), f"shots {shots}")
        files = st["files"]
        check(len(files) >= 4 and len(files) % 4 == 0, f"{len(files)} files for 4 images: {files}")
        check(all(f["downloaded"] and f.get("local_file") and rc(f) == 0 for f in files), f"files {files}")
        check(st["pending_downloads"] == 0 and st["dropped"] == 0, f"pending {st['pending_downloads']}, dropped {st['dropped']}")
        starts = [x["started_ms"] for x in shots]
        print(f"      {len(files)} files, {(starts[-1] - starts[0]) / 3:.0f} ms per image, "
              f"downloaded to {st.get('local_folder')}")

    def burst_interval():
        data, _, _ = s.json("/api/sequence/start?count=3&interval=4&burst=1&download=1")
        check(rc(data) == 0, f"start: {data}")
        st = wait_sequence(s, 120)
        check(st["end"] == "done" and st["done"] == 3, f"end {st['end']}, done {st['done']}, rc {rc(st)}")
        starts = [x["started_ms"] for x in st["shots"]]
        gaps = [b - a for a, b in zip(starts, starts[1:])]
        print(f"      start to start {gaps} ms, {len(st['files'])} files")
        # not earlier than requested; a slow camera may need longer
        check(all(g >= 3900 for g in gaps), f"gaps {gaps} ms (4000 requested)")

    def burst_stop():
        data, _, _ = s.json("/api/sequence/start?count=50&interval=1&burst=1&download=1")
        check(rc(data) == 0, f"start: {data}")
        end = time.monotonic() + 60
        while time.monotonic() < end:
            st, _, _ = s.json("/api/sequence/status")
            if st["done"] >= 2:
                break
            time.sleep(0.2)
        stop, _, _ = s.json("/api/sequence/stop")
        check(stop["stop_requested"] is True, f"{stop}")
        st = wait_sequence(s, 120)
        check(st["end"] == "aborted" and 2 <= st["done"] < 50, f"end {st['end']}, done {st['done']}")
        check(len(st["files"]) >= st["done"] and st["pending_downloads"] == 0,
              f"{len(st['files'])} files for {st['done']} images, pending {st['pending_downloads']}")
        print(f"      aborted after {st['done']} images, {len(st['files'])} files")

    def burst_bad_parameters():
        data, _, _ = s.json("/api/sequence/start?count=2&interval=0&burst=1&bulb=5", expect_status=400)
        check(rc(data) == -2, f"burst + bulb: {data}")

    for name, func in [
        ("sequence 2 images, pause 1.5 s", sequence_trigger),
        ("sequence: other captures 409", sequence_busy),
        ("sequence: stop during the pause", sequence_stop_in_pause),
        ("burst 4 images, download", burst_download),
        ("burst 3 images, interval 4 s", burst_interval),
        ("burst: stop, files are collected", burst_stop),
        ("burst + bulb -> 400", burst_bad_parameters),
    ]:
        t.run("sequence", name, func)


# -------------------------------------------------------------------- auth


def auth_tests(t):
    s = t.s

    def plain(path, headers=None):
        c = http.client.HTTPConnection(s.host, s.port, timeout=15)
        c.request("GET", path, headers=headers or {})
        r = c.getresponse()
        body = r.read()
        h = {k.lower(): v for k, v in r.getheaders()}
        c.close()
        return r.status, h, body

    def token():
        if "token" not in t.state:
            data, _, _ = s.json("/api/auth/token")
            check(data.get("auth_enabled") is True, "server runs without --auth-enabled")
            check(len(data.get("token", "")) >= 16, f"token {data}")
            t.state["token"] = data["token"]
        return t.state["token"]

    def need_auth():
        if not t.args.user:
            raise SkipTest("needs --user and --password")
        data, _, _ = s.json("/api/auth/token")
        if not data.get("auth_enabled"):
            raise SkipTest("server runs without --auth-enabled")

    def no_credentials():
        need_auth()
        status, h, body = plain("/api/version")
        check(status == 401, f"HTTP {status}")
        check(h.get("access-control-allow-origin") == "*", "401 without CORS header")
        check(json.loads(body).get("return_code") == -1, f"body {body!r}")

    def wrong_password():
        need_auth()
        import base64
        bad = base64.b64encode(f"{t.args.user}:wrong-{t.args.password}".encode()).decode()
        status, _, _ = plain("/api/version", {"Authorization": "Basic " + bad})
        check(status == 401, f"HTTP {status}")

    def bearer_token():
        need_auth()
        status, _, _ = plain("/api/version", {"Authorization": "Bearer " + token()})
        check(status == 200, f"HTTP {status}")
        status, _, _ = plain("/api/version", {"Authorization": "Bearer " + "0" * 32})
        check(status == 401, f"wrong token: HTTP {status}")

    def query_token():
        need_auth()
        status, _, _ = plain("/api/camera/status?token=" + token())
        check(status == 200, f"HTTP {status}")
        status, _, _ = plain("/api/camera/status?token=0123")
        check(status == 401, f"wrong token: HTTP {status}")

    def preflight_without_credentials():
        need_auth()
        c = http.client.HTTPConnection(s.host, s.port, timeout=10)
        c.request("OPTIONS", "/api/version")
        r = c.getresponse()
        r.read()
        c.close()
        check(r.status == 204, f"HTTP {r.status}")

    for name, func in [
        ("no credentials -> 401 (with CORS)", no_credentials),
        ("wrong password -> 401", wrong_password),
        ("session token as Bearer header", bearer_token),
        ("session token as ?token=", query_token),
        ("OPTIONS without credentials -> 204", preflight_without_credentials),
    ]:
        t.run("auth", name, func)


# ---------------------------------------------------------------- download


def download_tests(t):
    s = t.s

    def capture_image_download():
        data, _, _ = s.json("/api/capture-image-download", timeout=90)
        check(rc(data) == 0, f"return_code {rc(data)}")
        imgs = data.get("images", [])
        check(imgs and all(i.get("download") for i in imgs), f"images {imgs}")
        print(f"      saved in {imgs[0].get('local_folder')} on the server")

    t.run("download", "capture-image-download", capture_image_download)


# ---------------------------------------------------------------- shutdown


def shutdown_tests(t):
    s = t.s

    def shutdown():
        data, _, _ = s.json("/api/server/shutdown")
        check(rc(data) == 0, f"return_code {rc(data)}")
        time.sleep(2)
        try:
            s.request("/api/version", timeout=3, conn=http.client.HTTPConnection(s.host, s.port, timeout=3))
            raise AssertionError("server still answers after shutdown")
        except OSError:
            pass

    t.run("shutdown", "server/shutdown", shutdown)


# -------------------------------------------------------------------- main


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--url", default="http://localhost:8866", help="server URL (default %(default)s)")
    ap.add_argument("--user", help="user name (server with auth_enabled)")
    ap.add_argument("--password", help="password")
    for g in ("write", "capture", "preview", "sequence", "bulb", "auth", "download", "shutdown"):
        ap.add_argument(f"--{g}", action="store_true", help=f"run the {g} tests")
    ap.add_argument("--all", action="store_true",
                    help="write, capture, preview, sequence, bulb and auth (not download, not shutdown)")
    ap.add_argument("--bulb-seconds", type=int, default=5, help="bulb exposure time (default %(default)s)")
    ap.add_argument("--full", action="store_true", help="config/get for every setting")
    ap.add_argument("--slow", action="store_true", help="also the slow tests (automatic release)")
    ap.add_argument("--stop-on-failure", "-x", action="store_true")
    args = ap.parse_args()
    if args.all:
        args.write = args.capture = args.preview = args.sequence = args.bulb = args.auth = True

    server = Server(args.url, args.user, args.password)
    try:
        server.request("/api/version", timeout=10)
    except OSError as e:
        print(f"server {args.url} not reachable: {e}")
        return 2

    t = Runner(server, args)
    print(f"gphoto2-webapi test suite - {args.url}\n")
    basic_tests(t)
    if args.write:
        write_tests(t)
    if args.preview:
        preview_tests(t)
        # leave the live view (mirror down) before the captures
        t.run("preview", "preview/stop (cleanup)", lambda: server.json("/api/preview/stop"))
    if args.capture:
        capture_tests(t)
    if args.sequence:
        sequence_tests(t)
    if args.bulb:
        bulb_tests(t)
    if args.auth:
        auth_tests(t)
    if args.download:
        download_tests(t)
    if args.shutdown:
        shutdown_tests(t)
    return 1 if t.summary() else 0


if __name__ == "__main__":
    sys.exit(main())
