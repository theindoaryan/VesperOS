// SPDX-License-Identifier: BSD-3-Clause
// Copyright (C) 2026 the VesperOS project authors
// xHCI host controller driver, see xhci.h
#include "../include/dma.h"
#include "../include/mmio.h"
#include "xhci.h"
#include "pci.h"
#include "hid.h"
#include "hwio.h"
#include "usbhid.h"
#include "../kernel/athenalibc.h"

typedef struct __attribute__((packed, aligned(16))) {
    // volatile: the controller reads/writes these via dma, the cycle bit in 'control' must be written last
    volatile u32 p_lo;
    volatile u32 p_hi;
    volatile u32 status;
    volatile u32 control;
} trb_t;

#define TRB_CYCLE        0x1u
#define TRB_TYPE(t)      ((u32)(t) << 10)
#define TRB_GET_TYPE(c)  (((c) >> 10) & 0x3Fu)

#define TT_NORMAL          1
#define TT_SETUP_STAGE     2
#define TT_DATA_STAGE      3
#define TT_STATUS_STAGE    4
#define TT_LINK            6
#define TT_ENABLE_SLOT     9
#define TT_DISABLE_SLOT    10
#define TT_ADDRESS_DEVICE  11
#define TT_CONFIGURE_EP    12
#define TT_EVALUATE_CTX    13
#define TT_RESET_EP        14
#define TT_SET_TR_DEQ      16
#define TT_TRANSFER_EVENT  32
#define TT_CMD_COMPLETION  33
#define TT_PORT_STATUS_CHG 34

#define CC_SUCCESS 1u
#define CC_SHORT   13u

#define MAX_HC          3        // controllers driven at once
#define MAX_DEV_SLOTS   8        // devices per controller, xhci slot ids 1..8
#define MAX_EPS         8        // hid endpoints being read, all controllers together
#define CMD_RING_TRBS   16
#define EVT_RING_TRBS   64
#define XFER_RING_TRBS  16
#define SCRATCH_ARR_MAX 64       // scratchpad pages one controller may ask for
#define SCRATCH_POOL    96       // pages shared by all controllers
#define CTL_BUF         1024     // biggest descriptor we read in one go
#define CFG_KEEP        256      // config descriptor bytes kept for lsusb
#define RD_KEEP         512      // report descriptor bytes kept per device for lsusb

// dma memory of one controller, 4 KiB / 64 KiB rules from the spec (table 6-1) are checked below
// everything is 64-byte aligned, contexts sit on their own page, one block is 32 KiB so it never crosses 64 KiB
typedef struct {
    u64   dcbaa[256]                    __attribute__((aligned(64)));
    trb_t cmd_ring[CMD_RING_TRBS]       __attribute__((aligned(64)));
    u8    erst[16]                      __attribute__((aligned(64)));
    u64   scratch_arr[SCRATCH_ARR_MAX]  __attribute__((aligned(64)));
    trb_t evt_ring[EVT_RING_TRBS]       __attribute__((aligned(64)));
    u8    input_ctx[33 * 64]            __attribute__((aligned(4096)));          // 33 contexts of up to 64 bytes
    u8    ctl_buf[CTL_BUF]              __attribute__((aligned(64)));
    trb_t ep0_ring[MAX_DEV_SLOTS + 1][XFER_RING_TRBS] __attribute__((aligned(64)));
    u8    device_ctx[MAX_DEV_SLOTS + 1][2048] __attribute__((aligned(4096)));    // 32 contexts of up to 64 bytes
} __attribute__((aligned(32768))) hc_dma_t;

static hc_dma_t xhci_dma[MAX_HC];
static u8 scratchpad_bufs[SCRATCH_POOL][4096] __attribute__((aligned(4096)));
static int scratch_next = 0;

#define OFF_OK(m, align) (__builtin_offsetof(hc_dma_t, m) % (align) == 0)
_Static_assert(sizeof(hc_dma_t) == 32768, "one controller's dma block must be exactly 32 KiB");
_Static_assert(OFF_OK(dcbaa, 64) && OFF_OK(cmd_ring, 64) && OFF_OK(erst, 64) && OFF_OK(scratch_arr, 64) &&
               OFF_OK(evt_ring, 64) && OFF_OK(input_ctx, 4096) && OFF_OK(ep0_ring, 64) && OFF_OK(device_ctx, 4096),
               "xHCI structure alignment");
_Static_assert(sizeof(((hc_dma_t *)0)->dcbaa) <= 4096 && sizeof(((hc_dma_t *)0)->input_ctx) <= 4096, "must fit one page");
_Static_assert(__builtin_offsetof(hc_dma_t, dcbaa) / 4096 == (__builtin_offsetof(hc_dma_t, dcbaa) + 2047) / 4096, "dcbaa crosses a page");

typedef struct {
    u8  used, port, speed, nifs, cfg_value, dclass;
    u16 vid, pid, cfg_len;
    u32 ep0_enq; u8 ep0_cyc;
    usbhid_iface_t ifs[USBHID_MAX_IFACES];
    u8  claimed[USBHID_MAX_IFACES];                  // 0 = not used, 1 = keyboard, 2 = mouse
    u16 rd_len[USBHID_MAX_IFACES], rd_off[USBHID_MAX_IFACES];   // report descriptor copies for lsusb
    u16 rd_used;
    u8  raw_cfg[CFG_KEEP];
    u8  rd_store[RD_KEEP];
} xslot_t;

typedef struct {
    int  present;
    u8   idx;
    u8   bus, slot, func;
    u16  pci_vid, pci_did;
    uptr cap, op, rt, db;
    u8   ctx_sz, max_ports, n_slots, ppc, handoff;
    u16  hciver; u32 usbsts;
    u8   scratch;
    u32  cmd_enq; u8 cmd_cyc; u32 evt_deq; u8 evt_cyc;
    u8   cmd_done, ctl_done, cmd_slot, ctl_slot; u32 cmd_cc, ctl_cc;
    u32  port_dirty, port_failed;
    u8   port_slot[32];
    xslot_t slots[MAX_DEV_SLOTS + 1];
    hc_dma_t *dma;
    // what happened during bring-up
    u8   conn, speed; u32 sc_before, sc_after;
    const char *step, *fail_step;
    u32  ccode, cmd_to, xfer_to;
} xhci_hc_t;

