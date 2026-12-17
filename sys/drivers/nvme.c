// SPDX-License-Identifier: BSD-3-Clause
// NVMe driver, NVM Express spec 1.4, see nvme.h
// simplifications: 4 KiB pages only, one 16-entry io queue pair, one command at a time, polled
// data goes through the 64 KiB bounce buffer so PRP1 is aligned and the PRP list is trivial
#include "nvme.h"
#include "blk.h"
#include "hwio.h"
#include "pci.h"
#include "../include/dma.h"
#include "../include/mmio.h"
#include "../kernel/string.h"
#include "../kernel/athenalibc.h"

// controller registers
#define REG_CAP    0x00     // 64-bit
#define REG_VS     0x08
#define REG_CC     0x14
#define REG_CSTS   0x1C
#define REG_AQA    0x24
#define REG_ASQ    0x28     // 64-bit
#define REG_ACQ    0x30     // 64-bit
#define DB_BASE    0x1000

#define CC_EN      (1u << 0)
#define CC_SHN_NORMAL (1u << 14)
#define CSTS_RDY   (1u << 0)
#define CSTS_CFS   (1u << 1)
#define CSTS_SHST_MASK (3u << 2)
#define CSTS_SHST_DONE (2u << 2)

#define QD             16u          // entries in every queue
#define NVME_MAX_CTRL  4
#define NVME_MAX_NS    4            // namespaces exposed per controller
#define PAGE           4096u

// admin opcodes
#define ADM_DELETE_SQ  0x00
#define ADM_CREATE_SQ  0x01
#define ADM_CREATE_CQ  0x05
#define ADM_IDENTIFY   0x06
#define ADM_SET_FEAT   0x09
// NVM opcodes
#define NVM_FLUSH      0x00
#define NVM_WRITE      0x01
#define NVM_READ       0x02

// each queue gets its own page (base must be page aligned)
// 16 entries * 64 B (SQ) or 16 B (CQ) fit in one
typedef struct {
    u8 asq[PAGE] __attribute__((aligned(4096)));
    u8 acq[PAGE] __attribute__((aligned(4096)));
    u8 isq[PAGE] __attribute__((aligned(4096)));
    u8 icq[PAGE] __attribute__((aligned(4096)));
    u8 prp[PAGE] __attribute__((aligned(4096)));        // PRP list page for transfers of more than two pages
} nvme_mem_t;

typedef struct {
    int index;
    volatile u8 *regs;
    u32 dstrd;                          // doorbell stride in bytes
    u32 to_ms;                          // worst-case time for CC.EN transitions
    u32 max_xfer;                       // bytes per command: min(bounce size, MDTS limit)
    nvme_mem_t *mem;
    u32 sq_tail[2], cq_head[2];         // [0] = admin, [1] = I/O
    u32 phase[2];                       // expected phase tag of the next CQ entry
    u32 qd[2];
    u16 next_cid;
    bool dead;
    bool ready;                         // controller enabled: shutdown only touches those
} nvme_ctrl_t;

typedef struct { nvme_ctrl_t *c; u32 nsid; u32 sector_size; } nvme_ns_t;

static nvme_mem_t mems[NVME_MAX_CTRL];
static nvme_ctrl_t ctrls[NVME_MAX_CTRL];
static nvme_ns_t nss[NVME_MAX_CTRL * NVME_MAX_NS];
static int n_ctrl = 0, n_ns = 0;
static bool probed = false;

static u32 rd32(nvme_ctrl_t *c, u32 off)          { return hw_read32(c->regs + off); }
static void wr32(nvme_ctrl_t *c, u32 off, u32 v)  { hw_write32(c->regs + off, v); }
static void wr64(nvme_ctrl_t *c, u32 off, u64 v)  { wr32(c, off, (u32)v); wr32(c, off + 4, (u32)(v >> 32)); }  // low dword first

static void logf1(const char *fmt, int a, u32 b, u32 cc) {
    char line[96];
    k_snprintf(line, sizeof line, fmt, a, b, cc);
    blk_log(line);
}

// queue plumbing

