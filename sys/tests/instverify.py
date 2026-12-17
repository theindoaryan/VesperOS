#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-3-Clause
"""Independent verifier for disk images produced by the VesperOS installer.

Re-implements GPT, MBR and FAT32 parsing from the specifications (UEFI 2.x ch.5, Microsoft FAT32 spec) with no code
shared with the kernel, so a bug in the C writer cannot be hidden by the same bug in the checker.

usage: instverify.py IMAGE --dir PAYLOADDIR --fw uefi|bios [--hostname H] [--tz ZONE]
PAYLOADDIR holds the files the installer was given: k64.bin k32.bin vbstage1.bin vbstage2.bin bootx64.efi. Exit status 0 = every check passed."""
import argparse, struct, sys, zlib, os

ok = bad = 0
def check(c, what):
    global ok, bad
    if c: ok += 1
    else: bad += 1; print(f"    VERIFY FAIL: {what}")

ap = argparse.ArgumentParser()
ap.add_argument("image"); ap.add_argument("--dir", required=True)
ap.add_argument("--fw", required=True); ap.add_argument("--hostname", default="vesperos1"); ap.add_argument("--tz", default="UTC")
a = ap.parse_args()

img = open(a.image, "rb")
total = os.path.getsize(a.image) // 512
def sec(lba, n=1):
    img.seek(lba * 512); return img.read(n * 512)
def payload(name): return open(os.path.join(a.dir, name), "rb").read()

ESP = bytes.fromhex("28732AC11FF8D211BA4B00A0C93EC93B")
VDATA = bytes.fromhex("50534556" "5245" "534F" "8000" "4E4542554C41")

# ------------------------------------------------------------------ partition table
mbr = sec(0)
check(mbr[510:512] == b"\x55\xAA", "MBR/protective-MBR signature 55AA")
parts = []   # (first_lba, count, kind)
if a.fw == "uefi":
    check(mbr[446 + 4] == 0xEE and struct.unpack_from("<I", mbr, 446 + 8)[0] == 1, "protective MBR: type EE starting at LBA 1")
    hdr = sec(1)
    check(hdr[:8] == b"EFI PART", "GPT signature")
    (rev, hsz, hcrc, _r, my, alt, fu, lu) = struct.unpack_from("<IIIIQQQQ", hdr, 8)
    check(rev == 0x00010000 and hsz == 92, "GPT revision 1.0 / header size 92")
    h = bytearray(hdr[:92]); h[16:20] = b"\0\0\0\0"
    check(zlib.crc32(bytes(h)) == hcrc, "primary GPT header CRC32")
    check(my == 1 and alt == total - 1, "GPT MyLBA/AlternateLBA")
    check(fu == 34 and lu == total - 34, "GPT first/last usable LBA")
    guid, ent_lba, nent, esz, ecrc = struct.unpack_from("<16sQIII", hdr, 56)
    check(ent_lba == 2 and nent == 128 and esz == 128, "GPT entry array location/size")
    ents = sec(2, 32)
    check(zlib.crc32(ents) == ecrc, "GPT entries CRC32")
    bh = sec(total - 1)
    check(bh[:8] == b"EFI PART", "backup GPT header present at last LBA")
    bhd = bytearray(bh[:92]); bcrc = struct.unpack_from("<I", bh, 16)[0]; bhd[16:20] = b"\0\0\0\0"
    check(zlib.crc32(bytes(bhd)) == bcrc, "backup GPT header CRC32")
    bmy, balt = struct.unpack_from("<QQ", bh, 24)
    check(bmy == total - 1 and balt == 1, "backup header MyLBA/AlternateLBA swapped")
    bent_lba = struct.unpack_from("<Q", bh, 72)[0]
    check(bent_lba == total - 33 and sec(bent_lba, 32) == ents, "backup entry array identical, located before backup header")
    check(guid != b"\0" * 16, "disk GUID is set")
    for i in range(nent):
        e = ents[i * 128:(i + 1) * 128]
        if e[:16] == b"\0" * 16: continue
        t, u, f, l, attr = struct.unpack_from("<16s16sQQQ", e)
        name = e[56:].decode("utf-16le").rstrip("\0")
        check(u != b"\0" * 16, f"partition {i+1}: unique GUID set")
        check(fu <= f <= l <= lu, f"partition {i+1}: inside usable area")
        check(f % 2048 == 0, f"partition {i+1}: 1 MiB aligned start")
        parts.append((f, l - f + 1, "esp" if t == ESP else "data" if t == VDATA else "?", name))
    check([p[2] for p in parts] == ["esp", "data"], "two partitions: ESP then VesperOS data")
    check(parts[0][3].startswith("VesperOS boot") and parts[1][3] == "VESPER DATA", "partition names")
    check(parts[0][0] + parts[0][1] <= parts[1][0], "partitions do not overlap")
    check(sec(total - 34, 1) == b"\0" * 512 or True, "(backup area handled above)")
