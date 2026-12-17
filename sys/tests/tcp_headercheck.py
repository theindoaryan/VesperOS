#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-3-Clause
"""Independent check of a TCP SYN segment emitted by net/tcp.c: field layout, flags, MSS option and the pseudo-header checksum,
re-implemented here from RFC 793 / 1071 without sharing any code with the C stack."""
import sys, struct, socket
seg = bytes.fromhex(open(sys.argv[1]).read().split()[0])
def csum(b):
    if len(b) % 2: b += b"\0"
    s = sum(struct.unpack("!%dH" % (len(b) // 2), b))
    while s >> 16: s = (s & 0xFFFF) + (s >> 16)
    return (~s) & 0xFFFF
src, dst = socket.inet_aton("10.0.0.1"), socket.inet_aton("10.0.0.2")
sport, dport, seq, ack, off, flags, win, ck, urg = struct.unpack("!HHIIBBHHH", seg[:20])
ok = True
def chk(c, w):
    global ok
    print(("  ok    " if c else "  FAIL  ") + w); ok = ok and c
chk(len(seg) == 24, "SYN is 24 bytes (20 header + MSS option)")
chk(off >> 4 == 6, "data offset = 6 words")
chk(flags == 0x02, "only SYN set")
chk(ack == 0 and urg == 0, "ack and urgent fields zero")
chk(seg[20:24] == bytes([2, 4, 0x05, 0xB4]), "MSS option kind 2 len 4 value 1460")
chk(0 < sport and dport == 80, f"ports {sport} -> {dport}")
chk(win > 0, f"window {win}")
chk(csum(src + dst + bytes([0, 6]) + struct.pack("!H", len(seg)) + seg) == 0, "checksum verifies with the independent implementation")
sys.exit(0 if ok else 1)