static xhci_hc_t hcs[MAX_HC];
static int hc_count = 0;

typedef struct {
    trb_t xfer_ring[XFER_RING_TRBS] __attribute__((aligned(64)));
    u8    report_buf[64]            __attribute__((aligned(64)));
    usbhid_kbd_t kbd;
    hid_device_t *hid;
    xhci_hc_t *hc;
    u32  enq; u8 cyc;
    u8   slot, dci, in_use, is_kbd, iface, report_len, need_recover, errs;
    u32  events, last_cc, nerr;
} hid_ep_t;

static hid_ep_t hid_devs[MAX_EPS] __attribute__((aligned(4096)));    // each holds a transfer ring, kept inside one 64 KiB window
_Static_assert(sizeof(hid_devs) <= 4096, "hid_devs outgrew its page");

// ---- registers

static inline u32  rd(uptr a)           { return hw_read32((volatile void *)a); }
static inline void wr(uptr a, u32 v)    { hw_write32((volatile void *)a, v); }
static inline void wr64(uptr a, u64 v)  { wr(a, (u32)v); wr(a + 4, (u32)(v >> 32)); }

#define USBCMD(h)    ((h)->op + 0x00)
#define USBSTS(h)    ((h)->op + 0x04)
#define PAGESIZE(h)  ((h)->op + 0x08)
#define CRCR(h)      ((h)->op + 0x18)
#define DCBAAP(h)    ((h)->op + 0x30)
#define CONFIG(h)    ((h)->op + 0x38)
#define PORTSC(h, n) ((h)->op + 0x400 + (u32)(n) * 0x10)
#define IR0_ERSTSZ(h) ((h)->rt + 0x28)
#define IR0_ERSTBA(h) ((h)->rt + 0x30)
#define IR0_ERDP(h)   ((h)->rt + 0x38)
#define DB(h, n)     ((h)->db + (u32)(n) * 4)

#define USBCMD_RS    0x1u
#define USBCMD_HCRST 0x2u
#define USBSTS_HCH   0x1u
#define USBSTS_CNR   (1u << 11)

#define PORTSC_CCS   (1u << 0)
#define PORTSC_PED   (1u << 1)
#define PORTSC_PR    (1u << 4)
#define PORTSC_PP    (1u << 9)
#define PORTSC_CSC   (1u << 17)
#define PORTSC_PRC   (1u << 21)
#define PORTSC_CHANGES 0x00FE0000u                   // CSC PEC WRC OCC PRC PLC CEC, write 1 to clear
// bits that are safe to write back: read-only ones are ignored, PED (write 1 disables) and the change bits are left out
#define PORTSC_KEEP  0x4E00FFE9u

static void delay_ms(u32 ms) { HW_WAIT(0, ms); }

// ---- context helpers (32 or 64 byte entries)

static u32 *ic_ctl(xhci_hc_t *h)           { return (u32 *)h->dma->input_ctx; }
static u32 *ic_slot(xhci_hc_t *h)          { return (u32 *)(h->dma->input_ctx + h->ctx_sz); }
static u32 *ic_ep(xhci_hc_t *h, u8 dci)    { return (u32 *)(h->dma->input_ctx + (u32)h->ctx_sz * (1u + dci)); }

// ---- rings

static void trb_set(trb_t *t, u32 lo, u32 hi, u32 status, u32 control) {
    t->p_lo = lo; t->p_hi = hi; t->status = status; t->control = control;
}

// one TRB onto a ring, the last entry of every ring is a link back to the start
static void ring_put(trb_t *ring, int n, u32 *enq, u8 *cyc, u32 lo, u32 hi, u32 status, u32 control) {
    trb_set(&ring[*enq], lo, hi, status, (control & ~TRB_CYCLE) | (*cyc ? TRB_CYCLE : 0));
    (*enq)++;
    if (*enq >= (u32)(n - 1)) {
        trb_set(&ring[n - 1], dma_lo(ring), dma_hi(ring), 0, TRB_TYPE(TT_LINK) | 0x2u | (*cyc ? TRB_CYCLE : 0));
        *enq = 0;
        *cyc ^= 1;
    }
}

static void erdp_update(xhci_hc_t *h) {
    wr64(IR0_ERDP(h), dma_addr(&h->dma->evt_ring[h->evt_deq]) | (1u << 3));   // bit 3 clears event handler busy
}

// ---- hid endpoints (the report side)

static void hid_ep_arm(hid_ep_t *e) {
    ring_put(e->xfer_ring, XFER_RING_TRBS, &e->enq, &e->cyc, dma_lo(e->report_buf), dma_hi(e->report_buf),
             e->report_len, TRB_TYPE(TT_NORMAL) | (1u << 5) | (1u << 2));      // IOC + ISP
    hw_mb();
    wr(DB(e->hc, e->slot), e->dci);
}

static void hid_ep_event(hid_ep_t *e, u32 cc, u32 resid) {
    e->events++; e->last_cc = cc;
    if (cc != CC_SUCCESS && cc != CC_SHORT) {      // the endpoint halted, recovered from xhci_poll()
        e->nerr++; e->need_recover = 1;
        return;
    }
    e->errs = 0;
    u32 got = e->report_len > resid ? e->report_len - resid : 0;
    if (e->is_kbd) {
        usbhid_kbd_report(&e->kbd, e->report_buf, (u16)got, hw_now_ms(), hid_push_key);
    } else if (got >= 3) {
        u8 b = e->report_buf[0];
        hid_push_mouse_packet((s8)e->report_buf[1], (s8)(-(s8)e->report_buf[2]), (b & 1) != 0, (b & 2) != 0, (b & 4) != 0);
    }
    hid_ep_arm(e);
}

// ---- events

