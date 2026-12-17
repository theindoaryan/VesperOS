// SPDX-License-Identifier: BSD-3-Clause
// AHCI 1.3.1 driver (SATA, M.2 SATA), see ahci.h
// dma structures are static aligned .bss below 4 GiB so 32-bit-only controllers work
// buffers are used in place when addressable, otherwise bounced through blk_bounce()
#include "ahci.h"
#include "blk.h"
#include "hwio.h"
#include "pci.h"
#include "../include/dma.h"
#include "../include/mmio.h"
#include "../kernel/string.h"
#include "../kernel/athenalibc.h"

// HBA (generic host control) registers
#define HBA_CAP    0x00
#define HBA_GHC    0x04
#define HBA_IS     0x08
#define HBA_PI     0x0C
#define HBA_VS     0x10
#define HBA_CAP2   0x24
#define HBA_BOHC   0x28
#define CAP_S64A   (1u << 31)
#define GHC_IE     (1u << 1)
#define GHC_AE     (1u << 31)

// per-port registers
#define PX_CLB     0x00
#define PX_CLBU    0x04
#define PX_FB      0x08
#define PX_FBU     0x0C
#define PX_IS      0x10
#define PX_IE      0x14
#define PX_CMD     0x18
#define PX_TFD     0x20
#define PX_SIG     0x24
#define PX_SSTS    0x28
#define PX_SCTL    0x2C
#define PX_SERR    0x30
#define PX_SACT    0x34
#define PX_CI      0x38

#define CMD_ST     (1u << 0)
#define CMD_SUD    (1u << 1)
#define CMD_POD    (1u << 2)
#define CMD_FRE    (1u << 4)
#define CMD_FR     (1u << 14)
#define CMD_CR     (1u << 15)
#define TFD_ERR    (1u << 0)
#define TFD_DRQ    (1u << 3)
#define TFD_DF     (1u << 5)
#define TFD_BSY    (1u << 7)
// PxIS: TFES(30) HBFS(29) HBDS(28) IFS(27), any of these means the command failed
#define IS_ERRORS  ((1u << 30) | (1u << 29) | (1u << 28) | (1u << 27))

#define SIG_ATA    0x00000101u
#define SIG_ATAPI  0xEB140101u
#define SIG_PM     0x96690101u
#define SIG_SEMB   0xC33C0101u

// ATA commands
#define ATA_IDENTIFY        0xEC
#define ATA_READ_DMA_EXT    0x25
#define ATA_WRITE_DMA_EXT   0x35
#define ATA_FLUSH_EXT       0xEA

#define AHCI_MAX_CTRL   4
#define AHCI_MAX_DISKS  8
#define MAX_XFER_BYTES  65536u          // per command; == BLK_BOUNCE_SIZE so the bounce buffer always fits

typedef struct {
    volatile u8 *regs;                  // ABAR mapping
    u32 cap;
    int index;
} ahci_ctrl_t;

typedef struct {
    ahci_ctrl_t *ctrl;
    volatile u8 *px;                    // this port's register block
    int pnum;
    u8 *clb, *fis, *ctbl;               // static DMA areas
    u32 sector_size;
    bool can64;                         // controller accepts 64-bit data addresses
} ahci_port_t;

// dma memory: cmd list 1 KiB aligned, FIS area 256 B, cmd table 128 B
// one row per disk, all below 4 GiB (static kernel memory at 1 MiB+)
static u8 dma_clb [AHCI_MAX_DISKS][1024] __attribute__((aligned(1024)));
static u8 dma_fis [AHCI_MAX_DISKS][256]  __attribute__((aligned(256)));
static u8 dma_ctbl[AHCI_MAX_DISKS][256]  __attribute__((aligned(256)));   // 0x80 header + 1 PRD entry

static ahci_ctrl_t ctrls[AHCI_MAX_CTRL];
static ahci_port_t ports[AHCI_MAX_DISKS];
static int n_ctrl = 0, n_ports = 0, n_disks = 0;
static bool probed = false;

static u32 rd(volatile u8 *base, u32 off)           { return hw_read32(base + off); }
static void wr(volatile u8 *base, u32 off, u32 v)   { hw_write32(base + off, v); }

static void put32(u8 *p, u32 v) { p[0] = (u8)v; p[1] = (u8)(v >> 8); p[2] = (u8)(v >> 16); p[3] = (u8)(v >> 24); }

static void logf1(const char *fmt, int a, int b, u32 c) {
    char line[96];
    k_snprintf(line, sizeof line, fmt, a, b, c);
    blk_log(line);
}

// port start / stop

