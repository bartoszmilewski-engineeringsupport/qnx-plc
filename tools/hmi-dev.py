#!/usr/bin/env python3
"""Work on the HMI pages without rebuilding the image.

    python3 tools/hmi-dev.py TARGET_URL [PORT]

Serves the pages from tools/target/ (hmi.html, plant3d.html, hmi/...) on
http://localhost:PORT/ (default 8090) and passes /api/... to the running
plc-hmi at TARGET_URL, e.g. http://localhost:8081 through an ssh tunnel to
the QNX target. Edit a page, reload the browser.
"""
import http.server
import pathlib
import sys
import urllib.error
import urllib.request

ROOT = pathlib.Path(__file__).resolve().parent / "target"
TARGET = sys.argv[1].rstrip("/") if len(sys.argv) > 1 else sys.exit(__doc__)
PORT = int(sys.argv[2]) if len(sys.argv) > 2 else 8090
TYPES = {".html": "text/html; charset=utf-8", ".js": "text/javascript", ".css": "text/css",
         ".glb": "model/gltf-binary", ".json": "application/json", ".svg": "image/svg+xml"}


class Handler(http.server.BaseHTTPRequestHandler):
    def _host_ok(self):
        # This proxy sends the target its own Host, so plc-hmi's DNS-rebinding
        # check never sees the browser's. Do that check here instead.
        host = self.headers.get("Host", "").rsplit(":", 1)[0]
        if host in ("localhost", "127.0.0.1", "[::1]"):
            return True
        self._send(403, b'{"ok":false,"error":"forbidden"}', "application/json")
        return False

    def _proxy(self, method):
        if not self._host_ok():
            return
        req = urllib.request.Request(TARGET + self.path, method=method,
                                     headers={k: v for k, v in self.headers.items() if k.lower() == "x-hmi"})
        try:
            with urllib.request.urlopen(req, timeout=3) as r:
                code, body, ctype = r.status, r.read(), r.headers.get("Content-Type", "application/json")
        except urllib.error.HTTPError as e:
            code, body, ctype = e.code, e.read(), "application/json"
        except OSError:
            code, body, ctype = 502, b'{"ok":false,"error":"target unreachable"}', "application/json"
        self._send(code, body, ctype)

    def _send(self, code, body, ctype):
        self.send_response(code)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        if self.path.startswith("/api/"):
            return self._proxy("GET")
        rel = self.path.split("?")[0].lstrip("/") or "hmi.html"
        f = (ROOT / rel).resolve()
        if ROOT not in f.parents or not f.is_file():
            return self._send(404, b"not found\n", "text/plain")
        self._send(200, f.read_bytes(), TYPES.get(f.suffix, "application/octet-stream"))

    def do_POST(self):
        self._proxy("POST")

    def log_message(self, *args):
        pass


print(f"http://localhost:{PORT}/  (pages from {ROOT}, API from {TARGET})")
http.server.ThreadingHTTPServer(("127.0.0.1", PORT), Handler).serve_forever()
