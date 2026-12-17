// SPDX-License-Identifier: BSD-3-Clause
/* Host-side tests for the storage stack: block layer, AHCI driver, NVMe driver, FAT32/GPT/MBR writers and the
 * installer, all running the REAL kernel code against simulated controllers.
 *
 * The simulators (below) model the controller side at register level and *enforce* the rules the specs put on
 * software: alignment of the command list / FIS / queues, PRP validity, phase tags, doorbell order, 32-bit DMA
 * limits, odd data addresses ... A driver that breaks a rule fails here instead of "working" because the test
 * double was forgiving. They cannot prove the drivers match a real chip's quirks: that needs hardware.
 *
 * The installer tests write whole disk images to /tmp and then run tests/instverify.py, which re-parses them with
 * an independent implementation (no code shared with the kernel). Build/run: make test-storage */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <stdint.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/mman.h>
#include "../drivers/blk.h"
#include "../drivers/pci.h"
#include "../drivers/ahci.h"
#include "../drivers/nvme.h"
#include "../drivers/hwio.h"
#include "../kernel/diskfmt.h"
#include "../kernel/installer.h"
#include "../kernel/mfsfs.h"

static int n_pass = 0, n_fail = 0;
static void check(int ok, const char *what, int line) { if (ok) n_pass++; else { n_fail++; printf("  FAIL (line %d): %s\n", line, what); } }
#define CHECK(c) check((c), #c, __LINE__)

void ahci_test_reset(void);
void nvme_test_reset(void);

/* ------------------------------------------------------------------ stubs for kernel services */
static u32 fake_ms = 0;
u32 net_time_ms(void) { return ++fake_ms; }
void dbg_puts(const char *s) { (void)s; }
static u32 ent_ctr = 1;
u32 df_test_entropy(void) { return ent_ctr++ * 2654435761u; }

/* strict k_snprintf: the kernel's supports only %s %d %u %x %c %%, no flags/width. Anything else aborts the test. */
int k_snprintf(char *buf, size_t n, const char *fmt, ...) {
    for (const char *p = fmt; *p; p++) if (*p == '%') {
        p++;
        if (!strchr("sduxc%", *p)) { printf("FATAL: unsupported format '%%%c' in \"%s\"\n", *p, fmt); exit(2); }
    }
    va_list ap; va_start(ap, fmt);
    int r = vsnprintf(buf, n, fmt, ap);
    va_end(ap);
    return r;
}

/* ------------------------------------------------------------------ fake PCI */
typedef struct { pci_device_t d; u32 bar[6]; } fakepci_t;
static fakepci_t fp[4]; static int nfp = 0;
int pci_device_count(void) { return nfp; }
const pci_device_t *pci_device_at(int i) { return (i >= 0 && i < nfp) ? &fp[i].d : NULL; }
u32 pci_config_read32(u8 b, u8 s, u8 f, u8 off) {
    for (int i = 0; i < nfp; i++) if (fp[i].d.bus == b && fp[i].d.slot == s && fp[i].d.func == f && off >= 0x10 && off <= 0x24) return fp[i].bar[(off - 0x10) / 4];
    return 0;
}
static u16 pci_cmd = 0;
u16 pci_config_read16(u8 b, u8 s, u8 f, u8 off) { (void)b; (void)s; (void)f; (void)off; return pci_cmd; }
void pci_config_write16(u8 b, u8 s, u8 f, u8 off, u16 v) { (void)b; (void)s; (void)f; if (off == 4) pci_cmd = v; }
volatile void *mmio_map(u64 phys, u64 len) { (void)len; return (volatile void *)(uintptr_t)phys; }

/* ------------------------------------------------------------------ simulated disk (sparse file-backed) */
typedef struct { u8 *mem; u64 sectors; int fd; char path[64]; } simdisk_t;
static simdisk_t make_disk(const char *path, u64 sectors) {
    simdisk_t d; memset(&d, 0, sizeof d);
    snprintf(d.path, sizeof d.path, "%s", path);
    d.fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0644);
    if (d.fd < 0 || ftruncate(d.fd, (off_t)(sectors * 512)) != 0) { perror("disk"); exit(2); }
    d.mem = mmap(NULL, sectors * 512, PROT_READ | PROT_WRITE, MAP_SHARED, d.fd, 0);
    if (d.mem == MAP_FAILED) { perror("mmap"); exit(2); }
    d.sectors = sectors;
    return d;
}
static void free_disk(simdisk_t *d) { munmap(d->mem, d->sectors * 512); close(d->fd); }

/* ================================================================== AHCI simulator */
static u8 ah_regs[0x2000] __attribute__((aligned(4096)));
static struct {
    simdisk_t *disk; int s64a; int hang; u64 fail_lba; int cmds, violations; char model[41];
} ah;
#define PX(n, off) (*(u32 *)(ah_regs + 0x100 + 0x80 * (n) + (off)))
static u32 *ahr(u32 off) { return (u32 *)(ah_regs + off); }

static void ah_setup(simdisk_t *disk, int s64a) {
    memset(ah_regs, 0, sizeof ah_regs);
    memset(&ah, 0, sizeof ah);
    ah.disk = disk; ah.s64a = s64a; ah.fail_lba = ~0ull;
    snprintf(ah.model, sizeof ah.model, "VESPER TEST SATA SSD");
    *ahr(0x00) = (s64a ? 1u << 31 : 0) | (31u << 8) | 3;          /* CAP: NCS=32 slots, 4 ports */
    *ahr(0x04) = 0;                                               /* GHC: AE clear, the driver must set it */
    *ahr(0x0C) = 0x0A;                                            /* PI: ports 1 and 3 */
    *ahr(0x10) = 0x00010301;
    PX(1, 0x28) = 0x113; PX(1, 0x24) = 0x101; PX(1, 0x20) = 0x50;                       /* the SATA disk */
    PX(3, 0x28) = 0x113; PX(3, 0x24) = 0xEB140101; PX(3, 0x20) = 0x50;                  /* an ATAPI drive: must be ignored */
    uintptr_t a = (uintptr_t)ah_regs;
    if (a >> 32) { printf("FATAL: test registers above 4 GiB (%p)\n", (void *)a); exit(2); }
    nfp = 1; memset(&fp[0], 0, sizeof fp[0]);
    fp[0].d.class_code = 1; fp[0].d.subclass = 6; fp[0].d.prog_if = 1; fp[0].bar[5] = (u32)a;
    pci_cmd = 0;
}

static u32 rd32p(const u8 *p) { u32 v; memcpy(&v, p, 4); return v; }
static void ah_complete_error(int pn) { PX(pn, 0x10) |= 1u << 30; PX(pn, 0x20) = 0x51; *(u32 *)(ah_regs + 0x100 + 0x80 * pn + 0x38) = 0; }