static int port_stop(ahci_port_t *p) {
    u32 cmd = rd(p->px, PX_CMD);
    if (cmd & (CMD_ST | CMD_CR)) {
        wr(p->px, PX_CMD, cmd & ~CMD_ST);
        if (!HW_WAIT(!(rd(p->px, PX_CMD) & CMD_CR), 500)) return BLK_E_TIMEOUT;
    }
    cmd = rd(p->px, PX_CMD);
    if (cmd & (CMD_FRE | CMD_FR)) {
        wr(p->px, PX_CMD, cmd & ~CMD_FRE);
        if (!HW_WAIT(!(rd(p->px, PX_CMD) & CMD_FR), 500)) return BLK_E_TIMEOUT;
    }
    return 0;
}

static int port_start(ahci_port_t *p) {
    // the device must not be busy when the command engine starts
    if (!HW_WAIT(!(rd(p->px, PX_TFD) & (TFD_BSY | TFD_DRQ)), 1000)) return BLK_E_TIMEOUT;
    wr(p->px, PX_SERR, 0xFFFFFFFFu);
    wr(p->px, PX_IS,   0xFFFFFFFFu);
    u32 cmd = rd(p->px, PX_CMD);
    wr(p->px, PX_CMD, cmd | CMD_FRE);
    wr(p->px, PX_CMD, rd(p->px, PX_CMD) | CMD_ST);
    return 0;
}

static int port_recover(ahci_port_t *p) {
    int r = port_stop(p);
    if (r) return r;
    return port_start(p);
}

// command issue

// issues one command in slot 0 and waits, fis = the 20-byte H2D register FIS, data may be NULL
static int port_issue(ahci_port_t *p, const u8 *fis, bool write, const void *data, u32 bytes, u32 timeout_ms) {
    u8 *hdr = p->clb;                           // command header 0
    u8 *ct  = p->ctbl;

    k_memset(ct, 0, 0x90);
    k_memcpy(ct, fis, 20);                      // CFIS
    u32 prdtl = 0;
    if (bytes) {
        u8 *prd = ct + 0x80;
        put32(prd + 0,  dma_lo(data));
        put32(prd + 4,  dma_hi(data));
        put32(prd + 8,  0);
        put32(prd + 12, bytes - 1);             // DBC: byte count - 1, bit 31 (interrupt) left clear
        prdtl = 1;
    }
    k_memset(hdr, 0, 32);
    put32(hdr + 0, 5u | (write ? (1u << 6) : 0) | (prdtl << 16)); // CFL = 5 dwords (20-byte FIS)
    put32(hdr + 8,  dma_lo(ct));
    put32(hdr + 12, dma_hi(ct));

    if (!HW_WAIT(!(rd(p->px, PX_TFD) & (TFD_BSY | TFD_DRQ)), 1000)) {
        port_recover(p);
        return BLK_E_TIMEOUT;
    }
    wr(p->px, PX_IS, 0xFFFFFFFFu);
    hw_mb();
    wr(p->px, PX_CI, 1u);

    int done = HW_WAIT(!(rd(p->px, PX_CI) & 1u) || (rd(p->px, PX_IS) & IS_ERRORS), timeout_ms);
    u32 is  = rd(p->px, PX_IS);
    u32 tfd = rd(p->px, PX_TFD);
    if (!done) { port_recover(p); return BLK_E_TIMEOUT; }
    if ((is & IS_ERRORS) || (tfd & (TFD_ERR | TFD_DF))) { port_recover(p); return BLK_E_IO; }
    return 0;
}

static void fis_init(u8 *f, u8 cmd) {
    k_memset(f, 0, 20);
    f[0] = 0x27;                                // FIS type: register, host to device
    f[1] = 0x80;                                // C bit: this FIS carries a command
    f[2] = cmd;
}

static int port_rw(ahci_port_t *p, u64 lba, u32 count, void *buf, bool write) {
    u8 f[20];
    fis_init(f, write ? ATA_WRITE_DMA_EXT : ATA_READ_DMA_EXT);
    f[4]  = (u8)lba;         f[5]  = (u8)(lba >> 8);  f[6]  = (u8)(lba >> 16);
    f[7]  = 0x40;                               // device register: LBA mode
    f[8]  = (u8)(lba >> 24); f[9]  = (u8)(lba >> 32); f[10] = (u8)(lba >> 40);
    f[12] = (u8)count;       f[13] = (u8)(count >> 8);
    return port_issue(p, f, write, buf, count * p->sector_size, 15000);
}

static int ahci_rw(blk_dev_t *d, u64 lba, u32 count, void *buf, bool write) {
    ahci_port_t *p = (ahci_port_t *)d->priv;
    u32 per = MAX_XFER_BYTES / p->sector_size;
    u8 *b = (u8 *)buf;
    while (count) {
        u32 n = count < per ? count : per;
        u32 bytes = n * p->sector_size;
        u64 a = (u64)(uptr)b;
        // data base address must be word aligned, without S64A the whole buffer must be below 4 GiB
        bool bounce = (a & 1) || (!p->can64 && ((a + bytes) >> 32));
        void *dma = bounce ? blk_bounce() : (void *)b;
        if (bounce && write) k_memcpy(dma, b, bytes);
        int r = port_rw(p, lba, n, dma, write);
        if (r) return r;
        if (bounce && !write) k_memcpy(b, dma, bytes);
        lba += n; b += bytes; count -= n;
    }
    return 0;
}

