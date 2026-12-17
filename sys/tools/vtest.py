#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-3-Clause
# boot VesperOS in QEMU, type commands, read the VGA text screen back:  tools/vtest.py vesperos1.iso "exec hello a b" "ls /"
import socket, subprocess, sys, time, os, re

KEYS = {' ': 'spc', '\n': 'ret', '.': 'dot', ',': 'comma', '/': 'slash', '-': 'minus', '=': 'equal', ';': 'semicolon', "'": 'apostrophe',
        '[': 'bracket_left', ']': 'bracket_right', '\\': 'backslash', '`': 'grave_accent', '\t': 'tab'}
SHIFT = {'!': '1', '@': '2', '#': '3', '$': '4', '%': '5', '^': '6', '&': '7', '*': '8', '(': '9', ')': '0', '_': 'minus', '+': 'equal',
         '"': 'apostrophe', ':': 'semicolon', '<': 'comma', '>': 'dot', '?': 'slash', '|': 'backslash', '{': 'bracket_left', '}': 'bracket_right', '~': 'grave_accent'}

class VM:
    def __init__(self, iso, extra=()):
        self.sock = '/tmp/vtest-mon-%d' % os.getpid()
        self.p = subprocess.Popen(['qemu-system-x86_64', '-cdrom', iso, '-m', '512M', '-display', 'none', '-serial', 'file:/tmp/vtest-serial.log',
                                   '-monitor', 'unix:%s,server,nowait' % self.sock, '-no-reboot', *extra], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        for _ in range(50):
            if os.path.exists(self.sock): break
            time.sleep(0.1)
        self.s = socket.socket(socket.AF_UNIX); self.s.connect(self.sock); self.s.settimeout(0.5); self._drain()
    def _drain(self):
        data = b''
        try:
            while True:
                c = self.s.recv(65536)
                if not c: break
                data += c
        except socket.timeout: pass
        return data.decode('latin1')
    def cmd(self, c, wait=0.15):
        self.s.send(c.encode() + b'\n'); time.sleep(wait); return self._drain()
    def key(self, k): self.s.send(('sendkey %s\n' % k).encode()); time.sleep(0.04)
    def type(self, text):
        for ch in text:
            if ch in KEYS: self.key(KEYS[ch])
            elif ch in SHIFT: self.key('shift-' + SHIFT[ch])
            elif ch.isupper(): self.key('shift-' + ch.lower())
            else: self.key(ch)
        self._drain()
    def screen(self, rows=25, cols=80):
        out = self.cmd('xp /%dhx 0xb8000' % (rows * cols), 0.6)
        words = []
        for line in out.splitlines():
            m = re.match(r'.*?[0-9a-f]{16}:\s+(.*)', line)
            if m: words += [int(w, 16) for w in re.findall(r'0x([0-9a-f]{4})', m.group(1))]
        lines = []
        for r in range(rows):
            row = words[r * cols:(r + 1) * cols]
            lines.append(''.join(chr(w & 0xff) if 32 <= (w & 0xff) < 127 else ' ' for w in row).rstrip())
        while lines and not lines[-1]: lines.pop()
        return '\n'.join(lines)
    def wait_for(self, text, timeout=40):
        end = time.time() + timeout
        while time.time() < end:
            s = self.screen()
            if text in s: return s
            time.sleep(1)
        return self.screen()
    def close(self):
        try: self.cmd('quit', 0.1)
        except Exception: pass
        self.p.terminate()

if __name__ == '__main__':
    vm = VM(sys.argv[1])
    try:
        vm.wait_for('Type \'help\'', 90)                      # the welcome line: the shell is up
        time.sleep(1)
        for c in sys.argv[2:]:
            vm.type(c + '\n'); time.sleep(1.5)
        print(vm.screen())
    finally:
        vm.close()