static void ah_process(int pn) {
    u32 clb = PX(pn, 0x00), fb = PX(pn, 0x08);
    if ((clb & 1023) || (fb & 255) || !clb || !fb) { ah.violations++; printf("  sim: bad CLB/FB alignment %x %x\n", clb, fb); return; }
    if (!(PX(pn, 0x18) & 1)) { ah.violations++; printf("  sim: command issued with ST=0\n"); return; }
    const u8 *hdr = (const u8 *)(uintptr_t)clb;
    u32 dw0 = rd32p(hdr), ctba = rd32p(hdr + 8);
    u64 ctbau = rd32p(hdr + 12);
    if ((ctba & 127) || !ctba) { ah.violations++; printf("  sim: bad CTBA %x\n", ctba); return; }
    const u8 *ct = (const u8 *)(uintptr_t)(((u64)ctbau << 32) | ctba);
    if ((dw0 & 31) != 5 || ct[0] != 0x27 || !(ct[1] & 0x80)) { ah.violations++; printf("  sim: bad FIS header\n"); return; }
    int write = (dw0 >> 6) & 1, prdtl = dw0 >> 16;
    u8 cmd = ct[2];
    u64 lba = (u64)ct[4] | ((u64)ct[5] << 8) | ((u64)ct[6] << 16) | ((u64)ct[8] << 24) | ((u64)ct[9] << 32) | ((u64)ct[10] << 40);
    u32 count = ct[12] | (ct[13] << 8);
    u8 *data = NULL; u32 bytes = 0;
    if (prdtl) {
        const u8 *prd = ct + 0x80;
        u64 addr = (u64)rd32p(prd) | ((u64)rd32p(prd + 4) << 32);
        bytes = (rd32p(prd + 12) & 0x3FFFFF) + 1;
        if (addr & 1) { ah.violations++; printf("  sim: odd data address\n"); ah_complete_error(pn); return; }
        if (!ah.s64a && (addr >> 32 || (addr + bytes - 1) >> 32)) { ah.violations++; printf("  sim: DMA above 4GiB on a 32-bit controller\n"); ah_complete_error(pn); return; }
        data = (u8 *)(uintptr_t)addr;
    }
    ah.cmds++;
    if (ah.hang) return;                                          /* never completes */
    if (cmd == 0xEC) {
        if (!data || bytes != 512) { ah.violations++; ah_complete_error(pn); return; }
        u16 id[256]; memset(id, 0, sizeof id);
        for (int i = 0; i < 20; i++) id[27 + i] = (u16)(((i * 2 < (int)strlen(ah.model) ? ah.model[i * 2] : ' ') << 8) | (i * 2 + 1 < (int)strlen(ah.model) ? ah.model[i * 2 + 1] : ' '));
        const char *sn = "SN0000SIM1          "; for (int i = 0; i < 10; i++) id[10 + i] = (u16)((sn[i * 2] << 8) | sn[i * 2 + 1]);
        id[83] = 1u << 10; id[106] = 0x4000;
        for (int i = 0; i < 4; i++) id[100 + i] = (u16)(ah.disk->sectors >> (16 * i));
        memcpy(data, id, 512);
    } else if (cmd == 0x25 || cmd == 0x35) {
        if (count == 0) count = 65536;
        if (ct[7] != 0x40 || (cmd == 0x35) != write || bytes != count * 512 || lba + count > ah.disk->sectors) { ah.violations++; printf("  sim: bad RW command\n"); ah_complete_error(pn); return; }
        if (ah.fail_lba >= lba && ah.fail_lba < lba + count) { ah_complete_error(pn); return; }
        if (write) memcpy(ah.disk->mem + lba * 512, data, bytes); else memcpy(data, ah.disk->mem + lba * 512, bytes);
    } else if (cmd != 0xEA) { ah.violations++; ah_complete_error(pn); return; }
    PX(pn, 0x38) = 0;                                            /* CI cleared: done */
}

/* ================================================================== NVMe simulator */
static u8 nv_regs[0x2000] __attribute__((aligned(4096)));
static struct {
    simdisk_t *disk; u32 lbads; int hang; u64 fail_lba; int violations, ioq_created, cmds;
    u64 sq_base[2], cq_base[2]; u32 sq_size[2], cq_size[2], sq_head[2], cq_tail[2], phase[2]; int sq_ok[2], cq_ok[2];
    int no_ns_list;
} nv;
static u32 *nvr(u32 off) { return (u32 *)(nv_regs + off); }

static void nv_setup(simdisk_t *disk, u32 lbads) {
    memset(nv_regs, 0, sizeof nv_regs);
    memset(&nv, 0, sizeof nv);
    nv.disk = disk; nv.lbads = lbads; nv.fail_lba = ~0ull;
    *nvr(0x00) = 0x3FF | (2u << 24);                              /* CAP.MQES = 1023, TO = 2 (1 s) */
    *nvr(0x04) = (1u << 5);                                       /* CAP.CSS bit 0 of byte -> NVM command set (bit 37) */
    *nvr(0x08) = 0x00010400;
    uintptr_t a = (uintptr_t)nv_regs;
    nfp = 1; memset(&fp[0], 0, sizeof fp[0]);
    fp[0].d.class_code = 1; fp[0].d.subclass = 8; fp[0].d.prog_if = 2;
    fp[0].bar[0] = (u32)(a & ~0xFul) | 0x4;                       /* 64-bit memory BAR */
    fp[0].bar[1] = (u32)(a >> 32);
    pci_cmd = 0;
}

static int nv_prp_walk(u64 prp1, u64 prp2, u32 bytes, u8 *buf, int to_host) {
    u32 off = (u32)(prp1 & 4095), done = 0;
    u32 first = 4096 - off; if (first > bytes) first = bytes;
    u8 *dst = (u8 *)(uintptr_t)prp1;
    if (to_host) memcpy(dst, buf, first); else memcpy(buf, dst, first);
    done = first;
    u32 rem = bytes - done;
    if (!rem) return 0;
    if (rem <= 4096) {
        if (prp2 & 4095) return -1;
        if (to_host) memcpy((void *)(uintptr_t)prp2, buf + done, rem); else memcpy(buf + done, (void *)(uintptr_t)prp2, rem);
        return 0;
    }
    if (prp2 & 4095) return -1;                                   /* list page must be page aligned */
    u32 npg = (rem + 4095) / 4096;
    if (npg > 512) return -1;
    const u64 *list = (const u64 *)(uintptr_t)prp2;
    for (u32 i = 0; i < npg; i++) {
        u64 e = list[i];
        if (e & 4095) return -1;                                  /* every list entry must be page aligned */
        u32 n = rem > 4096 ? 4096 : rem;
        if (to_host) memcpy((void *)(uintptr_t)e, buf + done, n); else memcpy(buf + done, (void *)(uintptr_t)e, n);
        done += n; rem -= n;
    }
    return 0;
}

static void nv_post(int q, u32 cid, u32 dw0, u32 status) {
    u8 *cqe = (u8 *)(uintptr_t)nv.cq_base[q] + 16 * nv.cq_tail[q];
    u32 d[4] = { dw0, 0, nv.sq_head[q] | ((u32)q << 16), cid | (nv.phase[q] << 16) | (status << 17) };
    memcpy(cqe, d, 12);
    memcpy(cqe + 12, &d[3], 4);                                   /* dw3 (carries the phase bit) written last */
    if (++nv.cq_tail[q] == nv.cq_size[q]) { nv.cq_tail[q] = 0; nv.phase[q] ^= 1; }
}