static int ahci_read (blk_dev_t *d, u64 lba, u32 count, void *buf)       { return ahci_rw(d, lba, count, buf, false); }
static int ahci_write(blk_dev_t *d, u64 lba, u32 count, const void *buf) { return ahci_rw(d, lba, count, (void *)buf, true); }

static int ahci_flush(blk_dev_t *d) {
    ahci_port_t *p = (ahci_port_t *)d->priv;
    u8 f[20];
    fis_init(f, ATA_FLUSH_EXT);
    f[7] = 0x40;
    return port_issue(p, f, false, NULL, 0, 30000);
}

// probing

static void ata_string(const u16 *id, int first_word, int nwords, char *out) {
    int n = 0;
    for (int i = 0; i < nwords; i++) {          // each word holds two characters, first one in the high byte
        out[n++] = (char)(id[first_word + i] >> 8);
        out[n++] = (char)(id[first_word + i] & 0xFF);
    }
    while (n > 0 && (out[n - 1] == ' ' || out[n - 1] == 0)) n--;
    out[n] = 0;
}

static int port_identify(ahci_port_t *p, blk_dev_t *out) {
    u16 *id = (u16 *)blk_bounce();
    k_memset(id, 0, 512);
    u8 f[20];
    fis_init(f, ATA_IDENTIFY);
    int r = port_issue(p, f, false, id, 512, 5000);
    if (r) return r;

    if (!(id[83] & (1u << 10))) return BLK_E_NOSUP;             // no 48-bit LBA: pre-2003 drive, not supported

    u64 sectors = (u64)id[100] | ((u64)id[101] << 16) | ((u64)id[102] << 32) | ((u64)id[103] << 48);
    u32 ssize = 512;
    if ((id[106] & 0xC000) == 0x4000 && (id[106] & (1u << 12)))        // logical sector longer than 256 words
        ssize = 2u * ((u32)id[117] | ((u32)id[118] << 16));
    if (ssize < 512 || ssize > MAX_XFER_BYTES || (ssize & (ssize - 1))) return BLK_E_NOSUP;
    if (sectors == 0) return BLK_E_NOSUP;

    k_memset(out, 0, sizeof *out);
    ata_string(id, 27, 20, out->model);
    ata_string(id, 10, 10, out->serial);
    out->sectors = sectors;
    out->sector_size = ssize;
    return 0;
}

static void enable_pci(const pci_device_t *d) {
    u16 cmd = pci_config_read16(d->bus, d->slot, d->func, 0x04);
    cmd |= 0x0006;                      // memory space + bus master
    cmd |= 0x0400;                      // INTx disable: we poll, and a stuck level interrupt must not storm
    pci_config_write16(d->bus, d->slot, d->func, 0x04, cmd);
}