static void handle_event(xhci_hc_t *h, const trb_t *ev) {
    u32 c = ev->control, st = ev->status;
    u32 type = TRB_GET_TYPE(c);
    if (type == TT_CMD_COMPLETION) {
        h->cmd_cc = (st >> 24) & 0xFFu;
        h->cmd_slot = (u8)((c >> 24) & 0xFFu);
        h->ccode = h->cmd_cc;
        h->cmd_done = 1;
    } else if (type == TT_TRANSFER_EVENT) {
        u8 slot = (u8)((c >> 24) & 0xFFu), dci = (u8)((c >> 16) & 0x1Fu);
        u32 cc = (st >> 24) & 0xFFu;
        if (dci == 1) {
            if (slot == h->ctl_slot) { h->ctl_cc = cc; h->ctl_done = 1; }
        } else {
            for (int i = 0; i < MAX_EPS; i++) {
                hid_ep_t *e = &hid_devs[i];
                if (e->in_use && e->hc == h && e->slot == slot && e->dci == dci) { hid_ep_event(e, cc, st & 0xFFFFFFu); break; }
            }
        }
    } else if (type == TT_PORT_STATUS_CHG) {
        u32 port = (ev->p_lo >> 24) & 0xFFu;
        if (port >= 1 && port <= 32) h->port_dirty |= 1u << (port - 1);
    }
}

// handles whatever the controller has posted, returns how many events
static int pump(xhci_hc_t *h) {
    int n = 0;
    while (n < 32) {
        trb_t *ev = &h->dma->evt_ring[h->evt_deq];
        if ((ev->control & TRB_CYCLE) != h->evt_cyc) break;
        dma_rmb();                                  // the event is valid: only now read what it describes
        handle_event(h, ev);
        h->evt_deq++;
        if (h->evt_deq >= EVT_RING_TRBS) { h->evt_deq = 0; h->evt_cyc ^= 1; }
        erdp_update(h);
        n++;
    }
    return n;
}

static int post_command(xhci_hc_t *h, u32 lo, u32 hi, u32 status, u32 control, u8 *slot_out, u32 *cc_out) {
    h->cmd_done = 0;
    ring_put(h->dma->cmd_ring, CMD_RING_TRBS, &h->cmd_enq, &h->cmd_cyc, lo, hi, status, control);
    hw_mb();
    wr(DB(h, 0), 0);
    if (!HW_WAIT((pump(h), h->cmd_done), 1000)) { h->cmd_to++; return 0; }
    if (slot_out) *slot_out = h->cmd_slot;
    if (cc_out) *cc_out = h->cmd_cc;
    return h->cmd_cc == CC_SUCCESS;
}

static int reset_ep(xhci_hc_t *h, u8 slot, u8 dci) {
    return post_command(h, 0, 0, 0, TRB_TYPE(TT_RESET_EP) | ((u32)dci << 16) | ((u32)slot << 24), NULL, NULL);
}
static int set_tr_deq(xhci_hc_t *h, u8 slot, u8 dci, const void *ring) {
    return post_command(h, dma_lo(ring) | 1u, dma_hi(ring), 0, TRB_TYPE(TT_SET_TR_DEQ) | ((u32)dci << 16) | ((u32)slot << 24), NULL, NULL);
}

// ---- control transfers on ep0

static void ep0_restart(xhci_hc_t *h, u8 slot) {
    xslot_t *s = &h->slots[slot];
    k_memset(h->dma->ep0_ring[slot], 0, sizeof h->dma->ep0_ring[slot]);
    s->ep0_enq = 0; s->ep0_cyc = 1;
}

// bm = bmRequestType (bit 7 = device to host), len 0 = no data stage, returns 1 on success
static int ctl_xfer(xhci_hc_t *h, u8 slot, u8 bm, u8 req, u16 val, u16 idx, void *buf, u16 len) {
    xslot_t *s = &h->slots[slot];
    trb_t *ring = h->dma->ep0_ring[slot];
    int in = (bm & 0x80) != 0;
    if (len > CTL_BUF) return 0;
    u8 setup[8] = { bm, req, (u8)val, (u8)(val >> 8), (u8)idx, (u8)(idx >> 8), (u8)len, (u8)(len >> 8) };
    u32 s_lo = (u32)setup[0] | ((u32)setup[1] << 8) | ((u32)setup[2] << 16) | ((u32)setup[3] << 24);
    u32 s_hi = (u32)setup[4] | ((u32)setup[5] << 8) | ((u32)setup[6] << 16) | ((u32)setup[7] << 24);

    if (len && !in) k_memcpy(h->dma->ctl_buf, buf, len);
    else if (len) k_memset(h->dma->ctl_buf, 0, len);

    h->ctl_done = 0; h->ctl_slot = slot;
    u32 trt = len == 0 ? 0u : (in ? 3u : 2u);
    ring_put(ring, XFER_RING_TRBS, &s->ep0_enq, &s->ep0_cyc, s_lo, s_hi, 8, TRB_TYPE(TT_SETUP_STAGE) | (1u << 6) | (trt << 16));
    if (len)
        ring_put(ring, XFER_RING_TRBS, &s->ep0_enq, &s->ep0_cyc, dma_lo(h->dma->ctl_buf), dma_hi(h->dma->ctl_buf), len,
                 TRB_TYPE(TT_DATA_STAGE) | (in ? (1u << 16) : 0));
    ring_put(ring, XFER_RING_TRBS, &s->ep0_enq, &s->ep0_cyc, 0, 0, 0,
             TRB_TYPE(TT_STATUS_STAGE) | ((len == 0 || !in) ? (1u << 16) : 0) | (1u << 5));
    hw_mb();
    wr(DB(h, slot), 1);

    if (!HW_WAIT((pump(h), h->ctl_done), 500)) { h->xfer_to++; return 0; }
    u32 cc = h->ctl_cc;
    if (cc == CC_SUCCESS || cc == CC_SHORT) {
        if (len && in) k_memcpy(buf, h->dma->ctl_buf, len);
        return 1;
    }
    h->ccode = cc;                                  // stall or transaction error: ep0 is halted, put it back in service
    if (reset_ep(h, slot, 1)) { ep0_restart(h, slot); set_tr_deq(h, slot, 1, h->dma->ep0_ring[slot]); }
    return 0;
}