static void nv_exec(int q, const u32 *s) {
    u32 opc = s[0] & 0xFF, cid = s[0] >> 16;
    u64 prp1 = (u64)s[6] | ((u64)s[7] << 32), prp2 = (u64)s[8] | ((u64)s[9] << 32);
    nv.cmds++;
    if (nv.hang && q == 1) return;
    if (q == 0) {
        if (opc == 0x06) {
            u8 *p = (u8 *)(uintptr_t)prp1;
            if (prp1 & 4095) { nv.violations++; nv_post(0, cid, 0, 0x2); return; }
            memset(p, 0, 4096);
            u32 cns = s[10] & 0xFF;
            if (cns == 1) {
                memset(p + 4, ' ', 20); memcpy(p + 4, "NVSIM0001", 9);
                memset(p + 24, ' ', 40); memcpy(p + 24, "VESPER TEST NVME SSD", 20);
                p[77] = 4; p[516] = 1;                           /* MDTS = 2^4 pages = 64 KiB, NN = 1 */
            } else if (cns == 2) {
                if (nv.no_ns_list) { nv_post(0, cid, 0, 0x2); return; }
                if (s[1] == 0) p[0] = 1;
            } else if (cns == 0) {
                if (s[1] != 1) { nv_post(0, cid, 0, 0xB); return; }
                u64 n = nv.disk->sectors * 512 >> nv.lbads;
                memcpy(p, &n, 8); memcpy(p + 8, &n, 8);
                p[25] = 0; p[26] = 0;
                u32 lbaf = nv.lbads << 16; memcpy(p + 128, &lbaf, 4);
            }
            nv_post(0, cid, 0, 0);
        } else if (opc == 0x09) {
            nv_post(0, cid, 0, 0);
        } else if (opc == 0x05) {                                 /* create I/O CQ */
            u32 qid = s[10] & 0xFFFF;
            if (qid != 1 || (prp1 & 4095) || !(s[11] & 1)) { nv.violations++; nv_post(0, cid, 0, 0x1); return; }
            nv.cq_base[1] = prp1; nv.cq_size[1] = (s[10] >> 16) + 1; nv.phase[1] = 1; nv.cq_ok[1] = 1;
            nv_post(0, cid, 0, 0);
        } else if (opc == 0x01) {                                 /* create I/O SQ */
            u32 qid = s[10] & 0xFFFF;
            if (qid != 1 || (prp1 & 4095) || !(s[11] & 1) || (s[11] >> 16) != 1 || !nv.cq_ok[1]) { nv.violations++; nv_post(0, cid, 0, 0x1); return; }
            nv.sq_base[1] = prp1; nv.sq_size[1] = (s[10] >> 16) + 1; nv.sq_ok[1] = 1; nv.ioq_created = 1;
            nv_post(0, cid, 0, 0);
        } else { nv_post(0, cid, 0, 0x1); }
        return;
    }
    if (opc == 0x00) { nv_post(1, cid, 0, 0); return; }
    if (opc != 0x01 && opc != 0x02) { nv_post(1, cid, 0, 0x1); return; }
    u64 slba = (u64)s[10] | ((u64)s[11] << 32);
    u32 nlb = (s[12] & 0xFFFF) + 1, ss = 1u << nv.lbads;
    u32 bytes = nlb * ss;
    if (s[1] != 1 || bytes > 65536 || (slba + nlb) * ss > nv.disk->sectors * 512) { nv.violations += (bytes > 65536); nv_post(1, cid, 0, (2u << 8) | 0x80); return; }
    if (nv.fail_lba >= slba && nv.fail_lba < slba + nlb) { nv_post(1, cid, 0, (2u << 8) | 0x81); return; }
    u8 *mem = nv.disk->mem + slba * ss;
    if (nv_prp_walk(prp1, prp2, bytes, mem, opc == 0x02)) { nv.violations++; printf("  sim: invalid PRP\n"); nv_post(1, cid, 0, 0x13); return; }
    nv_post(1, cid, 0, 0);
}

static void nv_doorbell(u32 off, u32 v) {
    u32 idx = (off - 0x1000) / 4;
    int q = idx / 2, is_cq = idx & 1;
    if (q > 1) { nv.violations++; return; }
    if (is_cq) return;
    if (q == 1 && !nv.sq_ok[1]) { nv.violations++; return; }
    u64 base = q == 0 ? ((u64)*nvr(0x28) | ((u64)*nvr(0x2C) << 32)) : nv.sq_base[1];
    if (q == 0 && !nv.cq_base[0]) { nv.cq_base[0] = (u64)*nvr(0x30) | ((u64)*nvr(0x34) << 32); nv.cq_size[0] = (*nvr(0x24) >> 16) + 1; nv.phase[0] = 1; }
    u32 size = q == 0 ? (*nvr(0x24) & 0xFFF) + 1 : nv.sq_size[1];
    while (nv.sq_head[q] != v) {
        u32 s[16]; memcpy(s, (u8 *)(uintptr_t)base + 64 * nv.sq_head[q], 64);
        nv.sq_head[q] = (nv.sq_head[q] + 1) % size;
        nv_exec(q, s);
    }
}

/* ================================================================== register-write hook (both simulators) */
void hw_spin(void) { }
void hw_write32(volatile void *addr, u32 v) {
    uintptr_t a = (uintptr_t)addr;
    if (a >= (uintptr_t)ah_regs && a < (uintptr_t)ah_regs + sizeof ah_regs) {
        u32 off = (u32)(a - (uintptr_t)ah_regs);
        if (off == 0x04) { *ahr(off) = v; return; }
        if (off == 0x08) { *ahr(off) &= ~v; return; }
        if (off >= 0x100) {
            int pn = (off - 0x100) / 0x80; u32 r = (off - 0x100) % 0x80;
            if (r == 0x10 || r == 0x30) { PX(pn, r) &= ~v; return; }              /* PxIS, PxSERR: write 1 to clear */
            if (r == 0x18) {                                                     /* PxCMD: CR/FR follow ST/FRE */
                v &= ~((1u << 14) | (1u << 15));
                if (v & 1) v |= 1u << 15;
                if (v & 0x10) v |= 1u << 14;
                if (v & 1) PX(pn, 0x20) = 0x50;                                  /* starting the engine clears a stale error */
                PX(pn, r) = v; return;
            }
            if (r == 0x38) { PX(pn, r) = v; if (v & 1) ah_process(pn); return; }  /* PxCI */
            PX(pn, r) = v; return;
        }
        *ahr(off) = v; return;
    }
    if (a >= (uintptr_t)nv_regs && a < (uintptr_t)nv_regs + sizeof nv_regs) {
        u32 off = (u32)(a - (uintptr_t)nv_regs);
        if (off == 0x14) {
            u32 old = *nvr(0x14); *nvr(0x14) = v;
            if (!(old & 1) && (v & 1)) {
                if (((v >> 16) & 0xF) != 6 || ((v >> 20) & 0xF) != 4 || ((v >> 7) & 0xF) != 0) { nv.violations++; printf("  sim: bad CC %08x\n", v); }
                memset(nv.sq_head, 0, sizeof nv.sq_head); memset(nv.cq_tail, 0, sizeof nv.cq_tail);
                nv.cq_base[0] = 0; *nvr(0x1C) = 1;
            }
            if ((old & 1) && !(v & 1)) { *nvr(0x1C) = 0; nv.ioq_created = nv.sq_ok[1] = nv.cq_ok[1] = 0; }
            if (((v >> 14) & 3) == 1) *nvr(0x1C) = (*nvr(0x1C) & ~0xCu) | 8;     /* shutdown complete */
            return;
        }
        if (off >= 0x1000) { *nvr(off) = v; nv_doorbell(off, v); return; }
        *nvr(off) = v; return;
    }
    *(volatile u32 *)addr = v;
}