static void probe_port(ahci_ctrl_t *c, int pnum) {
    if (n_ports >= AHCI_MAX_DISKS) { blk_log("ahci: more disks than the driver table holds, ignoring the rest"); return; }
    ahci_port_t *p = &ports[n_ports];
    k_memset(p, 0, sizeof *p);
    p->ctrl = c;
    p->pnum = pnum;
    p->px = c->regs + 0x100 + 0x80 * pnum;
    p->can64 = (c->cap & CAP_S64A) != 0;
    p->sector_size = 512;
    p->clb = dma_clb[n_ports]; p->fis = dma_fis[n_ports]; p->ctbl = dma_ctbl[n_ports];

    u32 ssts = rd(p->px, PX_SSTS);
    u32 det = ssts & 0xF, ipm = (ssts >> 8) & 0xF;
    if (det == 0) { return; }                                       // nothing plugged in: not worth a log line
    if (det == 1) {                                                 // device present, link not yet established
        HW_WAIT(((rd(p->px, PX_SSTS) & 0xF) == 3), 1000);
        ssts = rd(p->px, PX_SSTS); det = ssts & 0xF; ipm = (ssts >> 8) & 0xF;
    }
    if (det != 3 || ipm != 1) { logf1("ahci%d port %d: link down (DET=%x)", c->index, pnum, det); return; }

    if (port_stop(p) != 0) { logf1("ahci%d port %d: command engine will not stop", c->index, pnum, 0); return; }

    u32 sig = rd(p->px, PX_SIG);
    if (sig == SIG_ATAPI) { logf1("ahci%d port %d: ATAPI device (optical drive), not supported", c->index, pnum, 0); return; }
    if (sig == SIG_PM)    { logf1("ahci%d port %d: port multiplier, not supported", c->index, pnum, 0); return; }
    if (sig == SIG_SEMB)  { return; }
    if (sig != SIG_ATA)   { logf1("ahci%d port %d: unknown device signature %x", c->index, pnum, sig); return; }

    k_memset(p->clb, 0, 1024);
    k_memset(p->fis, 0, 256);
    wr(p->px, PX_CLB,  dma_lo(p->clb));  wr(p->px, PX_CLBU, dma_hi(p->clb));
    wr(p->px, PX_FB,   dma_lo(p->fis));  wr(p->px, PX_FBU,  dma_hi(p->fis));
    wr(p->px, PX_IE, 0);                                            // polled: no interrupt sources
    wr(p->px, PX_CMD, rd(p->px, PX_CMD) | CMD_POD | CMD_SUD);       // power on / spin up if the HBA gates it

    if (port_start(p) != 0) { logf1("ahci%d port %d: device stays busy (TFD=%x)", c->index, pnum, rd(p->px, PX_TFD)); return; }

    blk_dev_t proto;
    int r = port_identify(p, &proto);
    if (r) { logf1("ahci%d port %d: IDENTIFY failed (%d)", c->index, pnum, r); return; }

    p->sector_size = proto.sector_size;
    proto.kind = BLK_KIND_SATA;
    k_snprintf(proto.name, sizeof proto.name, "sata%d", n_disks);
    proto.read = ahci_read; proto.write = ahci_write; proto.flush = ahci_flush;
    proto.priv = p;
    if (!blk_register(&proto)) { blk_log("ahci: block device table full"); return; }
    n_ports++;
    n_disks++;
}

static void probe_ctrl(const pci_device_t *d) {
    if (n_ctrl >= AHCI_MAX_CTRL) return;
    ahci_ctrl_t *c = &ctrls[n_ctrl];
    c->index = n_ctrl;

    u32 lo = pci_config_read32(d->bus, d->slot, d->func, 0x24);     // BAR5 = ABAR
    int wide = 0;
    u64 base = mmio_bar_base(lo, 0, &wide);
    if (!base) { logf1("ahci%d: BAR5 is not a memory BAR (unassigned?)", c->index, 0, 0); return; }
    enable_pci(d);
    c->regs = (volatile u8 *)mmio_map(base, 0x2000);
    if (!c->regs) { logf1("ahci%d: cannot map the controller registers", c->index, 0, 0); return; }
    n_ctrl++;

    c->cap = rd(c->regs, HBA_CAP);
    u32 cap2 = rd(c->regs, HBA_CAP2);

    // BIOS/OS handoff (AHCI 1.3.1 section 10.6.3)
    if (cap2 & 1u) {
        u32 bohc = rd(c->regs, HBA_BOHC);
        if (bohc & 1u) {
            wr(c->regs, HBA_BOHC, bohc | 2u);
            HW_WAIT(!(rd(c->regs, HBA_BOHC) & 1u), 2000);
        }
    }

    u32 ghc = rd(c->regs, HBA_GHC);
    wr(c->regs, HBA_GHC, (ghc | GHC_AE) & ~GHC_IE);                 // AHCI mode on, controller interrupts off
    wr(c->regs, HBA_IS, 0xFFFFFFFFu);

    u32 pi = rd(c->regs, HBA_PI);
    int before = n_disks;
    for (int pn = 0; pn < 32; pn++)
        if (pi & (1u << pn)) probe_port(c, pn);
    if (n_disks == before) {
        int np = 0;                                                 // no __builtin_popcount: libgcc is not linked
        for (u32 m = pi; m; m &= m - 1) np++;
        logf1("ahci%d: controller found (%d ports) but no SATA disk answered", c->index, np, 0);
    }
}

int ahci_init(void) {
    if (probed) return n_disks;
    probed = true;
    int total = pci_device_count();
    for (int i = 0; i < total; i++) {
        const pci_device_t *d = pci_device_at(i);
        if (d && d->class_code == 0x01 && d->subclass == 0x06 && d->prog_if == 0x01) probe_ctrl(d);
        if (d && d->class_code == 0x01 && d->subclass == 0x04)
            blk_log("RAID-mode storage controller found: set SATA mode to AHCI in the firmware setup to use it");
    }
    return n_disks;
}

int  ahci_module_init(void) { return ahci_init(); }
void ahci_module_exit(void) { } // disks stay registered, a controller can't be detached while in use
int  ahci_controller_count(void) { return n_ctrl; }

#ifdef HOST_TEST
void ahci_test_reset(void) { probed = false; n_ctrl = n_ports = n_disks = 0; }
#endif