static int get_descriptor(xhci_hc_t *h, u8 slot, u8 type, u8 index, void *buf, u16 len) {
    return ctl_xfer(h, slot, 0x80, 0x06, (u16)((type << 8) | index), 0, buf, len);
}

// ---- ports

static u8 port_reset(xhci_hc_t *h, u8 p) {
    u32 sc = rd(PORTSC(h, p));
    if (!(sc & PORTSC_CCS)) return 0;
    wr(PORTSC(h, p), (sc & PORTSC_KEEP) | PORTSC_PR | (sc & PORTSC_CHANGES));
    int ok = HW_WAIT(rd(PORTSC(h, p)) & PORTSC_PRC, 500);
    sc = rd(PORTSC(h, p));
    wr(PORTSC(h, p), (sc & PORTSC_KEEP) | PORTSC_PRC);
    delay_ms(10);                                   // usb reset recovery time
    sc = rd(PORTSC(h, p));
    h->sc_after = sc;
    if (!ok || !(sc & PORTSC_PED) || !(sc & PORTSC_CCS)) return 0;
    return (u8)((sc >> 10) & 0xFu);
}

// ---- device bring-up

static u16 default_ep0_mps(u8 speed) { return speed >= 4 ? 512 : (speed == 2 ? 8 : 64); }

static void note_step(xhci_hc_t *h, const char *s) { h->step = s; }

static void hex2(char *o, u8 v) { static const char d[] = "0123456789abcdef"; o[0] = d[v >> 4]; o[1] = d[v & 15]; }

static hid_ep_t *ep_alloc(void) {
    for (int i = 0; i < MAX_EPS; i++) if (!hid_devs[i].in_use) return &hid_devs[i];
    return NULL;
}

// fill one interrupt IN endpoint context, same layout in the input context and in docs (xhci 6.2.3)
static void ep_ctx_interrupt_in(u32 *d, u8 speed, const usbhid_iface_t *f, const hid_ep_t *e) {
    u16 mps = f->ep_mps & 0x7FFu, burst = (f->ep_mps >> 11) & 3u;
    u32 esit = (u32)mps * (burst + 1);
    u64 tr = dma_addr(e->xfer_ring) | 1u;
    d[0] = (u32)usbhid_xhci_interval(speed, f->ep_interval) << 16;
    d[1] = (3u << 1) | (7u << 3) | ((speed >= 3 ? burst : 0u) << 8) | ((u32)mps << 16);     // CErr 3, interrupt IN
    d[2] = (u32)tr; d[3] = (u32)(tr >> 32);
    d[4] = esit | (esit << 16);                     // average TRB length, max ESIT payload: must not be 0 for interrupt endpoints
}