/* ================================================================== helpers */
static void fill_pattern(u8 *b, u32 n, u32 seed) { for (u32 i = 0; i < n; i++) b[i] = (u8)((i * 131 + seed * 7 + (i >> 8)) ^ (seed >> 3)); }

static void test_crc_and_blk(void) {
    printf("[blk/crc]\n");
    CHECK(df_crc32("123456789", 9) == 0xCBF43926u);
    char s[24];
    blk_size_str(476ull << 30, s, sizeof s); CHECK(!strcmp(s, "476 GiB"));
    blk_size_str(64ull << 20, s, sizeof s);  CHECK(!strcmp(s, "64 MiB"));
    blk_size_str(2ull << 40, s, sizeof s);   CHECK(!strcmp(s, "2 TiB"));
    blk_reset();
    blk_dev_t t; memset(&t, 0, sizeof t); strcpy(t.name, "t0"); t.sectors = 100; t.sector_size = 512;
    blk_dev_t *d = blk_register(&t);
    u8 b[512];
    CHECK(blk_read(d, 100, 1, b) == BLK_E_RANGE);
    CHECK(blk_read(d, 99, 2, b) == BLK_E_RANGE);
    CHECK(blk_read(d, ~0ull, 1, b) == BLK_E_RANGE);               /* must not wrap around */
    CHECK(blk_read(d, 0, 0, b) == BLK_E_ARG);
    CHECK(blk_find("t0") == d && blk_find("nope") == NULL);
    for (int i = 0; i < 30; i++) blk_register(&t);
    CHECK(blk_count() == BLK_MAX_DEVS);
    blk_reset();
}

static void test_ahci(void) {
    printf("[ahci]\n");
    simdisk_t disk = make_disk("/tmp/vesper-ahci.img", 20000);
    for (int s64 = 0; s64 < 2; s64++) {
        printf("  (controller S64A=%d)\n", s64);
        blk_reset(); ahci_test_reset();
        ah_setup(&disk, s64);
        memset(disk.mem, 0, disk.sectors * 512);
        CHECK(ahci_init() == 1);
        CHECK(ahci_init() == 1);                                  /* idempotent */
        CHECK(blk_count() == 1);
        blk_dev_t *d = blk_get(0);
        CHECK(d && !strcmp(d->name, "sata0"));
        CHECK(d && !strcmp(d->model, "VESPER TEST SATA SSD"));
        CHECK(d && !strcmp(d->serial, "SN0000SIM1"));
        CHECK(d && d->sectors == 20000 && d->sector_size == 512);
        CHECK(*ahr(0x04) & (1u << 31));                           /* AHCI enable set */
        CHECK((pci_cmd & 6) == 6);                                /* memory space + bus master enabled */
        CHECK(ah.violations == 0);
        int has_atapi_log = 0;
        for (int i = 0; i < blk_log_count(); i++) if (strstr(blk_log_at(i), "ATAPI")) has_atapi_log = 1;
        CHECK(has_atapi_log);
        if (!d) return;

        static u8 w[300 * 512], r[300 * 512];
        fill_pattern(w, sizeof w, 1);
        CHECK(blk_write(d, 10, 300, w) == 0);                     /* 300 sectors = 128 + 128 + 44: three commands */
        CHECK(memcmp(disk.mem + 10 * 512, w, sizeof w) == 0);
        memset(r, 0, sizeof r);
        CHECK(blk_read(d, 10, 300, r) == 0 && !memcmp(r, w, sizeof w));
        CHECK(blk_read(d, 19999, 1, r) == 0);
        CHECK(blk_read(d, 20000, 1, r) == BLK_E_RANGE);

        /* odd buffer address: the driver must bounce, the simulator rejects odd DMA addresses */
        static u8 odd[4096 + 8];
        fill_pattern(odd + 1, 1024, 5);
        CHECK(blk_write(d, 500, 2, odd + 1) == 0);
        CHECK(memcmp(disk.mem + 500 * 512, odd + 1, 1024) == 0);
        memset(odd, 0, sizeof odd);
        CHECK(blk_read(d, 500, 2, odd + 1) == 0 && !memcmp(odd + 1, disk.mem + 500 * 512, 1024));

        /* a buffer above 4 GiB (the stack on x86-64 Linux): must be bounced on a 32-bit-DMA controller */
        u8 stackbuf[1024];
        fill_pattern(stackbuf, sizeof stackbuf, 9);
        CHECK(blk_write(d, 700, 2, stackbuf) == 0);
        CHECK(memcmp(disk.mem + 700 * 512, stackbuf, 1024) == 0);
        memset(stackbuf, 0, sizeof stackbuf);
        CHECK(blk_read(d, 700, 2, stackbuf) == 0 && !memcmp(stackbuf, disk.mem + 700 * 512, 1024));
        CHECK(ah.violations == 0);

        CHECK(blk_flush(d) == 0);

        /* error injection: task-file error -> BLK_E_IO, the port recovers, next command works */
        ah.fail_lba = 1234;
        CHECK(blk_read(d, 1230, 8, r) == BLK_E_IO);
        ah.fail_lba = ~0ull;
        CHECK(blk_read(d, 1230, 8, r) == 0);

        /* a command that never completes: timeout, then the port is usable again */
        ah.hang = 1;
        u32 t0 = fake_ms;
        CHECK(blk_read(d, 0, 1, r) == BLK_E_TIMEOUT);
        CHECK(fake_ms - t0 >= 15000 && fake_ms - t0 < 60000);
        ah.hang = 0;
        CHECK(blk_read(d, 0, 1, r) == 0);
        CHECK(ah.violations == 0);
    }
    free_disk(&disk);
}

