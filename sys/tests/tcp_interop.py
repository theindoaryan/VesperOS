#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-3-Clause
"""Interop test: our TCP stack (tests/tcp_tun_test.c on a TUN device) against the REAL Linux kernel TCP. Needs root and /dev/net/tun."""
import os, sys, subprocess, threading, socket, time, hashlib, http.server, socketserver, random

BIN = "./tcp_tun_test"
ok = bad = 0
def check(c, what):
    global ok, bad
    if c: ok += 1; print("  ok    " + what)
    else: bad += 1; print("  FAIL  " + what)
def fnv(data):
    h = 14695981039346656037
    for b in data: h = ((h ^ b) * 1099511628211) & 0xFFFFFFFFFFFFFFFF
    return h

BIG = random.Random(1).randbytes(3_000_000)
SMALL = random.Random(2).randbytes(400_000)
BIGH, SMALLH = fnv(BIG), fnv(SMALL)

class H(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    def log_message(self, *a): pass
    def do_GET(self):
        data = {"/big.bin": BIG, "/small.bin": SMALL}.get(self.path.split("?")[0], BIG if self.path == "/chunked" else None)
        if self.path == "/chunked":
            self.send_response(200); self.send_header("Transfer-Encoding", "chunked"); self.send_header("Connection", "close"); self.end_headers()
            p = 0
            while p < len(SMALL):
                n = min(5000 + (p % 1777), len(SMALL) - p)
                self.wfile.write(b"%x\r\n" % n + SMALL[p:p + n] + b"\r\n"); p += n
            self.wfile.write(b"0\r\n\r\n"); return
        if data is None: self.send_error(404); return
        self.send_response(200); self.send_header("Content-Length", str(len(data))); self.send_header("Connection", "close"); self.end_headers()
        self.wfile.write(data)
class Srv(socketserver.ThreadingMixIn, http.server.HTTPServer): daemon_threads = True; allow_reuse_address = True

def start(args):
    p = subprocess.Popen([BIN] + args, stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True, bufsize=1)
    line = p.stdout.readline()
    if "READY" not in line: print("   (no READY:", line.strip(), ")"); 
    return p
def go(p):
    p.stdin.write("go\n"); p.stdin.flush()
def finish(p, timeout=150):
    try: out = p.communicate(timeout=timeout)[0]
    except subprocess.TimeoutExpired: p.kill(); out = p.communicate()[0] + "\nTIMEOUT"
    res = [l for l in out.splitlines() if l.startswith("RESULT")]
    return p.returncode, (res[-1] if res else out.strip()[-200:])
def field(res, k):
    for t in res.split():
        if t.startswith(k + "="): return t.split("=", 1)[1]

def run_get(path, loss, want_bytes, want_hash, label):
    p = start(["get", path, str(loss)])
    s = Srv(("10.77.0.1", 8000), H); th = threading.Thread(target=s.serve_forever, daemon=True); th.start()
    go(p)
    rc, res = finish(p); s.shutdown(); s.server_close()
    check(rc == 0 and field(res, "status") == "200" and int(field(res, "bytes") or 0) == want_bytes and int(field(res, "fnv") or 0) == want_hash, f"{label}: {res}")
    return res

print("[our TCP client + HTTP against Linux's TCP]")
run_get("/big.bin", 0, len(BIG), BIGH, "GET 3 MB, clean")
run_get("/chunked", 0, len(SMALL), SMALLH, "GET chunked body")
r = run_get("/small.bin", 5, len(SMALL), SMALLH, "GET 400 KB with 5% packet loss in both directions")
check(int(field(r, "retrans") or 0) > 0, "  (the loss really forced retransmissions)")

print("[our TCP server: Linux client sends 1.5 MB, half-closes, reads the echo]")
p = start(["serve-echo"])
data = random.Random(3).randbytes(1_500_000)
c = socket.create_connection(("10.77.0.2", 9000), timeout=60)
got = bytearray()
def reader():
    while True:
        b = c.recv(65536)
        if not b: break
        got.extend(b)
t = threading.Thread(target=reader); t.start()
c.sendall(data); c.shutdown(socket.SHUT_WR); t.join(120); c.close()
rc, res = finish(p)
check(rc == 0 and bytes(got) == data, f"echo through our server, Linux saw a clean FIN: {res}")

print("[we send and close first; Linux must see every byte and EOF]")
p = start(["send-close", "200000", "0"])
srv = socket.socket(); srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1); srv.bind(("10.77.0.1", 8001)); srv.listen(1)
go(p)
conn, _ = srv.accept(); buf = bytearray()
while True:
    b = conn.recv(65536)
    if not b: break
    buf.extend(b)
conn.close(); srv.close()
rc, res = finish(p)
exp = bytes((i * 31 + 7) & 255 for i in range(200000))
check(rc == 0 and bytes(buf) == exp, f"Linux received all 200000 bytes then EOF: {res}")

print("[connect to a closed port: Linux answers RST]")
p = start(["refused"]); go(p); rc, res = finish(p)
check(rc == 0 and "rc=-111" in res, f"connection refused is reported: {res}")

print("[whole chain: HTTP index + package over TCP -> SHA-256 gate -> .vpk installer -> MFS, from a repo built by the template]")
import tarfile, functools, shutil
REPO = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "repo-template", "repo")
if not os.path.isdir(os.path.join(REPO, "x86_64", "pool")): subprocess.run([os.path.join(REPO, "..", "scripts", "build-all.sh")], capture_output=True)
pkgfile = [f for f in os.listdir(os.path.join(REPO, "x86_64", "pool")) if f.startswith("hello-")][0]
with tarfile.open(os.path.join(REPO, "x86_64", "pool", pkgfile)) as tf: expect_bin = hashlib.sha256(tf.extractfile("usr/bin/hello").read()).hexdigest()
class RepoHandler(http.server.SimpleHTTPRequestHandler):
    tamper = False
    def log_message(self, *a): pass
    def translate_path(self, path): return os.path.join(REPO, path.lstrip("/").split("?")[0])
    def do_GET(self):
        if RepoHandler.tamper and self.path.endswith(".vpk"):             # corrupt one byte in the middle of the package, in transit
            data = bytearray(open(self.translate_path(self.path), "rb").read()); data[len(data) // 2] ^= 0x01
            self.send_response(200); self.send_header("Content-Length", str(len(data))); self.end_headers(); self.wfile.write(bytes(data)); return
        super().do_GET()
for tamper in (False, True):
    RepoHandler.tamper = tamper
    p = start(["vpkg", "hello"]); s = Srv(("10.77.0.1", 8000), RepoHandler); threading.Thread(target=s.serve_forever, daemon=True).start()
    go(p); rc, res = finish(p); s.shutdown(); s.server_close()
    if not tamper: check(rc == 0 and "rc=0" in res and "installed=1" in res and field(res, "binsha") == expect_bin, f"installed over HTTP; /usr/bin/hello is byte-identical to the one in the repo: {res}")
    else: check(rc != 0 and "rc=-301" in res and "installed=0" in res and field(res, "binsha") == "-", f"package corrupted in transit is REJECTED before anything is unpacked: {res}")

print(f"\n{ok} checks passed, {bad} failed")
sys.exit(1 if bad else 0)