// returns -1 if the device could not be identified (it gets dropped), else the number of endpoints being read
// a device we can read but not drive stays listed in lsusb with "(no driver)"
static int bring_up(xhci_hc_t *h, u8 slot) {
    xslot_t *s = &h->slots[slot];
    hc_dma_t *dm = h->dma;
    u32 cc = 0;

    k_memset(dm->device_ctx[slot], 0, sizeof dm->device_ctx[slot]);
    dm->dcbaa[slot] = dma_addr(dm->device_ctx[slot]);
    ep0_restart(h, slot);

    u16 mps = default_ep0_mps(s->speed);
    k_memset(dm->input_ctx, 0, sizeof dm->input_ctx);
    ic_ctl(h)[1] = 0x3u;                                                          // add slot + ep0
    ic_slot(h)[0] = ((u32)s->speed << 20) | (1u << 27);
    ic_slot(h)[1] = (u32)(s->port + 1) << 16;
    {
        u32 *e0 = ic_ep(h, 1);
        u64 tr = dma_addr(dm->ep0_ring[slot]) | 1u;
        e0[1] = (3u << 1) | (4u << 3) | ((u32)mps << 16);                         // CErr 3, control
        e0[2] = (u32)tr; e0[3] = (u32)(tr >> 32);
        e0[4] = 8;
    }
    note_step(h, "ADDRESS_DEVICE");
    if (!post_command(h, dma_lo(dm->input_ctx), dma_hi(dm->input_ctx), 0, TRB_TYPE(TT_ADDRESS_DEVICE) | ((u32)slot << 24), NULL, &cc)) return -1;

    u8 dd[18]; k_memset(dd, 0, sizeof dd);
    note_step(h, "GET_DESCRIPTOR(device,8)");
    if (!get_descriptor(h, slot, 0x01, 0, dd, 8)) return -1;
    u16 real = s->speed >= 4 ? (dd[7] < 16 ? (u16)(1u << dd[7]) : 0) : dd[7];
    if (real && real != mps) {                                                    // first guess was wrong, tell the controller
        k_memset(dm->input_ctx, 0, sizeof dm->input_ctx);
        ic_ctl(h)[1] = 0x2u;
        ic_ep(h, 1)[1] = (3u << 1) | (4u << 3) | ((u32)real << 16);
        post_command(h, dma_lo(dm->input_ctx), dma_hi(dm->input_ctx), 0, TRB_TYPE(TT_EVALUATE_CTX) | ((u32)slot << 24), NULL, &cc);
    }
    note_step(h, "GET_DESCRIPTOR(device,18)");
    if (!get_descriptor(h, slot, 0x01, 0, dd, 18)) return -1;
    s->dclass = dd[4]; s->vid = (u16)(dd[8] | (dd[9] << 8)); s->pid = (u16)(dd[10] | (dd[11] << 8));

    static u8 cfg[512];                                                           // one enumeration at a time
    k_memset(cfg, 0, sizeof cfg);
    note_step(h, "GET_DESCRIPTOR(config,9)");
    if (!get_descriptor(h, slot, 0x02, 0, cfg, 9)) return -1;
    u16 total = (u16)(cfg[2] | (cfg[3] << 8));
    if (total < 9) return -1;
    if (total > sizeof cfg) total = sizeof cfg;
    note_step(h, "GET_DESCRIPTOR(config,full)");
    if (!get_descriptor(h, slot, 0x02, 0, cfg, total)) return -1;
    s->cfg_value = cfg[5]; s->cfg_len = total;
    k_memcpy(s->raw_cfg, cfg, total < CFG_KEEP ? total : CFG_KEEP);
    s->nifs = (u8)usbhid_parse_config(cfg, total, s->ifs, USBHID_MAX_IFACES);

    note_step(h, "SET_CONFIGURATION");
    if (!ctl_xfer(h, slot, 0x00, 0x09, s->cfg_value, 0, NULL, 0)) { h->fail_step = h->step; return 0; }

    // pick the typing interface: a boot keyboard if there is one, else the first interface whose report descriptor
    // has keys in it. one boot mouse as well. everything else (media keys, vendor, config channel) is left alone
    int kbd = -1, mouse = -1;
    usbhid_kbd_layout_t lay;
    k_memset(&lay, 0, sizeof lay);
    for (int i = 0; i < s->nifs; i++) {
        usbhid_iface_t *f = &s->ifs[i];
        if (f->cls != 3 || !f->ep_addr || (f->ep_mps & 0x7FF) > 64 || (f->ep_mps & 0x7FF) == 0) continue;
        if (f->subclass == 1 && f->protocol == 1 && kbd < 0) { kbd = i; usbhid_boot_layout(&lay); }
        else if (f->subclass == 1 && f->protocol == 2 && mouse < 0) mouse = i;
    }
    note_step(h, "GET_DESCRIPTOR(report)");
    for (int i = 0; i < s->nifs; i++) {                                            // read every hid report descriptor (lsusb shows them)
        usbhid_iface_t *f = &s->ifs[i];
        if (f->cls != 3 || f->report_len == 0 || f->report_len > CTL_BUF) continue;
        static u8 rd_buf[CTL_BUF];
        if (!ctl_xfer(h, slot, 0x81, 0x06, 0x2200, f->number, rd_buf, f->report_len)) continue;
        u16 keep = f->report_len;
        if (keep > RD_KEEP - s->rd_used) keep = (u16)(RD_KEEP - s->rd_used);
        k_memcpy(s->rd_store + s->rd_used, rd_buf, keep);
        s->rd_off[i] = s->rd_used; s->rd_len[i] = keep; s->rd_used = (u16)(s->rd_used + keep);
        if (kbd < 0 && f->ep_addr && (f->ep_mps & 0x7FF) > 0 && (f->ep_mps & 0x7FF) <= 64 && usbhid_parse_report_desc(rd_buf, f->report_len, &lay)) kbd = i;
    }
    if (kbd < 0 && mouse < 0) { h->fail_step = "no hid keyboard or mouse interface"; return 0; }

    // SET_PROTOCOL(boot) on boot interfaces so the report format is the fixed one
    if (kbd >= 0 && s->ifs[kbd].subclass == 1) ctl_xfer(h, slot, 0x21, 0x0B, 0, s->ifs[kbd].number, NULL, 0);
    if (mouse >= 0) ctl_xfer(h, slot, 0x21, 0x0B, 0, s->ifs[mouse].number, NULL, 0);

    int pick[2] = { kbd, mouse };
    hid_ep_t *eps[2] = { NULL, NULL };
    u8 maxdci = 0;
    k_memset(dm->input_ctx, 0, sizeof dm->input_ctx);
    u32 add = 1u;
    for (int k = 0; k < 2; k++) {
        if (pick[k] < 0) continue;
        usbhid_iface_t *f = &s->ifs[pick[k]];
        hid_ep_t *e = ep_alloc();
        if (!e) break;
        k_memset(e, 0, sizeof *e);
        e->hc = h; e->slot = slot; e->in_use = 0; e->iface = f->number;
        e->dci = (u8)(2u * (f->ep_addr & 0x0Fu) + 1u);
        e->is_kbd = (k == 0);
        u16 m = f->ep_mps & 0x7FF;
        e->report_len = (u8)m;
        e->cyc = 1;
        if (e->is_kbd) usbhid_kbd_init(&e->kbd, &lay);
        ep_ctx_interrupt_in(ic_ep(h, e->dci), s->speed, f, e);
        add |= 1u << e->dci;
        if (e->dci > maxdci) maxdci = e->dci;
        eps[k] = e;
        e->in_use = 2;                                                            // reserved until configured
    }
    if (!maxdci) { h->fail_step = "no free endpoint slot"; return 0; }
    ic_ctl(h)[1] = add;
    k_memcpy(ic_slot(h), dm->device_ctx[slot], 32);                               // current slot context, then raise the entry count
    ic_slot(h)[0] = (ic_slot(h)[0] & ~(0x1Fu << 27)) | ((u32)maxdci << 27);
    note_step(h, "CONFIGURE_ENDPOINT");
    if (!post_command(h, dma_lo(dm->input_ctx), dma_hi(dm->input_ctx), 0, TRB_TYPE(TT_CONFIGURE_EP) | ((u32)slot << 24), NULL, &cc)) {
        for (int k = 0; k < 2; k++) if (eps[k]) eps[k]->in_use = 0;
        h->fail_step = h->step;
        return 0;
    }
    int claimed = 0;
    for (int k = 0; k < 2; k++) {
        hid_ep_t *e = eps[k];
        if (!e) continue;
        e->in_use = 1;
        s->claimed[pick[k]] = e->is_kbd ? 1 : 2;
        e->hid = hid_register(e->is_kbd ? "usb-keyboard (xhci)" : "usb-mouse (xhci)", e->is_kbd ? HID_KEYBOARD : HID_MOUSE);
        hid_ep_arm(e);
        claimed++;
    }
    return claimed;
}