static void test_nvme(void) {
    printf("[nvme]\n");
    for (u32 lbads = 9; lbads <= 12; lbads += 3) {
        printf("  (sector size %u)\n", 1u << lbads);
        simdisk_t disk = make_disk("/tmp/vesper-nvme.img", 16384);
        blk_reset(); nvme_test_reset();
        nv_setup(&disk, lbads);
        CHECK(nvme_init() == 1);
        CHECK(nvme_init() == 1);
        blk_dev_t *d = blk_get(0);
        CHECK(d && !strcmp(d->name, "nvme0n1"));
        CHECK(d && !strcmp(d->model, "VESPER TEST NVME SSD"));
        CHECK(d && !strcmp(d->serial, "NVSIM0001"));
        CHECK(d && d->sector_size == (1u << lbads) && d->sectors == (16384ull * 512) >> lbads);
        CHECK(nv.ioq_created && nv.violations == 0);
        CHECK((pci_cmd & 6) == 6);
        if (!d) { free_disk(&disk); return; }
        u32 ss = d->sector_size;
        u32 n_big = 65536 / ss * 2 + 3;                           /* more than two max-size commands */
        u8 *w = malloc((size_t)n_big * ss), *r = malloc((size_t)n_big * ss);
        fill_pattern(w, n_big * ss, 3);
        CHECK(blk_write(d, 4, n_big, w) == 0);
        CHECK(memcmp(disk.mem + (u64)4 * ss, w, (size_t)n_big * ss) == 0);
        memset(r, 0, (size_t)n_big * ss);
        CHECK(blk_read(d, 4, n_big, r) == 0 && !memcmp(r, w, (size_t)n_big * ss));
        /* every transfer shape: 1 page, 2 pages (PRP2 direct), 3+ pages (PRP list) */
        u32 shapes[] = { 1, 2, 3, 9, 16, 17 };
        for (unsigned i = 0; i < sizeof shapes / sizeof *shapes; i++) {
            fill_pattern(w, shapes[i] * ss, 20 + i);
            CHECK(blk_write(d, 100 + i * 20, shapes[i], w) == 0);
            memset(r, 0, shapes[i] * ss);
            CHECK(blk_read(d, 100 + i * 20, shapes[i], r) == 0 && !memcmp(r, w, shapes[i] * ss));
        }
        for (int i = 0; i < 50; i++) CHECK(blk_read(d, 0, 1, r) == 0);   /* wraps the 16-entry CQ three times: phase tag handling */
        CHECK(blk_flush(d) == 0);
        CHECK(nv.violations == 0);

        nv.fail_lba = 40;
        CHECK(blk_read(d, 38, 4, r) == BLK_E_IO);
        nv.fail_lba = ~0ull;
        CHECK(blk_read(d, 38, 4, r) == 0);                        /* an error status does not kill the controller */

        nv.hang = 1;
        CHECK(blk_read(d, 0, 1, r) == BLK_E_TIMEOUT);
        nv.hang = 0;
        CHECK(blk_read(d, 0, 1, r) == BLK_E_IO);                  /* after a lost command the controller is retired, not reused */
        free(w); free(r);
        free_disk(&disk);
    }
    /* controller without the active-namespace list (NVMe 1.0): falls back to NSID 1 */
    simdisk_t disk = make_disk("/tmp/vesper-nvme.img", 16384);
    blk_reset(); nvme_test_reset();
    nv_setup(&disk, 9); nv.no_ns_list = 1;
    CHECK(nvme_init() == 1);
    /* clean shutdown handshake */
    nvme_shutdown_all();
    CHECK(((*nvr(0x1C)) & 0xC) == 8);
    free_disk(&disk);
}

/* ------------------------------------------------------------------ installer */
static u8 *blob(u32 len, u32 seed, const char *elf) {
    u8 *p = malloc(len); fill_pattern(p, len, seed);
    if (elf) { memcpy(p, "\x7f""ELF", 4); p[4] = (u8)(elf[0] == '6' ? 2 : 1); p[18] = 62; p[19] = 0; }
    return p;
}
static void save(const char *dir, const char *name, const u8 *p, u32 n) {
    char path[160]; snprintf(path, sizeof path, "%s/%s", dir, name);
    FILE *f = fopen(path, "wb"); if (!f || fwrite(p, 1, n, f) != n) { perror(path); exit(2); } fclose(f);
}
static void inst_log(int lvl, const char *m) { if (lvl >= 2) printf("    [installer %d] %s\n", lvl, m); }

typedef struct { const char *name; inst_fw_t fw; int nvme; u64 sectors; const char *hostname; const char *tz; } scen_t;


/* a small ustar archive like the base system: directories, files (one bigger than a write chunk), a symlink, and files under etc/ */
static unsigned char *tar_blob(unsigned *len) {
    unsigned cap = 400000, o = 0; unsigned char *t = calloc(1, cap);
    struct { const char *name; char type; unsigned size; const char *link; unsigned mode; } e[] = {
        { "./", '5', 0, 0, 0755 }, { "sbin/", '5', 0, 0, 0755 }, { "sbin/init", '0', 5000, 0, 0755 }, { "bin/", '5', 0, 0, 0755 }, { "bin/ls", '0', 3000, 0, 0755 },
        { "bin/sh", '2', 0, "twsh", 0777 }, { "usr/share/doc/", '5', 0, 0, 0755 }, { "usr/share/doc/big", '0', 70000, 0, 0644 },
        { "etc/hostname", '0', 6, 0, 0644 }, { "etc/newfile", '0', 4, 0, 0644 }, { "../escape", '0', 4, 0, 0644 },
    };
    for (unsigned i = 0; i < sizeof e / sizeof e[0]; i++) {
        unsigned char *h = t + o; memset(h, 0, 512);
        strcpy((char *)h, e[i].name); sprintf((char *)h + 100, "%07o", e[i].mode); strcpy((char *)h + 108, "0000000"); strcpy((char *)h + 116, "0000000");
        sprintf((char *)h + 124, "%011o", e[i].size); strcpy((char *)h + 136, "00000000000"); memset(h + 148, ' ', 8); h[156] = (unsigned char)e[i].type;
        if (e[i].link) strcpy((char *)h + 157, e[i].link);
        memcpy(h + 257, "ustar", 6); memcpy(h + 263, "00", 2);
        unsigned sum = 0; for (int k = 0; k < 512; k++) sum += h[k]; sprintf((char *)h + 148, "%06o", sum); h[154] = 0; h[155] = ' ';
        o += 512;
        for (unsigned k = 0; k < e[i].size; k++) t[o + k] = (unsigned char)(e[i].name[0] + k % 251);
        o += (e[i].size + 511) & ~511u;
    }
    o += 1024; *len = o; return t;
}