static u32 db_off(nvme_ctrl_t *c, u32 qid, int is_cq) { return DB_BASE + (2u * qid + (is_cq ? 1u : 0u)) * c->dstrd; }

// submits one command (q 0 = admin, 1 = io) and waits for completion
// returns 0, BLK_E_IO (status in *status), or BLK_E_TIMEOUT
static int nvme_cmd(nvme_ctrl_t *c, int q, const u32 sqe_in[16], u32 timeout_ms, u32 *result, u32 *status) {
    if (c->dead) return BLK_E_IO;
    u8 *sq = q ? c->mem->isq : c->mem->asq;
    volatile u32 *cq = (volatile u32 *)(q ? c->mem->icq : c->mem->acq);

    u32 sqe[16];
    k_memcpy(sqe, sqe_in, sizeof sqe);
    u16 cid = ++c->next_cid;
    if (cid == 0) cid = ++c->next_cid;                   // keep 0 unused: easier to spot in dumps
    sqe[0] = (sqe[0] & 0x0000FFFFu) | ((u32)cid << 16);

    k_memcpy(sq + 64u * c->sq_tail[q], sqe, 64);
    c->sq_tail[q] = (c->sq_tail[q] + 1) % c->qd[q];
    hw_mb();
    wr32(c, db_off(c, (u32)q, 0), c->sq_tail[q]);

    volatile u32 *e = cq + 4u * c->cq_head[q];
    int got = HW_WAIT((((e[3] >> 16) & 1u) == c->phase[q]) || (rd32(c, REG_CSTS) & CSTS_CFS), timeout_ms);
    if (rd32(c, REG_CSTS) & CSTS_CFS) { c->dead = true; return BLK_E_IO; }
    if (!got) { c->dead = true; return BLK_E_TIMEOUT; }   // a lost command cannot be retried safely: give up on the controller
    dma_rmb();

    u32 dw0 = e[0], dw3 = e[3];
    c->cq_head[q]++;
    if (c->cq_head[q] == c->qd[q]) { c->cq_head[q] = 0; c->phase[q] ^= 1u; }
    wr32(c, db_off(c, (u32)q, 1), c->cq_head[q]);

    if (result) *result = dw0;
    u32 st = dw3 >> 17;                                  // SC (7:0), SCT (10:8), CRD, M, DNR
    if (status) *status = st;
    if ((dw3 & 0xFFFFu) != cid) return BLK_E_IO;         // completion for a command we did not issue
    return st ? BLK_E_IO : 0;
}

static void sqe_init(u32 *s, u32 opc, u32 nsid) {
    k_memset(s, 0, 64);
    s[0] = opc;
    s[1] = nsid;
}
static void sqe_prp(u32 *s, u64 prp1, u64 prp2) {
    s[6] = (u32)prp1; s[7] = (u32)(prp1 >> 32);
    s[8] = (u32)prp2; s[9] = (u32)(prp2 >> 32);
}

static int identify(nvme_ctrl_t *c, u32 cns, u32 nsid, void *buf) {
    u32 s[16];
    sqe_init(s, ADM_IDENTIFY, nsid);
    sqe_prp(s, dma_addr(buf), 0);
    s[10] = cns;
    k_memset(buf, 0, PAGE);
    return nvme_cmd(c, 0, s, 5000, NULL, NULL);
}

// data path

static int nvme_rw(blk_dev_t *d, u64 lba, u32 count, void *buf, bool write) {
    nvme_ns_t *ns = (nvme_ns_t *)d->priv;
    nvme_ctrl_t *c = ns->c;
    u8 *b = (u8 *)buf;
    u8 *bb = (u8 *)blk_bounce();
    u32 per = c->max_xfer / ns->sector_size;
    while (count) {
        u32 n = count < per ? count : per;
        u32 bytes = n * ns->sector_size;
        if (write) k_memcpy(bb, b, bytes);

        u32 pages = (bytes + PAGE - 1) / PAGE;
        u64 prp2 = 0;
        if (pages == 2) prp2 = dma_addr(bb) + PAGE;
        else if (pages > 2) {
            u64 *list = (u64 *)c->mem->prp;
            for (u32 i = 1; i < pages; i++) list[i - 1] = dma_addr(bb) + (u64)i * PAGE;
            prp2 = dma_addr(list);
        }
        u32 s[16];
        sqe_init(s, write ? NVM_WRITE : NVM_READ, ns->nsid);
        sqe_prp(s, dma_addr(bb), prp2);
        s[10] = (u32)lba; s[11] = (u32)(lba >> 32);
        s[12] = n - 1;                                   // NLB is 0-based
        int r = nvme_cmd(c, 1, s, 10000, NULL, NULL);
        if (r) return r;
        if (!write) k_memcpy(b, bb, bytes);
        lba += n; b += bytes; count -= n;
    }
    return 0;
}