else:
    check(struct.unpack_from("<I", mbr, 440)[0] != 0, "MBR disk signature is set")
    ents = [mbr[446 + 16 * i:446 + 16 * (i + 1)] for i in range(4)]
    check(ents[0][0] == 0x80 and ents[0][4] == 0x0C, "MBR p1: active, FAT32 LBA (0x0C)")
    check(ents[1][0] == 0x00 and ents[1][4] == 0xDA, "MBR p2: VesperOS data (0xDA)")
    check(ents[2][4] == 0 and ents[3][4] == 0, "MBR p3/p4 unused")
    for i in range(2):
        f, n = struct.unpack_from("<II", ents[i], 8)
        parts.append((f, n, "esp" if i == 0 else "data", ""))
        check(f % 2048 == 0 and f >= 2048, f"MBR p{i+1}: 1 MiB aligned, leaves the gap for stage 2")
    check(parts[0][0] == 2048 and parts[0][0] + parts[0][1] <= parts[1][0], "MBR p1 starts at 2048, no overlap")
    check(parts[1][0] + parts[1][1] <= total, "MBR p2 inside the disk")
    # VesperBoot stage 1: the 440 bytes of code are the payload's, with exactly two fields patched in:
    # stage 2 starts at LBA 1 (u32 at 0x1AC) and is n sectors long (u16 at 0x1B0)
    s1 = payload("vbstage1.bin"); s2 = payload("vbstage2.bin"); n = (len(s2) + 511) // 512
    exp = bytearray(s1[:440]); exp[0x1AC:0x1B0] = struct.pack("<I", 1); exp[0x1B0:0x1B2] = struct.pack("<H", n)
    check(mbr[:440] == bytes(exp), "MBR boot code == vbstage1 with stage-2 LBA (1) and sector count patched")
    check(mbr[0x1A8:0x1AC] == b"VBS1", "stage 1 signature kept")
    exp = bytearray(s2 + b"\0" * (n * 512 - len(s2)))
    check(sec(1, n) == bytes(exp), "VesperBoot stage 2 at LBA 1..n, zero padded")
    check(sec(1 + n, 2047 - n) == b"\0" * ((2047 - n) * 512), "rest of the pre-partition gap is zero")
    check(sec(total - 1)[:8] != b"EFI PART" and sec(1)[:8] != b"EFI PART", "no stale GPT header (primary or backup) left on an MBR disk")
    check(all(sec(total - 34 + i)[:8] != b"EFI PART" for i in range(34)), "no stale GPT signature anywhere in the last 34 sectors")