static int run_scenario(const scen_t *sc, const char *dir) {
    char img[96]; snprintf(img, sizeof img, "%s/%s.img", dir, sc->name);
    simdisk_t disk = make_disk(img, sc->sectors);
    blk_reset();
    blk_dev_t *d;
    if (sc->nvme) { nvme_test_reset(); nv_setup(&disk, 9); CHECK(nvme_init() == 1); }
    else          { ahci_test_reset(); ah_setup(&disk, 1);  CHECK(ahci_init() == 1); }
    d = blk_get(0);
    memset(disk.mem, 0xA5, 512 * 4096);                           /* leave "old data" at the start and end: must be wiped */
    memset(disk.mem + (disk.sectors - 100) * 512, 0xA5, 100 * 512);

    u8 *k64 = blob(151104, 1, "64"), *s1 = blob(512, 3, NULL), *s2 = blob(93000, 4, NULL), *efi = blob(103351, 5, NULL);
    s1[510] = 0x55; s1[511] = 0xAA; memcpy(s1 + 0x1A8, "VBS1", 4); memset(s1 + 0x1AC, 0, 8);      /* the fields the installer patches start out empty */
    memcpy(s2 + 4, "VBS2", 4);
    efi[0] = 'M'; efi[1] = 'Z';
    unsigned tlen; unsigned char *tb = tar_blob(&tlen); save(dir, "base.tar", tb, tlen);
    save(dir, "k64.bin", k64, 151104); save(dir, "vbstage1.bin", s1, 512);
    save(dir, "vbstage2.bin", s2, 93000); save(dir, "bootx64.efi", efi, 103351);

    inst_cfg_t c; memset(&c, 0, sizeof c);
    c.dev = d; c.fw = sc->fw; c.log = inst_log; if (sc->tz) strcpy(c.timezone, sc->tz);
    c.k64 = (inst_blob_t){ k64, 151104 }; c.base = (inst_blob_t){ tb, tlen };
    c.vb_stage1 = (inst_blob_t){ s1, 512 }; c.vb_stage2 = (inst_blob_t){ s2, 93000 };
    c.efi64 = (inst_blob_t){ efi, 103351 };
    static u8 inst_bm[MFS_BITMAP_BYTES];
    c.mfs_bitmap = inst_bm;
    if (sc->hostname) strcpy(c.hostname, sc->hostname);
    const u8 salt[8] = { 1, 2, 3, 4, 5, 6, 7, 8 };
    if (sc->hostname && !strcmp(sc->hostname, "labpc")) {                         /* accounts: a root password and an administrator */
        acct_make_hash("rootpw", salt, 2048, c.root_hash);
        strcpy(c.user_name, "alice"); strcpy(c.user_full, "Alice Example"); acct_make_hash("alicepw", salt, 2048, c.user_hash); c.user_admin = 1;
    }

    int rc = installer_run(&c);
    CHECK(rc == 0);
    CHECK(sc->nvme ? nv.violations == 0 : ah.violations == 0);
    msync(disk.mem, disk.sectors * 512, MS_SYNC);

    char cmd[512];
    snprintf(cmd, sizeof cmd, "python3 tests/instverify.py %s --dir %s --fw %s --hostname %s --tz %s",
             img, dir, sc->fw == INST_FW_UEFI ? "uefi" : "bios", sc->hostname ? sc->hostname : "vesperos1", sc->tz ? sc->tz : "UTC");
    int vr = system(cmd);
    CHECK(vr == 0);

    /* the data partition: host name in /etc/agni/rc.conf, MFS.conf in /boot/vesperkrnl */
    {
        static u8 vbm[MFS_BITMAP_BYTES]; static mfs_t vol; inst_plan_t pl; installer_plan(&c, &pl);
        CHECK(mfs_mount(&vol, d, pl.data_start, pl.data_sectors, vbm, NULL) == 0);
        u32 ino; char txt[2048]; int n;
        CHECK(mfs_resolve(&vol, MFS_ROOT_INO, "/etc/agni/rc.conf", true, &ino) == 0);
        n = mfs_read(&vol, ino, 0, txt, sizeof txt - 1); txt[n > 0 ? n : 0] = 0;
        char want[96]; snprintf(want, sizeof want, "\nhostname=\"%s\"\n", sc->hostname ? sc->hostname : "vesperos1");
        CHECK(strstr(txt, want) != NULL && strstr(txt, "\nhespernetd_enable_init=\"TRUE\"") && strstr(txt, "\nxhci_enable_init=\"TRUE\"") && !strstr(txt, "\n#hostname"));
        {   /* accounts written by the installer */
            static char pw[2048], gr[1024], sh[2048], ae[512]; acct_db_t db; int a;
            CHECK(mfs_resolve(&vol, MFS_ROOT_INO, "/etc/passwd", true, &ino) == 0); a = mfs_read(&vol, ino, 0, pw, sizeof pw - 1); pw[a > 0 ? a : 0] = 0;
            CHECK(mfs_resolve(&vol, MFS_ROOT_INO, "/etc/group", true, &ino) == 0); a = mfs_read(&vol, ino, 0, gr, sizeof gr - 1); gr[a > 0 ? a : 0] = 0;
            CHECK(mfs_resolve(&vol, MFS_ROOT_INO, "/etc/shadow", true, &ino) == 0); a = mfs_read(&vol, ino, 0, sh, sizeof sh - 1); sh[a > 0 ? a : 0] = 0;
            mfs_stat_t st; CHECK(mfs_stat(&vol, ino, &st) == 0 && (st.mode & 07777) == 0600 && st.uid == 0);                       /* shadow: root only */
            CHECK(mfs_resolve(&vol, MFS_ROOT_INO, "/etc/aegis.conf", true, &ino) == 0); a = mfs_read(&vol, ino, 0, ae, sizeof ae - 1); ae[a > 0 ? a : 0] = 0;
            CHECK(strstr(ae, "allow :wheel persist") != NULL);
            CHECK(acct_parse(&db, pw, gr, sh) == 0);
            if (sc->hostname && !strcmp(sc->hostname, "labpc")) {
                CHECK(acct_check_password(&db, "root", "rootpw") && acct_check_password(&db, "alice", "alicepw") && !acct_check_password(&db, "alice", "rootpw"));
                int u = acct_find_user(&db, "alice"); CHECK(u >= 0 && db.users[u].uid == 1000 && !strcmp(db.users[u].gecos, "Alice Example"));
                CHECK(acct_in_group(&db, 1000, GID_WHEEL));
                CHECK(mfs_resolve(&vol, MFS_ROOT_INO, "/home/alice", true, &ino) == 0 && mfs_stat(&vol, ino, &st) == 0 && st.uid == 1000 && st.gid == GID_USERS && (st.mode & 07777) == 0700);
            } else {
                CHECK(db.nusers == 1 && db.users[0].hash[0] == 0);                      /* no password given: root without one (live-style) */
            }
        }
        CHECK(mfs_resolve(&vol, MFS_ROOT_INO, "/boot/vesperkrnl/MFS.conf", true, &ino) == 0);
        n = mfs_read(&vol, ino, 0, txt, sizeof txt - 1); txt[n > 0 ? n : 0] = 0;
        CHECK(strstr(txt, "snapshot_interval_days=\"2\"") && strstr(txt, "snapshots_enable=\"TRUE\""));
        CHECK(mfs_check(&vol) == 0);
    }

    free(k64); free(s1); free(tb); free(s2); free(efi);
    free_disk(&disk);
    return rc;
}