static int nvme_read (blk_dev_t *d, u64 lba, u32 count, void *buf)       { return nvme_rw(d, lba, count, buf, false); }
static int nvme_write(blk_dev_t *d, u64 lba, u32 count, const void *buf) { return nvme_rw(d, lba, count, (void *)buf, true); }

static int nvme_flush(blk_dev_t *d) {
    nvme_ns_t *ns = (nvme_ns_t *)d->priv;
    u32 s[16];
    sqe_init(s, NVM_FLUSH, ns->nsid);
    return nvme_cmd(ns->c, 1, s, 30000, NULL, NULL);
}

// controller bring-up

static void trim(char *s, int n) {
    s[n] = 0;
    while (n > 0 && (s[n - 1] == ' ' || s[n - 1] == 0)) s[--n] = 0;
}

static void enable_pci(const pci_device_t *d) {
    u16 cmd = pci_config_read16(d->bus, d->slot, d->func, 0x04);
    cmd |= 0x0006;                      // memory space + bus master
    cmd |= 0x0400;                      // INTx disable (we poll)
    pci_config_write16(d->bus, d->slot, d->func, 0x04, cmd);
}

static int wait_rdy(nvme_ctrl_t *c, u32 want) {
    int ok = HW_WAIT(((rd32(c, REG_CSTS) & CSTS_RDY) == want) || (rd32(c, REG_CSTS) & CSTS_CFS), c->to_ms);
    if (rd32(c, REG_CSTS) & CSTS_CFS) return BLK_E_IO;
    return ok ? 0 : BLK_E_TIMEOUT;
}

static void register_ns(nvme_ctrl_t *c, u32 nsid, const char *model, const char *serial) {
    if (n_ns >= NVME_MAX_CTRL * NVME_MAX_NS) return;
    u8 *id = (u8 *)blk_bounce();
    if (identify(c, 0, nsid, id) != 0) { logf1("nvme%d: identify namespace %d failed", c->index, nsid, 0); return; }

    u64 nsze = 0;
    for (int i = 7; i >= 0; i--) nsze = (nsze << 8) | id[i];
    u32 nlbaf = id[25];
    u32 flbas = id[26];
    u32 fmt = (flbas & 0x0Fu) | (((flbas >> 5) & 3u) << 4);
    if (fmt > nlbaf) { logf1("nvme%d ns%d: bad LBA format index", c->index, nsid, 0); return; }
    u32 lbaf = (u32)id[128 + 4 * fmt] | ((u32)id[129 + 4 * fmt] << 8) | ((u32)id[130 + 4 * fmt] << 16) | ((u32)id[131 + 4 * fmt] << 24);
    u32 ms = lbaf & 0xFFFFu, lbads = (lbaf >> 16) & 0xFFu;

    if (nsze == 0) return;                                          // inactive
    if (lbads < 9 || lbads > 12) { logf1("nvme%d ns%d: unsupported sector size 2^%d", c->index, nsid, lbads); return; }
    if (ms != 0 && (flbas & 0x10u)) { logf1("nvme%d ns%d: extended-LBA metadata format, not supported", c->index, nsid, 0); return; }

    nvme_ns_t *ns = &nss[n_ns++];
    ns->c = c; ns->nsid = nsid; ns->sector_size = 1u << lbads;

    blk_dev_t proto;
    k_memset(&proto, 0, sizeof proto);
    proto.kind = BLK_KIND_NVME;
    k_snprintf(proto.name, sizeof proto.name, "nvme%dn%d", c->index, (int)nsid);
    k_strcpy(proto.model, model);
    k_strcpy(proto.serial, serial);
    proto.sectors = nsze;
    proto.sector_size = ns->sector_size;
    proto.read = nvme_read; proto.write = nvme_write; proto.flush = nvme_flush;
    proto.priv = ns;
    if (!blk_register(&proto)) blk_log("nvme: block device table full");
}