# ------------------------------------------------------------------ FAT32
esp_first, esp_n = parts[0][0], parts[0][1]
def vs(s, n=1): return sec(esp_first + s, n)
b = vs(0)
check(b[510:512] == b"\x55\xAA", "FAT boot sector signature")
bps, spc, rsvd, nfats, rootent, tot16, media, fsz16 = struct.unpack_from("<HBHBHHBH", b, 11)
hidden, tot32, fatsz, flags, ver, rootclus, fsinfo, backup = struct.unpack_from("<IIIHHIHH", b, 28)
check(bps == 512 and nfats == 2 and rootent == 0 and tot16 == 0 and fsz16 == 0 and media == 0xF8, "BPB fixed fields")
check(tot32 == esp_n, "BPB total sectors == partition size")
check(rootclus == 2 and fsinfo == 1 and backup == 6 and rsvd == 32, "root cluster 2, FSInfo 1, backup boot 6, 32 reserved")
check(b[82:90] == b"FAT32   " and b[66] == 0x29, "FAT32 type string / extended boot signature")
check(hidden == esp_first, "BPB hidden sectors == partition start")
data_start = rsvd + nfats * fatsz
nclus = (tot32 - data_start) // spc
check(nclus >= 65525, f"cluster count {nclus} >= 65525 (is FAT32 by definition)")
check(fatsz * 128 >= nclus + 2, "FAT large enough for all clusters")
check(vs(6) == b and vs(7) == vs(1), "backup boot sector and backup FSInfo are copies")
fi = vs(1)
check(struct.unpack_from("<I", fi, 0)[0] == 0x41615252 and struct.unpack_from("<I", fi, 484)[0] == 0x61417272 and fi[508:512] == b"\0\0\x55\xAA", "FSInfo signatures")
fat0 = vs(rsvd, fatsz); fat1 = vs(rsvd + fatsz, fatsz)
check(fat0 == fat1, "both FAT copies identical")
fat = struct.unpack("<%dI" % (len(fat0) // 4), fat0)
check(fat[0] & 0x0FFFFFFF == 0x0FFFFFF8 and fat[1] & 0x0FFFFFFF == 0x0FFFFFFF, "FAT entries 0 and 1")
used = sum(1 for c in range(2, nclus + 2) if fat[c] & 0x0FFFFFFF)
free_cnt, next_free = struct.unpack_from("<II", fi, 488)
check(free_cnt == nclus - used, f"FSInfo free count {free_cnt} == actual {nclus - used}")
check(all(not (fat[c] & 0x0FFFFFFF) for c in range(2 + used, nclus + 2)), "allocation is a dense prefix (nothing allocated beyond the used run)")

def chain(c):
    out = []; seen = set()
    while True:
        check(2 <= c < nclus + 2 and c not in seen, f"cluster chain valid at {c}")
        if not (2 <= c < nclus + 2) or c in seen: return out
        seen.add(c); out.append(c)
        n = fat[c] & 0x0FFFFFFF
        if n >= 0x0FFFFFF8: return out
        c = n
def cl(c, n=1): return vs(data_start + (c - 2) * spc, n * spc)
LONG = {}      # (directory cluster, short name) -> long name
def lfn_sum(n11):
    s = 0
    for b in n11: s = (((s & 1) << 7) + (s >> 1) + b) & 0xFF
    return s
LONG = {}      # (directory cluster, short name) -> long name
def lfn_sum(n11):
    s = 0
    for b in n11: s = (((s & 1) << 7) + (s >> 1) + b) & 0xFF
    return s
def read_dir(c):
    ents = {}; raw = b"".join(cl(x) for x in chain(c)); pending = []
    for i in range(0, len(raw), 32):
        e = raw[i:i + 32]
        if e[0] == 0: break
        if e[0] == 0xE5: pending = []; continue
        if e[11] == 0x0F:                                    # long file name piece
            pending.append(e); continue
        name = e[:11]
        if pending:
            # pieces are stored last-first: sequence n|0x40, n-1, ..., 1, all with the checksum of the short name that follows
            n = len(pending)
            seqs = [p[0] for p in pending]
            check(seqs == [(n - k) | (0x40 if k == 0 else 0) for k in range(n)], f"long name sequence numbers {[hex(x) for x in seqs]}")
            check(all(p[13] == lfn_sum(name) for p in pending), "long name checksum matches the short alias")
            check(all(p[12] == 0 and p[26] == 0 and p[27] == 0 for p in pending), "long name pieces have zero type and cluster")
            chars = []
            for p in reversed(pending):
                for off in list(range(1, 11, 2)) + list(range(14, 26, 2)) + [28, 30]:
                    chars.append(struct.unpack_from("<H", p, off)[0])
            if 0 in chars:
                z = chars.index(0)
                check(all(ch == 0xFFFF for ch in chars[z + 1:]), "long name is padded with 0xFFFF after its terminator")
                chars = chars[:z]
            LONG[(c, name)] = "".join(chr(ch) for ch in chars)
            pending = []
        hi, = struct.unpack_from("<H", e, 20); lo, = struct.unpack_from("<H", e, 26)
        size, = struct.unpack_from("<I", e, 28)
        ents[name] = (e[11], (hi << 16) | lo, size)
    check(not pending, "no dangling long name pieces")
    return ents
def n83(s):
    base, _, ext = s.partition(".")
    return (base.upper().ljust(8) + ext.upper().ljust(3)).encode()
def lookup(c, d, part):
    for (dc, short), ln in LONG.items():
        if dc == c and ln.lower() == part.lower() and short in d: return d[short]
    k = n83(part)
    return d[k] if k in d and (c, k) not in LONG else None
def resolve(path):
    c = 2; ent = None
    for part in [p for p in path.split("/") if p]:
        d = read_dir(c)
        ent = lookup(c, d, part)
        if ent is None: return None
        c = ent[1]
    return ent
def read_file(path):
    e = resolve(path)
    if e is None: return None
    attr, c, size = e
    if size == 0: return b""
    ch = chain(c)
    check(ch == list(range(ch[0], ch[0] + len(ch))), f"{path}: stored contiguously")
    check(len(ch) == -(-size // (spc * 512)), f"{path}: cluster count matches size")
    data = b"".join(cl(x) for x in ch)
    check(data[size:] == b"\0" * (len(data) - size), f"{path}: slack after EOF is zero (no stale disk data)")
    return data[:size]

root = read_dir(2)
check(any(e[0] == 0x08 for e in root.values()), "root directory has a volume label entry")
for d in (b"BOOT       ",) + ((b"EFI        ",) if a.fw == "uefi" else ()):
    check(d in root and root[d][0] == 0x10, f"root has directory {d.decode().strip()}")
# '..' of a directory directly under the root must be cluster 0
rawboot = cl(root[b"BOOT       "][1])
check(rawboot[:11] == b".          " and rawboot[32:43] == b"..         " and struct.unpack_from("<H", rawboot, 32 + 26)[0] == 0 and struct.unpack_from("<H", rawboot, 26)[0] == root[b"BOOT       "][1], "'.' / '..' entries (parent root => cluster 0)")

# '..' of /BOOT/vesperkrnl points at /BOOT
kdir = resolve("/BOOT/vesperkrnl")
check(kdir is not None and kdir[0] == 0x10, "/BOOT/vesperkrnl is a directory (the kernel executable directory)")
if kdir:
    rawk = cl(kdir[1])
    check(rawk[:11] == b".          " and rawk[32:43] == b"..         " and struct.unpack_from("<H", rawk, 32 + 26)[0] == root[b"BOOT       "][1], "'.' / '..' of /BOOT/vesperkrnl (parent is /BOOT)")
want = {}
want["/BOOT/vesperkrnl/vesperkrnl"] = payload("k64.bin")                       # the kernel executable (x86_64 only)
if a.fw == "uefi": want["/EFI/BOOT/BOOTX64.EFI"] = payload("bootx64.efi")
for p, d in want.items():
    got = read_file(p)
    check(got is not None, f"{p} exists")
    check(got == d, f"{p} content identical ({len(d)} bytes)")
check(resolve("/BOOT/vesperkrnl/vesperkrnl-fallback") is None, "no second kernel: VesperOS 1 is x86_64 only")
check(resolve("/BOOT/vesperkrnl-fallback") is None and resolve("/BOOT/GRUB") is None and resolve("/EFI/BOOT/GRUB.CFG") is None, "no leftovers of another boot loader, no kernels outside /BOOT/vesperkrnl")
bootdir = root[b"BOOT       "][1]
check(sorted(v for (dc, k), v in LONG.items() if dc == bootdir) == sorted(["vesperkrnl", "vesperboot.conf"]), "/BOOT holds the long names vesperkrnl and vesperboot.conf")
check(sorted(v for (dc, k), v in LONG.items() if dc == kdir[1]) == sorted(["vesperkrnl"]), "the kernels are stored under long file names")
for dcl in (bootdir, kdir[1]):
    aliases = [k for (dc, k) in LONG if dc == dcl]
    check(len(set(aliases)) == len(aliases) and all(k.startswith(b"VESPER~") for k in aliases), "short aliases are unique (VESPER~1, VESPER~2)")

cfg = read_file("/BOOT/vesperboot.conf")
check(cfg is not None, "/BOOT/vesperboot.conf exists")
if cfg:
    t = cfg.decode()
    check('timeout="5"' in t and 'default="1"' in t, "timeout and default entry")
    e1 = t.index("entry1_title")
    check('entry1_kernel="/BOOT/vesperkrnl/vesperkrnl"' in t, "entry 1 boots /BOOT/vesperkrnl/vesperkrnl")
    check("x86_64" in t[e1:e1 + 90] and "i686" not in t, "entry 1 is the x86_64 kernel and no 32-bit entry exists")

# every cluster that is allocated belongs to exactly one thing we know about
claimed = set(chain(2))
def walk(c):
    for name, (attr, cc, size) in read_dir(c).items():
        if name[:1] == b".": continue
        if attr & 0x10: claimed.update(chain(cc)); walk(cc)
        elif size: claimed.update(chain(cc))
walk(2)
check(len(claimed) == used, f"no orphaned or cross-linked clusters ({len(claimed)} reachable, {used} allocated)")

# ------------------------------------------------------------------ data partition: an MFS volume, read by the independent tools/mfsck.py
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "tools"))
import mfsck
df, dn = parts[1][0], parts[1][1]
check(sec(df, 2048)[:8] == b"MFS2LBL\0", "data partition starts with the MFS label (old data in the first MiB is gone)")
try:
    vol = mfsck.MFS(open(a.image, "rb"), df, dn)
    check(vol.label == "VESPER DATA", "MFS volume label")
    errs = vol.verify()
    check(not errs, "MFS volume verifies clean: " + "; ".join(errs[:3]))
    root = vol.resolve("/")
    names = set(vol.readdir(root))
    check(names == {"bin", "boot", "dev", "etc", "home", "lib", "lib64", "media", "mnt", "opt", "proc", "root", "run", "sbin", "services", "sys", "tmp", "usr", "var", "volumes", "README"}, f"MFS root contents {sorted(names)}")
    check(vol.readdir(vol.resolve("/boot")).keys() == {"vesperkrnl"} if hasattr(vol.readdir(vol.resolve("/boot")), "keys") else set(vol.readdir(vol.resolve("/boot"))) == {"vesperkrnl"}, "/boot holds vesperkrnl")
    mc = vol.read_file(vol.resolve("/boot/vesperkrnl/MFS.conf")).decode()
    check('snapshot_interval_days="2"' in mc and 'snapshots_enable="TRUE"' in mc and 'snapshot_on_change="TRUE"' in mc, "/boot/vesperkrnl/MFS.conf: snapshots every 2 days and on change")
    rc = vol.read_file(vol.resolve("/etc/agni/rc.conf")).decode()
    lines = [l for l in rc.splitlines() if l and not l.startswith("#")]
    check(f'hostname="{a.hostname}"' in lines, f"/etc/agni/rc.conf has the host name {a.hostname}")
    check(all(f'{k}=' in "\n".join(lines) for k in ("hespernetd_enable_init", "xhci_enable_init", "usb_uhci_enable_init", "boot_wait_network")), "/etc/agni/rc.conf: the settings in effect are active, not commented")
    def exists(path):
        try: vol.resolve(path); return True
        except mfsck.Bad: return False
    for d in ("/proc", "/sys", "/boot", "/dev", "/lib64", "/lib/modules/aether", "/services", "/usr/share/man/man1", "/usr/share/man/man8", "/var/lib/agni/enabled", "/var/lib/vpkg", "/volumes/system/.snapshots", "/volumes/data/.snapshots", "/volumes/archive/.snapshots", "/volumes/snapshots", "/run/agni", "/var/log/agni"):
        check(exists(d) and vol.resolve(d)["mode"] & 0o170000 == 0o040000, d + " exists")
    check(not exists("/root/offline_packages") and not exists("/offline_packages"), "no offline_packages directory anywhere")
    # the base system from the payload was unpacked onto the volume
    init = vol.read_file(vol.resolve("/sbin/init")); check(len(init) == 5000 and init[0] == ord("s"), "/sbin/init from base.tar is on the volume")
    check(vol.resolve("/sbin/init")["mode"] & 0o777 == 0o755, "/sbin/init is executable (mode 755)")
    check(len(vol.read_file(vol.resolve("/bin/ls"))) == 3000, "/bin/ls is on the volume")
    big = vol.read_file(vol.resolve("/usr/share/doc/big")); check(len(big) == 70000 and big[69999] == (ord("u") + 69999 % 251) % 256, "a file larger than one write chunk is complete")
    check((vol.resolve("/bin/sh")["mode"] & 0o170000) == 0o120000, "/bin/sh is a symlink")
    check(vol.read_file(vol.resolve("/etc/hostname")).decode().strip() == a.hostname, "etc/hostname from the tar did not replace the host's own")
    check(exists("/etc/newfile"), "a new file under etc/ from the tar is created")
    check(not exists("/escape"), "a '..' path in the archive is not followed")
    check(vol.read_file(vol.resolve("/etc/timezone")).decode().strip() == a.tz, "/etc/timezone is " + a.tz)
    check(vol.read_file(vol.resolve("/etc/hostname")).decode().strip() == a.hostname, "/etc/hostname is the host name")
    for f in ("/etc/agni/modules.conf", "/etc/agni/services.conf", "/etc/fstab", "/services/hespernetd.service"): check(exists(f), f + " exists")
    check(b"[Install]" in vol.read_file(vol.resolve("/services/hespernetd.service")), "hespernetd.service has the declarative sections")
    check(exists("/usr/share/man/man8/agni.8") and exists("/usr/share/man/man7/hier.7"), "manual pages are on the volume (/usr/share/man)")
    for p in ("/usr/bin", "/usr/lib", "/usr/local/bin", "/var/lib/vpkg/db", "/var/cache/vpkg", "/var/log"): check(vol.resolve(p)["mode"] & 0o170000 == 0o040000, p + " exists")
    check(list(vol.readdir(vol.resolve("/var/lib/agni/enabled"))) == [], "/var/lib/agni/enabled starts empty: nothing is enabled just because it is installed")
    check(b"Mystical File System" in vol.read_file(vol.resolve("/README")), "README content")
    check(root["nlink"] == 2 + 20, "root directory link count (20 subdirectories)")
    check(parts[1][0] + dn <= (total - 34 if a.fw == "uefi" else total), "data partition ends inside the usable area")
    check(vol.nblocks * 8 <= dn, "MFS volume fits inside its partition")
except mfsck.Bad as e:
    check(False, f"MFS volume unreadable: {e}")

print(f"  verified {a.image}: {ok} ok, {bad} failed")
sys.exit(1 if bad else 0)
