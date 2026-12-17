#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-3-Clause
"""Tests usr.bin/vcurl against a real local HTTP server. vcurl is built for the host with -DVCURL_HOST (the same source that is built for
VesperOS, only the socket/DNS calls are the host's), then run as a subprocess: options, redirects, chunked bodies, exit codes."""
import subprocess, threading, http.server, socketserver, os, sys, tempfile, base64

BIN = os.path.abspath(sys.argv[1])
fails = checks = 0
def check(ok, what):
    global fails, checks
    checks += 1
    if not ok: fails += 1; print("  FAIL:", what)

class H(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    def log_message(self, *a): pass
    def body(self, code, data, ctype="text/plain", extra=()):
        self.send_response(code); self.send_header("Content-Type", ctype); self.send_header("Content-Length", str(len(data)))
        for k, v in extra: self.send_header(k, v)
        self.send_header("Connection", "close"); self.end_headers()
        if self.command != "HEAD": self.wfile.write(data)
    def do_HEAD(self): self.do_GET()
    def do_GET(self):
        p = self.path
        if p == "/hello": self.body(200, b"hello world\n")
        elif p == "/big": self.body(200, bytes(range(256)) * 400)                                       # 102400 bytes, binary
        elif p == "/file.txt": self.body(200, b"named file\n")
        elif p == "/r1": self.body(301, b"", extra=[("Location", "/r2")])
        elif p == "/r2": self.body(302, b"", extra=[("Location", "http://127.0.0.1:%d/hello" % PORT)])
        elif p == "/rel/a": self.body(302, b"", extra=[("Location", "b")])
        elif p == "/rel/b": self.body(200, b"relative ok\n")
        elif p == "/loop": self.body(302, b"", extra=[("Location", "/loop")])
        elif p == "/missing": self.body(404, b"not found page\n")
        elif p == "/auth":
            ok = self.headers.get("Authorization") == "Basic " + base64.b64encode(b"user:pw").decode()
            self.body(200 if ok else 401, b"in\n" if ok else b"no\n")
        elif p == "/echo-headers": self.body(200, ("%s|%s|%s\n" % (self.headers.get("X-Test"), self.headers.get("User-Agent"), self.headers.get("Referer"))).encode())
        elif p == "/chunked":
            self.send_response(200); self.send_header("Transfer-Encoding", "chunked"); self.send_header("Connection", "close"); self.end_headers()
            for c in (b"first-", b"second-", b"x" * 5000, b"-end"): self.wfile.write(b"%x\r\n" % len(c) + c + b"\r\n")
            self.wfile.write(b"0\r\n\r\n")
        elif p == "/noclen":                                                                           # body ends when the server closes
            self.send_response(200); self.send_header("Connection", "close"); self.end_headers(); self.wfile.write(b"until close\n"); self.close_connection = True
        elif p == "/short":                                                                            # promises 100 bytes, sends 10
            self.send_response(200); self.send_header("Content-Length", "100"); self.send_header("Connection", "close"); self.end_headers(); self.wfile.write(b"0123456789"); self.close_connection = True
        else: self.body(404, b"no such path\n")
    def do_POST(self):
        n = int(self.headers.get("Content-Length", 0)); d = self.rfile.read(n)
        self.body(200, ("%s:%s:%s" % (self.command, self.headers.get("Content-Type"), d.decode())).encode())
    do_PUT = do_POST

class S(socketserver.ThreadingMixIn, http.server.HTTPServer): daemon_threads = True
srv = S(("127.0.0.1", 0), H); PORT = srv.server_address[1]
threading.Thread(target=srv.serve_forever, daemon=True).start()
U = "http://127.0.0.1:%d" % PORT
tmp = tempfile.mkdtemp(); os.chdir(tmp)

def run(*args, timeout=20):
    p = subprocess.run([BIN, *args], capture_output=True, timeout=timeout)
    return p.returncode, p.stdout, p.stderr.decode()

rc, out, e = run(U + "/hello");                                   check(rc == 0 and out == b"hello world\n", "plain GET")
rc, out, e = run(U + "/big");                                     check(rc == 0 and out == bytes(range(256)) * 400, "100 KB binary body arrives intact")
rc, out, e = run("-o", "got.txt", U + "/hello");                  check(rc == 0 and open("got.txt", "rb").read() == b"hello world\n" and out == b"", "-o FILE")
rc, out, e = run("-O", U + "/file.txt");                          check(rc == 0 and open("file.txt", "rb").read() == b"named file\n", "-O saves under the remote name")
rc, out, e = run("-I", U + "/hello");                             check(rc == 0 and out.startswith(b"HTTP/1.") and b"Content-Length: 12" in out and b"hello world" not in out, "-I prints headers only")
rc, out, e = run("-i", U + "/hello");                             check(rc == 0 and out.startswith(b"HTTP/1.") and out.endswith(b"hello world\n"), "-i headers then body")
rc, out, e = run(U + "/r1");                                      check(rc == 0 and out == b"", "without -L a redirect is not followed")
rc, out, e = run("-L", U + "/r1");                                check(rc == 0 and out == b"hello world\n", "-L follows 301 then 302 to an absolute URL")
rc, out, e = run("-L", U + "/rel/a");                             check(rc == 0 and out == b"relative ok\n", "-L follows a relative Location")
rc, out, e = run("-L", "--max-redirs", "3", U + "/loop");         check(rc == 47, "redirect loop stops with exit 47")
rc, out, e = run("-f", U + "/missing");                           check(rc == 22 and out == b"", "-f: HTTP 404 gives exit 22 and no body")
rc, out, e = run(U + "/missing");                                 check(rc == 0 and out == b"not found page\n", "without -f a 404 body is shown")
rc, out, e = run("-s", "-f", U + "/missing");                     check(rc == 22 and e == "", "-s keeps quiet")
rc, out, e = run("-sS", "-f", U + "/missing");                    check(rc == 22 and "22" in e, "-sS shows the error")
rc, out, e = run("-u", "user:pw", U + "/auth");                   check(rc == 0 and out == b"in\n", "-u sends basic auth")
rc, out, e = run(U + "/auth");                                    check(out == b"no\n", "no credentials: 401 body")
rc, out, e = run("-H", "X-Test: abc", "-A", "agent/9", "-e", "http://ref/", U + "/echo-headers"); check(out == b"abc|agent/9|http://ref/\n", "-H, -A and -e")
rc, out, e = run("-d", "a=1&b=2", U + "/post");                   check(out == b"POST:application/x-www-form-urlencoded:a=1&b=2", "-d makes a POST with a form content type")
rc, out, e = run("-X", "PUT", "-H", "Content-Type: text/x", "-d", "raw", U + "/p");  check(out == b"PUT:text/x:raw", "-X PUT with -H Content-Type")
open("data.txt", "w").write("from a file"); rc, out, e = run("-d", "@data.txt", U + "/post"); check(out == b"POST:application/x-www-form-urlencoded:from a file", "-d @file")
rc, out, e = run(U + "/chunked");                                 check(rc == 0 and out == b"first-second-" + b"x" * 5000 + b"-end", "chunked transfer encoding is decoded")
rc, out, e = run(U + "/noclen");                                  check(rc == 0 and out == b"until close\n", "a body that ends when the server closes")
rc, out, e = run(U + "/short");                                   check(rc == 18 and out == b"0123456789", "a truncated body is exit 18")
rc, out, e = run("-w", "%{http_code} %{size_download}\\n", "-o", "/dev/null", U + "/hello"); check(out == b"200 12\n", "-w http_code and size_download")
rc, out, e = run("-s", "-o", "-", U + "/hello");                  check(out == b"hello world\n", "-o - is stdout")
rc, out, e = run("-v", U + "/hello");                             check("> GET /hello HTTP/1.1" in e and "< HTTP/1.1 200" in e, "-v shows the request and response")
# errors and exit codes
rc, out, e = run("http://127.0.0.1:1/");                          check(rc == 7, "connection refused is exit 7")
rc, out, e = run("http://no-such-host.invalid/");                 check(rc == 6, "unknown host is exit 6")
rc, out, e = run("https://example.com/");                         check(rc == 1 and "TLS" in e, "https is refused with exit 1 and says why")
rc, out, e = run("ftp://example.com/");                           check(rc == 1, "other protocols: exit 1")
rc, out, e = run("not a url");                                    check(rc == 3, "malformed URL is exit 3")
rc, out, e = run("--bogus", U);                                   check(rc == 2, "unknown option is exit 2")
rc, out, e = run("-V");                                           check(rc == 0 and b"vcurl" in out, "-V")
rc, out, e = run();                                               check(rc == 2 and "usage" in e, "no URL prints usage")
print("%d checks passed, %d failed" % (checks - fails, fails)); sys.exit(1 if fails else 0)