static void teardown(xhci_hc_t *h, u8 slot) {
    xslot_t *s = &h->slots[slot];
    for (int i = 0; i < MAX_EPS; i++) {
        hid_ep_t *e = &hid_devs[i];
        if (e->in_use && e->hc == h && e->slot == slot) { hid_unregister(e->hid); e->in_use = 0; }
    }
    post_command(h, 0, 0, 0, TRB_TYPE(TT_DISABLE_SLOT) | ((u32)slot << 24), NULL, NULL);
    h->dma->dcbaa[slot] = 0;
    h->port_slot[s->port] = 0;
    s->used = 0;
}

static int enumerate_port(xhci_hc_t *h, u8 p) {
    h->conn++; h->sc_before = rd(PORTSC(h, p));
    note_step(h, "port reset");
    u8 speed = port_reset(h, p);
    if (!speed) return 0;
    h->speed = speed;
    u8 slot = 0; u32 cc = 0;
    note_step(h, "ENABLE_SLOT");
    if (!post_command(h, 0, 0, 0, TRB_TYPE(TT_ENABLE_SLOT), &slot, &cc) || slot == 0 || slot > MAX_DEV_SLOTS) return 0;
    xslot_t *s = &h->slots[slot];
    k_memset(s, 0, sizeof *s);
    s->used = 1; s->port = p; s->speed = speed;
    h->port_slot[p] = slot;
    int r = bring_up(h, slot);
    if (r < 0) { h->fail_step = h->step; teardown(h, slot); return 0; }
    h->step = "done";
    return 1;
}

// ---- hot plug and recovery, run from xhci_poll() only

static void service_eps(xhci_hc_t *h) {
    for (int i = 0; i < MAX_EPS; i++) {
        hid_ep_t *e = &hid_devs[i];
        if (e->in_use != 1 || e->hc != h || !e->need_recover) continue;
        e->need_recover = 0;
        if (++e->errs > 16) { e->in_use = 0; hid_unregister(e->hid); continue; }   // give up, a disconnect will clean the rest
        k_memset(e->xfer_ring, 0, sizeof e->xfer_ring);
        e->enq = 0; e->cyc = 1;
        reset_ep(h, e->slot, e->dci);
        if (set_tr_deq(h, e->slot, e->dci, e->xfer_ring)) hid_ep_arm(e);
    }
}

static void service_ports(xhci_hc_t *h) {
    u32 m = h->port_dirty;
    h->port_dirty = 0;
    for (u8 p = 0; p < h->max_ports && m; p++) {
        u32 bit = 1u << p;
        if (!(m & bit)) continue;
        m &= ~bit;
        u32 sc = rd(PORTSC(h, p));
        if (sc & PORTSC_CHANGES) wr(PORTSC(h, p), (sc & PORTSC_KEEP) | (sc & PORTSC_CHANGES));
        if (h->port_slot[p] && (!(sc & PORTSC_CCS) || (sc & PORTSC_CSC))) teardown(h, h->port_slot[p]);   // unplugged or replaced
        if (!(sc & PORTSC_CCS)) { h->port_failed &= ~bit; continue; }
        if (h->port_slot[p] || (h->port_failed & bit)) continue;
        delay_ms(100);                                                            // let the connection settle
        if (!enumerate_port(h, p)) h->port_failed |= bit;
    }
}

static int in_poll = 0;

void xhci_poll(void) {
    if (in_poll) return;
    in_poll = 1;
    u32 now = hw_now_ms();
    for (int i = 0; i < hc_count; i++) {
        xhci_hc_t *h = &hcs[i];
        if (!h->present) continue;
        pump(h);
        service_eps(h);
        service_ports(h);
    }
    for (int i = 0; i < MAX_EPS; i++) {
        hid_ep_t *e = &hid_devs[i];
        if (e->in_use == 1 && e->is_kbd) usbhid_kbd_tick(&e->kbd, now, hid_push_key);
    }
    in_poll = 0;
}

void xhci_enumerate(void) {
    // give devices a moment to show up after the reset: up to 500 ms for the first one, then 100 ms for the rest
    int any = 0;
    u32 t0 = hw_now_ms();
    while ((u32)(hw_now_ms() - t0) < 500 && !any) {
        for (int i = 0; i < hc_count; i++)
            for (u8 p = 0; p < hcs[i].max_ports; p++) if (hcs[i].present && (rd(PORTSC(&hcs[i], p)) & PORTSC_CCS)) any = 1;
        if (!any) hw_spin();
    }
    if (any) delay_ms(100);

    for (int i = 0; i < hc_count; i++) {
        xhci_hc_t *h = &hcs[i];
        if (!h->present) continue;
        for (u8 p = 0; p < h->max_ports; p++) {                                   // forget the connect events from the reset
            u32 sc = rd(PORTSC(h, p));
            if (sc & PORTSC_CHANGES) wr(PORTSC(h, p), (sc & PORTSC_KEEP) | (sc & PORTSC_CHANGES));
        }
        pump(h);
        h->port_dirty = 0;
        for (u8 p = 0; p < h->max_ports; p++) {
            if (!(rd(PORTSC(h, p)) & PORTSC_CCS) || h->port_slot[p]) continue;
            if (!enumerate_port(h, p)) h->port_failed |= 1u << p;
        }
    }
}

int xhci_present(void) {
    for (int i = 0; i < hc_count; i++) if (hcs[i].present) return 1;
    return 0;
}

int xhci_hid_count(void) {
    int n = 0;
    for (int i = 0; i < MAX_EPS; i++) if (hid_devs[i].in_use == 1) n++;
    return n;
}

// ---- controller start / stop

// firmware (bios or uefi) may still own the controller, ask for it and switch its smi sources off
static void take_ownership(xhci_hc_t *h, u32 hccparams1) {
    u32 xecp = (hccparams1 >> 16) & 0xFFFFu;
    uptr p = h->cap + (uptr)xecp * 4;
    for (int i = 0; i < 64 && xecp; i++) {
        u32 v = rd(p);
        if ((v & 0xFFu) == 1) {                                                   // usb legacy support capability
            h->handoff = 1;
            if (v & (1u << 16)) {                                                 // bios owned semaphore
                wr(p, v | (1u << 24));                                            // os owned semaphore
                if (!HW_WAIT(!(rd(p) & (1u << 16)), 1000)) {
                    wr(p, (rd(p) & ~(1u << 16)) | (1u << 24));                    // firmware never let go, take it anyway
                    h->handoff = 2;
                }
            } else {
                wr(p, v | (1u << 24));
            }
            u32 ctl = rd(p + 4);
            wr(p + 4, (ctl & ((0x3u << 1) | (0xFFu << 5) | (0x7u << 17))) | (0x7u << 29));   // smi enables off, status bits cleared
            return;
        }
        u32 next = (v >> 8) & 0xFFu;
        if (!next) break;
        p += (uptr)next * 4;
    }
}