static void test_installer(void) {
    printf("[installer]\n");
    if (system("rm -rf /tmp/vesper-inst && mkdir -p /tmp/vesper-inst")) exit(2);
    const char *dir = "/tmp/vesper-inst";
    scen_t sc[] = {
        { "uefi-fb-nvme",   INST_FW_UEFI, 1, 1536ull * 2048, "labpc", "America/Port_of_Spain" },   /* 1.5 GiB: big ESP */
        { "uefi-nofb-nvme", INST_FW_UEFI, 1, 600ull * 2048, NULL, NULL },                          /* 600 MiB: small ESP */
        { "bios-fb-sata",   INST_FW_BIOS, 0, 1200ull * 2048, "my-pc.lan", "Europe/Berlin" },
        { "bios-nofb-sata", INST_FW_BIOS, 0, 300ull * 2048, NULL, NULL },
    };
    for (unsigned i = 0; i < sizeof sc / sizeof *sc; i++) { printf("  scenario %s\n", sc[i].name); run_scenario(&sc[i], dir); }

    /* ---- refusals leave the disk untouched ---- */
    printf("  refusals\n");
    simdisk_t disk = make_disk("/tmp/vesper-inst/refuse.img", 100 * 2048);
    blk_reset(); ahci_test_reset(); ah_setup(&disk, 1); ahci_init();
    blk_dev_t *d = blk_get(0);
    memset(disk.mem, 0x5A, disk.sectors * 512);
    u8 *k64 = blob(1000, 1, "64"), *efi = blob(1000, 5, NULL);
    inst_cfg_t c; memset(&c, 0, sizeof c);
    c.dev = d; c.fw = INST_FW_UEFI; c.k64 = (inst_blob_t){ k64, 1000 }; c.efi64 = (inst_blob_t){ efi, 1000 };
    CHECK(installer_run(&c) == INST_E_DISK);                      /* 100 MiB disk is too small */
    int untouched = 1; for (u64 i = 0; i < disk.sectors * 512; i++) if (disk.mem[i] != 0x5A) { untouched = 0; break; }
    CHECK(untouched);
    free_disk(&disk);

    disk = make_disk("/tmp/vesper-inst/refuse2.img", 600 * 2048);
    blk_reset(); ahci_test_reset(); ah_setup(&disk, 1); ahci_init(); d = blk_get(0);
    memset(disk.mem, 0x5A, disk.sectors * 512);
    c.dev = d;
    c.fw = INST_FW_BIOS;                                          /* BIOS requested without the stage 1/2 images */
    CHECK(installer_run(&c) == INST_E_PAYLOAD);
    c.fw = INST_FW_UEFI; c.k64 = (inst_blob_t){ NULL, 0 };        /* no kernel in the payload */
    CHECK(installer_run(&c) == INST_E_PAYLOAD);
    c.k64 = (inst_blob_t){ efi, 1000 };                           /* not an ELF at all */
    CHECK(installer_run(&c) == INST_E_PAYLOAD);
    untouched = 1; for (u64 i = 0; i < disk.sectors * 512; i++) if (disk.mem[i] != 0x5A) { untouched = 0; break; }
    CHECK(untouched);
    free_disk(&disk);

    /* a 4Kn disk is refused with a clear reason */
    disk = make_disk("/tmp/vesper-inst/refuse3.img", 600 * 2048);
    blk_reset(); nvme_test_reset(); nv_setup(&disk, 12); nvme_init(); d = blk_get(0);
    c.dev = d; c.k64 = (inst_blob_t){ k64, 1000 };
    CHECK(installer_run(&c) == INST_E_DISK);
    free_disk(&disk);

    /* vesperboot.conf content */
    char cfg[1024];
    c.fw = INST_FW_BIOS;
    installer_make_boot_cfg(&c, cfg, sizeof cfg);
    CHECK(strstr(cfg, "/BOOT/vesperkrnl/vesperkrnl\"") && !strstr(cfg, "vesperkrnl-fallback") && strstr(cfg, "x86_64\""));
    CHECK(!strstr(cfg, "i686") && !strstr(cfg, "32-bit"));
    CHECK(strstr(cfg, "default=\"1\"") && strstr(cfg, "timeout=\"5\""));
    /* a bad host name is refused before anything is written */
    disk = make_disk("/tmp/vesper-inst/refuse4.img", 600 * 2048);
    blk_reset(); ahci_test_reset(); ah_setup(&disk, 1); ahci_init(); d = blk_get(0);
    memset(disk.mem, 0x5A, disk.sectors * 512);
    c.dev = d; c.fw = INST_FW_UEFI; c.k64 = (inst_blob_t){ k64, 1000 }; strcpy(c.hostname, "bad name");
    CHECK(installer_run(&c) == INST_E_PAYLOAD);
    untouched = 1; for (u64 i = 0; i < disk.sectors * 512; i++) if (disk.mem[i] != 0x5A) { untouched = 0; break; }
    CHECK(untouched);
    free_disk(&disk);
    free(k64); free(efi);
}

static void test_fat_geometry(void) {
    printf("[fat32 geometry]\n");
    static fat32_t v;
    u32 sizes[] = { 64u * 2048, 256u * 2048, 100u * 2048 };
    for (int i = 0; i < 3; i++) {
        simdisk_t disk = make_disk("/tmp/vesper-fat.img", sizes[i] + 4096);
        blk_reset(); blk_dev_t t; memset(&t, 0, sizeof t); t.sectors = disk.sectors; t.sector_size = 512;
        extern int tst_read(blk_dev_t *, u64, u32, void *); extern int tst_write(blk_dev_t *, u64, u32, const void *);
        t.read = tst_read; t.write = tst_write; t.priv = &disk;
        blk_dev_t *d = blk_register(&t);
        CHECK(fat32_format(&v, d, 2048, sizes[i], "TEST", 0x1234) == 0);
        CHECK(v.nclusters >= 65525);                              /* FAT32 by the Microsoft definition */
        CHECK(v.fatsz * 128 >= v.nclusters + 2);
        CHECK(v.rsvd + 2 * v.fatsz + v.nclusters * v.spc <= sizes[i]);
        free_disk(&disk);
    }
}
// long file names: the C side is checked against an independent reader of the raw directory sectors
static u8 lfn_sum_ref(const u8 *n11) { u8 s = 0; for (int i = 0; i < 11; i++) s = (u8)(((s & 1) << 7) + (s >> 1) + n11[i]); return s; }

// reads the whole root directory cluster, returns the number of files found, long names and aliases in out[]
static int read_dir_names(simdisk_t *disk, const fat32_t *v, u32 dir, char names[][260], u8 aliases[][11], int max, int *bad) {
    int n = 0; char cur[260]; int have = 0; u8 expect_sum = 0; int expect_seq = 0;
    for (u32 sct = 0; sct < v->spc; sct++) {
        const u8 *sec = disk->mem + ((u64)(2048 + v->data_start + (dir - 2) * v->spc + sct)) * 512;
        for (int i = 0; i < 16; i++) {
            const u8 *e = sec + 32 * i;
            if (e[0] == 0) return n;
            if (e[0] == 0xE5) continue;
            if (e[11] == 0x0F) {
                int seq = e[0] & 0x3F;
                if (e[0] & 0x40) { have = 1; expect_sum = e[13]; memset(cur, 0, sizeof cur); }
                else if (!have || seq != expect_seq - 1 || e[13] != expect_sum) { (*bad)++; have = 0; continue; }
                expect_seq = seq;
                static const int offs[13] = { 1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30 };
                for (int j = 0; j < 13; j++) {
                    unsigned ch = (unsigned)(e[offs[j]] | (e[offs[j] + 1] << 8));
                    int pos = (seq - 1) * 13 + j;
                    if (ch == 0 || ch == 0xFFFF) continue;
                    if (pos < 255) cur[pos] = (char)ch;
                }
                continue;
            }
            if (n >= max) return n;
            memcpy(aliases[n], e, 11);
            if (have) { if (expect_seq != 1 || expect_sum != lfn_sum_ref(e)) (*bad)++; strcpy(names[n], cur); have = 0; }
            else { int k = 0; for (int j = 0; j < 8 && e[j] != ' '; j++) names[n][k++] = (char)e[j]; if (e[8] != ' ') names[n][k++] = '.'; for (int j = 8; j < 11 && e[j] != ' '; j++) names[n][k++] = (char)e[j]; names[n][k] = 0; }
            n++;
        }
    }
    return n;
}

