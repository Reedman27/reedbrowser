#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-only
# Static file server for the extension test sites; /echo returns the request headers as JSON.
import http.server, json, sys, os
class H(http.server.SimpleHTTPRequestHandler):
    def do_GET(self):
        if self.path.startswith("/echo"):
            body = json.dumps(dict(self.headers.items())).encode()
            self.send_response(200); self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(body))); self.end_headers(); self.wfile.write(body); return
        if self.path.startswith("/done"):
            self.send_response(204); self.end_headers(); return
        super().do_GET()
    def log_message(self, *a): pass
root = sys.argv[1] if len(sys.argv) > 1 else "."
port = int(sys.argv[2]) if len(sys.argv) > 2 else 8099
os.chdir(root)
http.server.ThreadingHTTPServer(("127.0.0.1", port), H).serve_forever()