static void probe_ctrl(const pci_device_t *d) {
    if (n_ctrl >= NVME_MAX_CTRL) return;
    nvme_ctrl_t *c = &ctrls[n_ctrl];
    k_memset(c, 0, sizeof *c);
    c->index = n_ctrl;
    c->mem = &mems[n_ctrl];

    u32 lo = pci_config_read32(d->bus, d->slot, d->func, 0x10);     // BAR0: 64-bit memory BAR
    u32 hi = pci_config_read32(d->bus, d->slot, d->func, 0x14);
    int wide = 0;
    u64 base = mmio_bar_base(lo, hi, &wide);
    if (!base) { logf1("nvme%d: BAR0 is not a memory BAR", c->index, 0, 0); return; }
    enable_pci(d);
    c->regs = (volatile u8 *)mmio_map(base, 0x2000);
    if (!c->regs) {
        logf1("nvme%d: BAR0 is above 4 GiB and cannot be mapped by this kernel (use the x86_64 build)", c->index, 0, 0);
        return;
    }

    u32 cap_lo = rd32(c, REG_CAP), cap_hi = rd32(c, REG_CAP + 4);
    if (cap_lo == 0xFFFFFFFFu && cap_hi == 0xFFFFFFFFu) { logf1("nvme%d: registers read as all-ones (device gone?)", c->index, 0, 0); return; }
    u32 mqes   = cap_lo & 0xFFFFu;
    u32 to     = (cap_lo >> 24) & 0xFFu;                            // worst-case ready time in 500 ms units
    u32 dstrd  = cap_hi & 0xFu;
    u32 css    = (cap_hi >> 5) & 0xFFu;
    u32 mpsmin = (cap_hi >> 16) & 0xFu;
    c->dstrd = 4u << dstrd;
    c->to_ms = (to + 1) * 500u;
    if (c->to_ms > 20000) c->to_ms = 20000;
    n_ctrl++;

    if (mpsmin != 0)     { logf1("nvme%d: minimum page size is larger than 4 KiB, not supported", c->index, 0, 0); return; }
    if (!(css & 1u))     { logf1("nvme%d: controller does not implement the NVM command set", c->index, 0, 0); return; }
    if (mqes + 1 < QD)   { logf1("nvme%d: queue size limit (%d) below 16 entries", c->index, mqes + 1, 0); return; }

    // reset: EN = 0, wait RDY = 0
    wr32(c, REG_CC, rd32(c, REG_CC) & ~CC_EN);
    if (wait_rdy(c, 0)) { logf1("nvme%d: controller does not come out of ready state", c->index, 0, 0); return; }

    k_memset(c->mem, 0, sizeof *c->mem);
    c->qd[0] = c->qd[1] = QD;
    c->phase[0] = c->phase[1] = 1;
    wr32(c, REG_AQA, ((QD - 1) << 16) | (QD - 1));
    wr64(c, REG_ASQ, dma_addr(c->mem->asq));
    wr64(c, REG_ACQ, dma_addr(c->mem->acq));

    // CC: EN, CSS = NVM, MPS = 0 (4 KiB), AMS = round robin, IOSQES = 6 (64 B), IOCQES = 4 (16 B)
    wr32(c, REG_CC, CC_EN | (6u << 16) | (4u << 20));
    int r = wait_rdy(c, CSTS_RDY);
    if (r) { logf1("nvme%d: controller never became ready (%d)", c->index, (u32)r, 0); return; }
    c->ready = true;

    // identify controller
    u8 *id = (u8 *)blk_bounce();
    r = identify(c, 1, 0, id);
    if (r) { logf1("nvme%d: IDENTIFY CONTROLLER failed (%d)", c->index, (u32)r, 0); return; }
    char serial[24], model[44];
    k_memcpy(serial, id + 4, 20);  trim(serial, 20);
    k_memcpy(model,  id + 24, 40); trim(model, 40);
    u32 mdts = id[77];
    c->max_xfer = BLK_BOUNCE_SIZE;
    if (mdts && (PAGE << mdts) < c->max_xfer) c->max_xfer = PAGE << mdts;
    u32 nn = (u32)id[516] | ((u32)id[517] << 8) | ((u32)id[518] << 16) | ((u32)id[519] << 24);

    // one I/O queue pair
    u32 s[16];
    sqe_init(s, ADM_SET_FEAT, 0);                                    // number of Queues: ask for 1 + 1 (0-based 0)
    s[10] = 0x07; s[11] = 0;
    nvme_cmd(c, 0, s, 5000, NULL, NULL);                             // informational only, the creation below is the real test

    sqe_init(s, ADM_CREATE_CQ, 0);
    sqe_prp(s, dma_addr(c->mem->icq), 0);
    s[10] = ((QD - 1) << 16) | 1u;                                   // QSIZE, QID = 1
    s[11] = 1u;                                                      // PC = physically contiguous, interrupts off
    r = nvme_cmd(c, 0, s, 5000, NULL, NULL);
    if (r) { logf1("nvme%d: Create I/O CQ failed (%d)", c->index, (u32)r, 0); return; }

    sqe_init(s, ADM_CREATE_SQ, 0);
    sqe_prp(s, dma_addr(c->mem->isq), 0);
    s[10] = ((QD - 1) << 16) | 1u;
    s[11] = (1u << 16) | 1u;                                         // CQID = 1, PC
    r = nvme_cmd(c, 0, s, 5000, NULL, NULL);
    if (r) { logf1("nvme%d: Create I/O SQ failed (%d)", c->index, (u32)r, 0); return; }

    // namespaces: the active list (CNS 2) if the controller has it (NVMe 1.1+), else just NSID 1
    u32 found = 0;
    u32 list[NVME_MAX_NS];
    r = identify(c, 2, 0, id);
    if (r == 0) {
        for (u32 i = 0; i < NVME_MAX_NS; i++) {
            u32 v = (u32)id[4 * i] | ((u32)id[4 * i + 1] << 8) | ((u32)id[4 * i + 2] << 16) | ((u32)id[4 * i + 3] << 24);
            if (v == 0) break;
            list[found++] = v;
        }
    } else if (nn >= 1) {
        list[found++] = 1;
    }
    for (u32 i = 0; i < found; i++) register_ns(c, list[i], model, serial);
    if (found == 0) logf1("nvme%d: controller has no active namespace", c->index, 0, 0);
}

int nvme_init(void) {
    if (probed) return n_ns;
    probed = true;
    int total = pci_device_count();
    for (int i = 0; i < total; i++) {
        const pci_device_t *d = pci_device_at(i);
        if (d && d->class_code == 0x01 && d->subclass == 0x08 && d->prog_if == 0x02) probe_ctrl(d);
    }
    return n_ns;
}

void nvme_shutdown_all(void) {
    for (int i = 0; i < n_ctrl; i++) {
        nvme_ctrl_t *c = &ctrls[i];
        if (!c->ready || c->dead) continue;
        wr32(c, REG_CC, (rd32(c, REG_CC) & ~(3u << 14)) | CC_SHN_NORMAL);
        HW_WAIT((rd32(c, REG_CSTS) & CSTS_SHST_MASK) == CSTS_SHST_DONE, 2000);
        c->dead = true;                                              // no further commands: the controller is quiesced
    }
}

int  nvme_module_init(void) { return nvme_init(); }
void nvme_module_exit(void) { }
int  nvme_controller_count(void) { return n_ctrl; }

#ifdef HOST_TEST
void nvme_test_reset(void) { probed = false; n_ctrl = n_ns = 0; }
#endif