static void test_fat_long_names(void) {
    printf("[fat32 long file names]\n");
#define LFN_SECTORS (300u * 2048)                           /* 300 MiB: 4 KiB clusters, so a directory holds 128 entries */
    static fat32_t v;
    simdisk_t disk = make_disk("/tmp/vesper-lfn.img", LFN_SECTORS + 4096);
    blk_reset(); blk_dev_t t; memset(&t, 0, sizeof t); t.sectors = disk.sectors; t.sector_size = 512;
    extern int tst_read(blk_dev_t *, u64, u32, void *); extern int tst_write(blk_dev_t *, u64, u32, const void *);
    t.read = tst_read; t.write = tst_write; t.priv = &disk;
    blk_dev_t *d = blk_register(&t);
    CHECK(fat32_format(&v, d, 2048, LFN_SECTORS, "TEST", 0x1234) == 0);
    u8 data[700]; for (int i = 0; i < 700; i++) data[i] = (u8)(i * 7);

    char l255[256]; memset(l255, 'x', 255); l255[255] = 0; l255[0] = 'L';
    char l256[257]; memset(l256, 'y', 256); l256[256] = 0;
    const char *good[] = { "vesperkrnl", "vesperkrnl-fallback", "abcdefghijklm", "abcdefghijklmn", "abcdefghijklmnopqrstuvwxyz",
                           "abcdefghijklmnopqrstuvwxyz0", "grub.cfg.backup", "My File With Spaces.txt", "a.b.c.d", "VESPER64.BIN", l255 };
    int ng = (int)(sizeof good / sizeof good[0]);
    for (int i = 0; i < ng; i++) CHECK(fat32_put(&v, FAT32_ROOT, good[i], data, 700) == 0);
    // names that must be refused
    CHECK(fat32_put(&v, FAT32_ROOT, "", data, 10) == DF_E_NAME);
    CHECK(fat32_put(&v, FAT32_ROOT, l256, data, 10) == DF_E_NAME);                  // 256 characters
    CHECK(fat32_put(&v, FAT32_ROOT, "trailing dot.", data, 10) == DF_E_NAME);
    CHECK(fat32_put(&v, FAT32_ROOT, "trailing space ", data, 10) == DF_E_NAME);
    CHECK(fat32_put(&v, FAT32_ROOT, "bad:char.txt", data, 10) == DF_E_NAME);
    CHECK(fat32_put(&v, FAT32_ROOT, "bad/slash-long-name", data, 10) == DF_E_NAME);
    CHECK(fat32_put(&v, FAT32_ROOT, "tab\there-long-name", data, 10) == DF_E_NAME);
    CHECK(fat32_put(&v, FAT32_ROOT, "caf\xc3\xa9-long-name", data, 10) == DF_E_NAME);   // not ASCII
    CHECK(fat32_mkdir(&v, FAT32_ROOT, "bad:dir-long-name", NULL) == DF_E_NAME);      // directories take long names too (/BOOT/vesperkrnl), same rules

    static char names[64][260]; static u8 aliases[64][11]; int bad = 0;
    int n = read_dir_names(&disk, &v, FAT32_ROOT, names, aliases, 64, &bad);
    CHECK(n == ng + 1 && bad == 0);                                                  // + the volume label entry (long-named directories are added after this check)
    for (int i = 0; i < ng; i++) {
        int found = 0;
        for (int j = 0; j < n; j++) if (!strcmp(names[j], good[i]) || (i == 9 && !strcmp(names[j], "VESPER64.BIN"))) found++;
        CHECK(found == 1);
    }
    // aliases: unique, valid 8.3 characters, ~N for long names, 8.3 names stored as they were
    for (int a = 0; a < n; a++) {
        for (int b = a + 1; b < n; b++) CHECK(memcmp(aliases[a], aliases[b], 11) != 0);
        for (int j = 0; j < 11; j++) { u8 c = aliases[a][j]; CHECK(c == ' ' || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '~' || c == '.' ); }
    }
    int krnl = -1, fb = -1; for (int j = 0; j < n; j++) { if (!strcmp(names[j], "vesperkrnl")) krnl = j; if (!strcmp(names[j], "vesperkrnl-fallback")) fb = j; }
    CHECK(krnl >= 0 && fb >= 0 && !memcmp(aliases[krnl], "VESPER~1   ", 11) && !memcmp(aliases[fb], "VESPER~2   ", 11));   // first come, first numbered

    // more than nine names that share a basis: the tenth cannot get an alias and is refused instead of overwriting
    CHECK(fat32_format(&v, d, 2048, LFN_SECTORS, "TEST", 0x1234) == 0);
    int ok = 0, refused = 0;
    for (int i = 0; i < 12; i++) { char nm[40]; snprintf(nm, sizeof nm, "vesperkrnl-%02d.img", i); int r = fat32_put(&v, FAT32_ROOT, nm, data, 100); if (r == 0) ok++; else if (r == DF_E_FULL) refused++; }
    CHECK(ok == 9 && refused == 3);

    // a directory that is full: entries are never written half way
    CHECK(fat32_format(&v, d, 2048, LFN_SECTORS, "TEST", 0x1234) == 0);
    int stored = 0, r = 0;
    for (int i = 0; i < 400 && r == 0; i++) { char nm[40]; snprintf(nm, sizeof nm, "%06d-padding-long.dat", i); r = fat32_put(&v, FAT32_ROOT, nm, data, 10); if (r == 0) stored++; }
    CHECK(r == DF_E_FULL && stored > 10);
    bad = 0; n = read_dir_names(&disk, &v, FAT32_ROOT, names, aliases, 64, &bad);
    CHECK(bad == 0);                                                                 // every stored long name is complete and checksummed
    free_disk(&disk);
}

int tst_read(blk_dev_t *d, u64 lba, u32 n, void *b) { simdisk_t *s = d->priv; memcpy(b, s->mem + lba * 512, (size_t)n * 512); return 0; }
int tst_write(blk_dev_t *d, u64 lba, u32 n, const void *b) { simdisk_t *s = d->priv; memcpy(s->mem + lba * 512, b, (size_t)n * 512); return 0; }

int main(void) {
    test_crc_and_blk();
    test_ahci();
    test_nvme();
    test_fat_geometry();
    test_fat_long_names();
    test_installer();
    printf("\n%d checks passed, %d failed\n", n_pass, n_fail);
    return n_fail ? 1 : 0;
}