static int hc_start(xhci_hc_t *h, const pci_device_t *d) {
    h->bus = d->bus; h->slot = d->slot; h->func = d->func; h->pci_vid = d->vendor_id; h->pci_did = d->device_id;
    h->step = "-"; h->fail_step = "-";

    u32 bar0 = pci_config_read32(d->bus, d->slot, d->func, 0x10);
    u32 bar1 = pci_config_read32(d->bus, d->slot, d->func, 0x14);
    int wide;
    u64 base = mmio_bar_base(bar0, bar1, &wide);
    if (base == 0) { h->fail_step = "no memory BAR"; return 0; }
    u16 cmd = pci_config_read16(d->bus, d->slot, d->func, 0x04);
    pci_config_write16(d->bus, d->slot, d->func, 0x04, (u16)(cmd | 0x0002 | 0x0004));   // memory space + bus master

    // below 4 GiB: identity-mapped as before
    // above: needs mmio_map()
    volatile void *regs = mmio_map(base, 0x10000);
    if (!regs) { h->fail_step = "BAR not reachable (above 4 GiB on a 32-bit kernel)"; return 0; }
    h->cap = (uptr)regs;

    u32 caplen_ver = rd(h->cap);
    u32 hcs1 = rd(h->cap + 0x04), hcs2 = rd(h->cap + 0x08), hcc1 = rd(h->cap + 0x10);
    h->op = h->cap + (caplen_ver & 0xFFu);
    h->db = h->cap + (rd(h->cap + 0x14) & ~0x3u);
    h->rt = h->cap + (rd(h->cap + 0x18) & ~0x1Fu);
    h->hciver = (u16)(caplen_ver >> 16);
    u8 max_slots = (u8)(hcs1 & 0xFFu);
    h->max_ports = (u8)((hcs1 >> 24) & 0xFFu);
    h->ctx_sz = (hcc1 & (1u << 2)) ? 64 : 32;
    h->ppc = (hcc1 & (1u << 3)) != 0;
    if (max_slots == 0 || h->max_ports == 0) { h->fail_step = "controller reports no slots or ports"; return 0; }
    if (h->max_ports > 32) h->max_ports = 32;

    take_ownership(h, hcc1);

    wr(USBCMD(h), rd(USBCMD(h)) & ~USBCMD_RS);
    HW_WAIT(rd(USBSTS(h)) & USBSTS_HCH, 500);
    wr(USBCMD(h), rd(USBCMD(h)) | USBCMD_HCRST);
    HW_WAIT(!(rd(USBCMD(h)) & USBCMD_HCRST), 1000);
    if (!HW_WAIT(!(rd(USBSTS(h)) & USBSTS_CNR), 1000)) { h->fail_step = "controller never left reset"; return 0; }

    if (!(rd(PAGESIZE(h)) & 1u)) { h->fail_step = "controller needs bigger pages than 4 KiB"; return 0; }
    h->n_slots = max_slots < MAX_DEV_SLOTS ? max_slots : MAX_DEV_SLOTS;
    wr(CONFIG(h), h->n_slots);

    hc_dma_t *dm = h->dma;
    k_memset(dm->dcbaa, 0, sizeof dm->dcbaa);
    u32 nscratch = (((hcs2 >> 21) & 0x1Fu) << 5) | ((hcs2 >> 27) & 0x1Fu);      // hi = bits 25:21, lo = bits 31:27
    if (nscratch > SCRATCH_ARR_MAX || scratch_next + (int)nscratch > SCRATCH_POOL) { h->fail_step = "controller wants more scratchpad pages than we have"; return 0; }
    if (nscratch) {                                                               // asking for too few would let it scribble over memory
        for (u32 i = 0; i < nscratch; i++) {
            k_memset(scratchpad_bufs[scratch_next], 0, 4096);
            dm->scratch_arr[i] = dma_addr(scratchpad_bufs[scratch_next++]);
        }
        dm->dcbaa[0] = dma_addr(dm->scratch_arr);
    }
    h->scratch = (u8)nscratch;
    wr64(DCBAAP(h), dma_addr(dm->dcbaa));

    k_memset(dm->cmd_ring, 0, sizeof dm->cmd_ring);
    h->cmd_enq = 0; h->cmd_cyc = 1;
    wr64(CRCR(h), dma_addr(dm->cmd_ring) | 1u);

    k_memset(dm->evt_ring, 0, sizeof dm->evt_ring);
    h->evt_deq = 0; h->evt_cyc = 1;
    k_memset(dm->erst, 0, sizeof dm->erst);
    ((u64 *)dm->erst)[0] = dma_addr(dm->evt_ring);
    ((u32 *)dm->erst)[2] = EVT_RING_TRBS;
    wr(IR0_ERSTSZ(h), 1);
    erdp_update(h);
    wr64(IR0_ERSTBA(h), dma_addr(dm->erst));

    wr(USBCMD(h), rd(USBCMD(h)) | USBCMD_RS);
    if (!HW_WAIT(!(rd(USBSTS(h)) & USBSTS_HCH), 500)) { h->fail_step = "controller will not run"; return 0; }
    h->usbsts = rd(USBSTS(h));

    if (h->ppc) {                                                                 // ports without power never show a device
        for (u8 p = 0; p < h->max_ports; p++) {
            u32 sc = rd(PORTSC(h, p));
            if (!(sc & PORTSC_PP)) wr(PORTSC(h, p), (sc & PORTSC_KEEP) | PORTSC_PP);
        }
    }
    h->present = 1;
    return 1;
}

int xhci_module_init(void) {
    hc_count = 0; scratch_next = 0;
    k_memset(hid_devs, 0, sizeof hid_devs);
    k_memset(hcs, 0, sizeof hcs);
    for (int i = 0; i < pci_device_count() && hc_count < MAX_HC; i++) {
        const pci_device_t *d = pci_device_at(i);
        if (!d || d->class_code != 0x0C || d->subclass != 0x03 || d->prog_if != 0x30) continue;
        xhci_hc_t *h = &hcs[hc_count];
        h->idx = (u8)hc_count;
        h->dma = &xhci_dma[hc_count];
        hc_count++;
        hc_start(h, d);
    }
    return xhci_present();
}

void xhci_module_exit(void) {
    for (int i = 0; i < hc_count; i++) {
        if (hcs[i].present) wr(USBCMD(&hcs[i]), rd(USBCMD(&hcs[i])) & ~USBCMD_RS);
        hcs[i].present = 0;
    }
    for (int i = 0; i < MAX_EPS; i++) if (hid_devs[i].in_use) { hid_unregister(hid_devs[i].hid); hid_devs[i].in_use = 0; }
}

// ---- diagnostics and lsusb

static const char *speed_name(u8 s) {
    return s == 1 ? "full" : s == 2 ? "low" : s == 3 ? "high" : s == 4 ? "super" : s == 5 ? "super+" : "?";
}

static void hex4(char *o, u16 v) { hex2(o, (u8)(v >> 8)); hex2(o + 2, (u8)v); }

void xhci_diag_lines(void (*printer)(const char *line)) {
    char l[130];
    for (int i = 0; i < hc_count; i++) {
        xhci_hc_t *h = &hcs[i];
        if (!h->present) {
            k_snprintf(l, sizeof l, "xhci%d (pci %x:%x) not started: %s", i, (u32)h->pci_vid, (u32)h->pci_did, h->fail_step);
            printer(l);
            continue;
        }
        k_snprintf(l, sizeof l, "xhci%d v%x: %u ports, %u device(s) seen, ctx %u, scratch %u, firmware handoff %u, USBSTS %x",
                   i, (u32)h->hciver, (u32)h->max_ports, (u32)h->conn, (u32)h->ctx_sz, (u32)h->scratch, (u32)h->handoff, h->usbsts);
        printer(l);
        if (h->conn) {
            k_snprintf(l, sizeof l, "  last port: PORTSC %x -> %x, speed %u, stopped at: %s, completion code %u, timeouts cmd %u xfer %u",
                       h->sc_before, h->sc_after, (u32)h->speed, h->fail_step, h->ccode, h->cmd_to, h->xfer_to);
            printer(l);
        }
    }
}

static xslot_t *nth_dev(int idx, xhci_hc_t **hout) {
    int n = 0;
    for (int i = 0; i < hc_count; i++) {
        if (!hcs[i].present) continue;
        for (int sl = 1; sl <= MAX_DEV_SLOTS; sl++) {
            if (!hcs[i].slots[sl].used) continue;
            if (n++ == idx) { *hout = &hcs[i]; return &hcs[i].slots[sl]; }
        }
    }
    return NULL;
}

int xhci_dev_line(int idx, char *out, int max) {
    xhci_hc_t *h;
    xslot_t *s = nth_dev(idx, &h);
    if (!s) return 0;
    char id[10]; hex4(id, s->vid); id[4] = ':'; hex4(id + 5, s->pid); id[9] = 0;
    char what[48]; what[0] = 0;
    int w = 0;
    for (int i = 0; i < s->nifs && w < 36; i++) {
        if (!s->claimed[i]) continue;
        w += k_snprintf(what + w, sizeof what - (size_t)w, " %s if%u", s->claimed[i] == 1 ? "kbd" : "mouse", (u32)s->ifs[i].number);
    }
    k_snprintf(out, (size_t)max, "xhci%d port %u  %s  %s  %u if  %s", (int)h->idx, (u32)s->port + 1, speed_name(s->speed), id,
               (u32)s->nifs, what[0] ? what : "(no driver)");
    return 1;
}

static void dump_hex(const u8 *b, u16 n, const char *tag, void (*printer)(const char *)) {
    char l[100];
    for (u16 o = 0; o < n; o = (u16)(o + 16)) {
        int p = k_snprintf(l, sizeof l, "  %s %x:", tag, (u32)o);
        for (u16 i = o; i < n && i < o + 16 && p < (int)sizeof l - 4; i++) { l[p++] = ' '; hex2(l + p, b[i]); p += 2; }
        l[p] = 0;
        printer(l);
    }
}

int xhci_dev_dump(int idx, void (*printer)(const char *line)) {
    xhci_hc_t *h;
    xslot_t *s = nth_dev(idx, &h);
    if (!s) return 0;
    char l[110];
    k_snprintf(l, sizeof l, "device class %x, config %u, %u bytes of config descriptor", (u32)s->dclass, (u32)s->cfg_value, (u32)s->cfg_len);
    printer(l);
    for (int i = 0; i < s->nifs; i++) {
        const usbhid_iface_t *f = &s->ifs[i];
        k_snprintf(l, sizeof l, "  if%u class %x sub %x proto %x  ep %x mps %u interval %u  report desc %u bytes%s",
                   (u32)f->number, (u32)f->cls, (u32)f->subclass, (u32)f->protocol, (u32)f->ep_addr, (u32)f->ep_mps,
                   (u32)f->ep_interval, (u32)f->report_len, s->claimed[i] ? "  <- driven" : "");
        printer(l);
    }
    dump_hex(s->raw_cfg, s->cfg_len < CFG_KEEP ? s->cfg_len : CFG_KEEP, "cfg", printer);
    for (int i = 0; i < s->nifs; i++)
        if (s->rd_len[i]) { char t[12]; k_snprintf(t, sizeof t, "rd%u", (u32)s->ifs[i].number); dump_hex(s->rd_store + s->rd_off[i], s->rd_len[i], t, printer); }
    return 1;
}
