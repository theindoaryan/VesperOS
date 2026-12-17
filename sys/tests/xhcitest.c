// SPDX-License-Identifier: BSD-3-Clause
// Copyright (C) 2026 the VesperOS project authors
// host tests for drivers/xhci.c against a simulated xHCI controller
// the simulator is strict: it checks alignment, context fields, scratchpads, ring cycle bits and endpoint states
// the way real silicon does, and counts every rule the driver breaks as an error
// build and run: make test-xhci
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "../drivers/xhci.h"
#include "../drivers/pci.h"
#include "../drivers/hid.h"
#include "../drivers/usbhid.h"

static int n_pass = 0, n_fail = 0;
static void check(int ok, const char *what, int line) { if (ok) n_pass++; else { n_fail++; printf("  FAIL (line %d): %s\n", line, what); } }
#define CHECK(c) check((c), #c, __LINE__)

// ---------------------------------------------------------------- environment the driver expects

static u32 fake_ms = 1000;
u32 net_time_ms(void) { return ++fake_ms; }

static char keybuf[256]; static int nkeys;
void hid_push_key(char c) { if (nkeys < (int)sizeof keybuf - 1) { keybuf[nkeys++] = c; keybuf[nkeys] = 0; } }
static int mouse_packets;
void hid_push_mouse_packet(s8 dx, s8 dy, bool l, bool r, bool m) { (void)dx; (void)dy; (void)l; (void)r; (void)m; mouse_packets++; }
static hid_device_t hdevs[32]; static int nhdevs;
hid_device_t *hid_register(const char *name, hid_type_t type) {
    for (int i = 0; i < nhdevs; i++) if (!hdevs[i].active) { snprintf(hdevs[i].name, 32, "%s", name); hdevs[i].type = type; hdevs[i].active = 1; return &hdevs[i]; }
    hid_device_t *d = &hdevs[nhdevs++]; snprintf(d->name, 32, "%s", name); d->type = type; d->active = 1; return d;
}
void hid_unregister(hid_device_t *d) { if (d) d->active = 0; }
static int active_hid(hid_type_t t) { int n = 0; for (int i = 0; i < nhdevs; i++) if (hdevs[i].active && hdevs[i].type == t) n++; return n; }
static void keys_clear(void) { nkeys = 0; keybuf[0] = 0; }

// ---------------------------------------------------------------- simulated devices

#define EP_RUNNING 1
#define EP_HALTED  2
#define EP_STOPPED 3

typedef struct { u8 addr, attr, interval; u16 mps; int nq; u8 qlen[16]; u8 q[16][64]; int inject; } sim_ep_t;
typedef struct {
    u8 speed;
    u8 dd[18]; u8 cfg[512]; u16 cfg_len;
    struct { u8 iface; const u8 *d; u16 len; int stall; } rd[8]; int nrd;
    int stall_set_protocol;
    sim_ep_t ep[8]; int nep;
    int configured, errors; u8 boot_proto[8];
    int in_use_by_slot;
} sim_dev_t;

#define DERR(d, ...) do { (d)->errors++; printf("  DEV-ERR: "); printf(__VA_ARGS__); printf("\n"); } while (0)

static sim_dev_t *all_devs[1024]; static int n_all_devs;
static sim_dev_t *mk_dev(u8 speed, u16 vid, u16 pid, u8 dclass, const u8 *cfg, u16 cfg_len) {
    sim_dev_t *d = calloc(1, sizeof *d);
    all_devs[n_all_devs++] = d;
    d->speed = speed;
    u8 mps0 = speed >= 4 ? 9 : (speed == 2 ? 8 : 64);
    u8 dd[18] = { 18, 1, 0x00, 0x02, dclass, 0, 0, mps0, (u8)vid, (u8)(vid >> 8), (u8)pid, (u8)(pid >> 8), 0, 1, 0, 0, 0, 1 };
    memcpy(d->dd, dd, 18);
    memcpy(d->cfg, cfg, cfg_len); d->cfg_len = cfg_len;
    d->cfg[2] = (u8)cfg_len; d->cfg[3] = (u8)(cfg_len >> 8);
    for (u16 o = d->cfg[0]; o + 2 <= cfg_len && d->cfg[o] >= 2; o = (u16)(o + d->cfg[o])) {
        if (d->cfg[o + 1] == 5 && d->nep < 8) {
            sim_ep_t *e = &d->ep[d->nep++];
            e->addr = d->cfg[o + 2]; e->attr = d->cfg[o + 3]; e->mps = (u16)(d->cfg[o + 4] | (d->cfg[o + 5] << 8)); e->interval = d->cfg[o + 6];
        }
    }
    return d;
}
static void dev_rd(sim_dev_t *d, u8 iface, const u8 *rd, u16 len, int stall) { d->rd[d->nrd].iface = iface; d->rd[d->nrd].d = rd; d->rd[d->nrd].len = len; d->rd[d->nrd].stall = stall; d->nrd++; }
static sim_ep_t *dev_ep(sim_dev_t *d, u8 addr) { for (int i = 0; i < d->nep; i++) if (d->ep[i].addr == addr) return &d->ep[i]; return NULL; }
static void dev_send(sim_dev_t *d, u8 addr, const u8 *rep, int n) {
    sim_ep_t *e = dev_ep(d, addr);
    if (!e || e->nq >= 16) return;
    memcpy(e->q[e->nq], rep, (size_t)n); e->qlen[e->nq++] = (u8)n;
}

// hid report descriptors (see usbhidtest.c for what they describe)
static const u8 boot_desc[] = {
    0x05,0x01,0x09,0x06,0xA1,0x01,0x05,0x07,0x19,0xE0,0x29,0xE7,0x15,0x00,0x25,0x01,0x75,0x01,0x95,0x08,0x81,0x02,
    0x95,0x01,0x75,0x08,0x81,0x01,0x95,0x05,0x75,0x01,0x05,0x08,0x19,0x01,0x29,0x05,0x91,0x02,0x95,0x01,0x75,0x03,
    0x91,0x01,0x95,0x06,0x75,0x08,0x15,0x00,0x25,0x65,0x05,0x07,0x19,0x00,0x29,0x65,0x81,0x00,0xC0 };
static const u8 nkro_desc[] = {
    0x05,0x01,0x09,0x06,0xA1,0x01,0x85,0x01,0x05,0x07,0x19,0xE0,0x29,0xE7,0x15,0x00,0x25,0x01,0x75,0x01,0x95,0x08,0x81,0x02,
    0x05,0x07,0x19,0x00,0x29,0xDF,0x15,0x00,0x25,0x01,0x75,0x01,0x95,0xE0,0x81,0x02,0xC0 };
static const u8 mouse_desc[] = {
    0x05,0x01,0x09,0x02,0xA1,0x01,0x09,0x01,0xA1,0x00,0x05,0x09,0x19,0x01,0x29,0x03,0x15,0x00,0x25,0x01,0x95,0x03,0x75,0x01,
    0x81,0x02,0x95,0x01,0x75,0x05,0x81,0x01,0x05,0x01,0x09,0x30,0x09,0x31,0x15,0x81,0x25,0x7F,0x75,0x08,0x95,0x02,0x81,0x06,0xC0,0xC0 };
static const u8 vendor_desc[] = { 0x06,0x00,0xFF,0x09,0x01,0xA1,0x01,0x09,0x02,0x15,0x00,0x26,0xFF,0x00,0x75,0x08,0x95,0x20,0x81,0x02,0xC0 };

#define CFG_HDR       9,2, 0,0, 0,1,0,0xA0,50
#define IFACE(n,cls,sub,pro,neps) 9,4, n,0,neps, cls,sub,pro, 0
#define HIDD(rdlen)   9,0x21, 0x11,0x01, 0,1, 0x22, (u8)((rdlen) & 255), (u8)((rdlen) >> 8)
#define EPIN(a,mps,iv) 7,5, a, 3, (u8)((mps) & 255), (u8)((mps) >> 8), iv

static const u8 cfg_boot_kbd[] = { CFG_HDR, IFACE(0,3,1,1,1), HIDD(sizeof boot_desc), EPIN(0x81, 8, 10) };
static const u8 cfg_dongle[] = { CFG_HDR,
    IFACE(0,3,1,1,1), HIDD(sizeof boot_desc), EPIN(0x81, 8, 1),
    IFACE(1,3,0,0,1), HIDD(sizeof nkro_desc), EPIN(0x82, 64, 1),
    IFACE(2,3,0,0,1), HIDD(sizeof vendor_desc), EPIN(0x83, 64, 4) };
static const u8 cfg_nkro_only[] = { CFG_HDR, IFACE(0,3,0,0,1), HIDD(sizeof nkro_desc), EPIN(0x81, 64, 1) };
static const u8 cfg_kbd_mouse[] = { CFG_HDR, IFACE(0,3,1,1,1), HIDD(sizeof boot_desc), EPIN(0x81, 8, 8),
                                    IFACE(1,3,1,2,1), HIDD(sizeof mouse_desc), EPIN(0x82, 4, 10) };
static const u8 cfg_msc[] = { CFG_HDR, 9,4, 0,0,2, 8,6,0x50, 0, 7,5, 0x81, 2, 0,2, 0, 7,5, 0x02, 2, 0,2, 0 };

static sim_dev_t *new_kbd(u8 speed)  { sim_dev_t *d = mk_dev(speed, 0x258a, 0x0010, 0, cfg_boot_kbd, sizeof cfg_boot_kbd); dev_rd(d, 0, boot_desc, sizeof boot_desc, 0); return d; }
static sim_dev_t *new_dongle(u8 speed) {
    sim_dev_t *d = mk_dev(speed, 0x258a, 0x00e0, 0, cfg_dongle, sizeof cfg_dongle);
    dev_rd(d, 0, boot_desc, sizeof boot_desc, 0); dev_rd(d, 1, nkro_desc, sizeof nkro_desc, 0); dev_rd(d, 2, vendor_desc, sizeof vendor_desc, 1);
    return d;
}
static sim_dev_t *new_nkro(u8 speed) { sim_dev_t *d = mk_dev(speed, 0x1234, 0x5678, 0, cfg_nkro_only, sizeof cfg_nkro_only); dev_rd(d, 0, nkro_desc, sizeof nkro_desc, 0); return d; }
static sim_dev_t *new_kbd_mouse(u8 speed) { sim_dev_t *d = mk_dev(speed, 0x046d, 0xc52b, 0, cfg_kbd_mouse, sizeof cfg_kbd_mouse); dev_rd(d, 0, boot_desc, sizeof boot_desc, 0); dev_rd(d, 1, mouse_desc, sizeof mouse_desc, 0); return d; }
static sim_dev_t *new_msc(void) { return mk_dev(3, 0x0781, 0x5581, 0, cfg_msc, sizeof cfg_msc); }

// returns 1 = stall
static int dev_control(sim_dev_t *d, const u8 *st, u8 *out, int *nout) {
    u8 bm = st[0], req = st[1]; u16 val = (u16)(st[2] | (st[3] << 8)), idx = (u16)(st[4] | (st[5] << 8)), len = (u16)(st[6] | (st[7] << 8));
    *nout = 0;
    if (bm == 0x80 && req == 6) {
        if ((val >> 8) == 1) { *nout = len < 18 ? len : 18; memcpy(out, d->dd, (size_t)*nout); return 0; }
        if ((val >> 8) == 2) { *nout = len < d->cfg_len ? len : d->cfg_len; memcpy(out, d->cfg, (size_t)*nout); return 0; }
        return 1;
    }
    if (bm == 0x00 && req == 9) { d->configured = 1; return 0; }
    if (bm == 0x81 && req == 6 && (val >> 8) == 0x22) {
        for (int i = 0; i < d->nrd; i++) if (d->rd[i].iface == idx) {
            if (d->rd[i].stall) return 1;
            *nout = len < d->rd[i].len ? len : d->rd[i].len; memcpy(out, d->rd[i].d, (size_t)*nout); return 0;
        }
        return 1;
    }
    if (bm == 0x21 && req == 0x0B) {
        if (!d->configured) DERR(d, "SET_PROTOCOL before SET_CONFIGURATION");
        if (d->stall_set_protocol) return 1;
        d->boot_proto[idx & 7] = (val == 0) ? 1 : 2; return 0;
    }
    return 1;
}

// ---------------------------------------------------------------- simulated controller

typedef struct { sim_dev_t *dev; int pp; u32 sc; } sim_port_t;
typedef struct {
    u8 used, port, has_setup; sim_dev_t *dev;
    u8 epstate[32]; u64 deq[32]; u8 dcs[32]; u8 cfged[32]; u16 mps0;
    u8 setup[8]; u64 dbuf; u32 dlen; int ddir;
} sim_slot_t;

typedef struct sim_hc {
    u8 *regs; int idx;
    int ctx64, nports, nscratch, ppc, legacy, bios_sticky, pagesize_bad, maxslots;
    int running; u64 dcbaap, crcr, erstba, erdp; u8 crcr_ccs; u32 erstsz, config;
    u64 ev_base; u32 ev_n, ev_enq; u8 ev_cyc; u32 ev_prod, ev_cons;
    sim_slot_t slots[17]; sim_port_t ports[8];
    int errors, resets, handoff_ok, bus_master, owned_before_reset;
    int n_reset_ep, n_set_deq, n_stalls, n_halted_db, n_cmds, n_cfg_ep[32], n_disable;
} sim_hc_t;

#define SERR(hc, ...) do { (hc)->errors++; if ((hc)->errors <= 6) { printf("  SIM-ERR hc%d: ", (hc)->idx); printf(__VA_ARGS__); printf("\n"); } } while (0)

#define OP   0x20
#define RT   0x1000
#define DBO  0x2000
#define LEG  0x80
#define PORTOFF(p) (OP + 0x400 + (p) * 0x10)

static sim_hc_t *g_hc[4]; static int g_nhc;
typedef struct { u32 w0, w1, w2, w3; } rawtrb_t;
static u32 *R(sim_hc_t *hc, u32 off) { return (u32 *)(hc->regs + off); }
static u64 g64(u32 lo, u32 hi) { return ((u64)hi << 32) | lo; }

static void ev_post(sim_hc_t *hc, u32 w0, u32 w1, u32 w2, u32 w3) {
    if (!hc->running || !hc->ev_base) return;
    if (hc->ev_prod - hc->ev_cons >= hc->ev_n - 1) { SERR(hc, "event ring overflow, driver is not consuming events"); return; }
    rawtrb_t *t = (rawtrb_t *)(uintptr_t)(hc->ev_base + (u64)hc->ev_enq * 16);
    t->w0 = w0; t->w1 = w1; t->w2 = w2; t->w3 = (w3 & ~1u) | hc->ev_cyc;
    hc->ev_prod++;
    if (++hc->ev_enq >= hc->ev_n) { hc->ev_enq = 0; hc->ev_cyc ^= 1; }
}
static void ev_port(sim_hc_t *hc, int p) { ev_post(hc, (u32)(p + 1) << 24, 0, 1u << 24, 34u << 10); }
static void ev_xfer(sim_hc_t *hc, int slot, int dci, u64 trb, u32 cc, u32 resid) {
    ev_post(hc, (u32)trb, (u32)(trb >> 32), (cc << 24) | resid, (32u << 10) | ((u32)dci << 16) | ((u32)slot << 24));
}

static void port_publish(sim_hc_t *hc, int p) { *R(hc, PORTOFF(p)) = hc->ports[p].sc; }
static void port_connect_state(sim_hc_t *hc, int p) {              // what the port shows when a device is attached
    sim_port_t *pt = &hc->ports[p];
    if (pt->dev && pt->pp) pt->sc |= 1u | (1u << 17) | ((u32)pt->dev->speed << 10);
    port_publish(hc, p);
}

static void hc_regs_init(sim_hc_t *hc) {
    memset(hc->regs, 0, 0x10000);
    u32 hs1 = (u32)hc->maxslots | (1u << 8) | ((u32)hc->nports << 24);
    u32 lo = (u32)hc->nscratch & 0x1F, hi = ((u32)hc->nscratch >> 5) & 0x1F;                 // spec: hi = bits 25:21, lo = bits 31:27
    u32 hs2 = (hi << 21) | (lo << 27) | 0xF0u;
    u32 cc1 = (hc->ctx64 ? 4u : 0u) | (hc->ppc ? 8u : 0u) | (hc->legacy ? ((u32)(LEG / 4) << 16) : 0u);
    *R(hc, 0x00) = (0x0110u << 16) | OP; *R(hc, 0x04) = hs1; *R(hc, 0x08) = hs2; *R(hc, 0x10) = cc1;
    *R(hc, 0x14) = DBO; *R(hc, 0x18) = RT;
    *R(hc, OP + 4) = 1;                                                    // halted
    *R(hc, OP + 8) = hc->pagesize_bad ? 2u : 1u;
    if (hc->legacy) { *R(hc, LEG) = 1u | (1u << 16); *R(hc, LEG + 4) = 0x1u | (1u << 4) | (1u << 13) | (1u << 14) | (1u << 15) | (0x7u << 29); }
    for (int p = 0; p < hc->nports; p++) {
        hc->ports[p].sc = hc->ppc ? 0 : (1u << 9);
        hc->ports[p].pp = !hc->ppc;
        port_connect_state(hc, p);
    }
}

static void hc_do_reset(sim_hc_t *hc) {
    hc->resets++;
    if (hc->legacy) { u32 v = *R(hc, LEG); hc->owned_before_reset = (v & (1u << 24)) && !(v & (1u << 16)); if (!hc->bios_sticky && !hc->owned_before_reset) SERR(hc, "reset before the firmware let go of the controller"); }
    hc->running = 0; hc->dcbaap = hc->crcr = hc->erstba = hc->erdp = 0; hc->ev_base = 0;
    memset(hc->slots, 0, sizeof hc->slots);
    *R(hc, OP + 4) = 1;
    for (int p = 0; p < hc->nports; p++) { hc->ports[p].sc = hc->ppc ? 0 : (1u << 9); hc->ports[p].pp = !hc->ppc; port_connect_state(hc, p); }
}

static int cross_page(u64 a, u32 len) { return (a / 4096) != ((a + len - 1) / 4096); }
static int cross_64k(u64 a, u32 len) { return (a / 65536) != ((a + len - 1) / 65536); }

static void hc_start_check(sim_hc_t *hc) {
    if (!hc->bus_master) SERR(hc, "run with PCI bus master off");
    if (hc->dcbaap == 0 || (hc->dcbaap & 63)) SERR(hc, "DCBAAP %llx not 64-byte aligned", (unsigned long long)hc->dcbaap);
    if (hc->crcr == 0 || (hc->crcr & 0x3E)) SERR(hc, "CRCR %llx not 64-byte aligned", (unsigned long long)hc->crcr);
    if (hc->erstba == 0 || (hc->erstba & 63)) SERR(hc, "ERSTBA %llx not 64-byte aligned", (unsigned long long)hc->erstba);
    if (hc->config < 1 || hc->config > (u32)hc->maxslots) SERR(hc, "CONFIG max slots %u out of range", hc->config);
    if (hc->erstsz != 1) SERR(hc, "ERSTSZ %u", hc->erstsz);
    if (hc->dcbaap && !(hc->dcbaap & 63)) {
        u64 *dcbaa = (u64 *)(uintptr_t)hc->dcbaap;
        if (cross_page(hc->dcbaap, 8 * (hc->maxslots + 1) < 2048 ? 2048 : 8 * (hc->maxslots + 1))) SERR(hc, "DCBAA crosses a page");
        if (hc->nscratch) {
            u64 arr = dcbaa[0];
            if (!arr || (arr & 63)) SERR(hc, "scratchpad array missing or misaligned (%llx) while %d pages are required", (unsigned long long)arr, hc->nscratch);
            else for (int i = 0; i < hc->nscratch; i++) {
                u64 pg = ((u64 *)(uintptr_t)arr)[i];
                if (!pg || (pg & 4095)) { SERR(hc, "scratchpad %d of %d is %llx (controller would use address 0)", i, hc->nscratch, (unsigned long long)pg); break; }
            }
        }
    }
    if (hc->erstba && !(hc->erstba & 63)) {
        u32 *e = (u32 *)(uintptr_t)hc->erstba;
        hc->ev_base = g64(e[0], e[1]); hc->ev_n = e[2] & 0xFFFF;
        if (hc->ev_base & 63) SERR(hc, "event ring segment not 64-byte aligned");
        if (hc->ev_n < 16 || hc->ev_n > 4096) SERR(hc, "event ring size %u", hc->ev_n);
        if (cross_64k(hc->ev_base, hc->ev_n * 16)) SERR(hc, "event ring segment crosses 64 KiB");
    }
    hc->ev_enq = 0; hc->ev_cyc = 1; hc->ev_prod = hc->ev_cons = 0;
    hc->erdp = g64(*R(hc, RT + 0x38), *R(hc, RT + 0x3C)) & ~0xFull;
    hc->crcr_ccs = (u8)(hc->crcr & 1); hc->crcr &= ~0x3Full;
}

// ---- commands

static void cmd_done(sim_hc_t *hc, u64 trb, u32 cc, int slot) {
    ev_post(hc, (u32)trb, (u32)(trb >> 32), cc << 24, (33u << 10) | ((u32)slot << 24));
}

static int expect_interval(u8 speed, u8 b) {                           // independent of the driver
    if (speed >= 3) return b < 1 ? 0 : (b > 16 ? 15 : b - 1);
    int mf = (b < 1 ? 1 : b) * 8, e = 0; while ((1 << (e + 1)) <= mf) e++;
    return e < 3 ? 3 : (e > 10 ? 10 : e);
}

static void do_command(sim_hc_t *hc, u64 trbp, rawtrb_t *t) {
    u32 type = (t->w3 >> 10) & 0x3F; int slot = (int)(t->w3 >> 24);
    u32 csz = hc->ctx64 ? 64 : 32;
    hc->n_cmds++;
    if (type == 9) {                                                    // enable slot
        for (int s = 1; s <= (int)hc->config; s++) if (!hc->slots[s].used) { memset(&hc->slots[s], 0, sizeof hc->slots[s]); hc->slots[s].used = 1; cmd_done(hc, trbp, 1, s); return; }
        cmd_done(hc, trbp, 9, 0); return;
    }
    if (slot < 1 || slot > 16 || !hc->slots[slot].used) { SERR(hc, "command %u for slot %d that is not enabled", type, slot); cmd_done(hc, trbp, 11, slot); return; }
    sim_slot_t *sl = &hc->slots[slot];
    u64 inp = g64(t->w0, t->w1);
    u64 outp = ((u64 *)(uintptr_t)hc->dcbaap)[slot];

    if (type == 11 || type == 12 || type == 13) {                       // address / configure / evaluate
        if (inp & 63) SERR(hc, "input context %llx not 64-byte aligned", (unsigned long long)inp);
        if (cross_page(inp, 33 * csz)) SERR(hc, "input context crosses a page");
        if (!outp || (outp & 63)) SERR(hc, "device context for slot %d is %llx: must be set in DCBAA and 64-byte aligned", slot, (unsigned long long)outp);
        else if (cross_page(outp, 32 * csz)) SERR(hc, "device context for slot %d crosses a page", slot);
        if (!outp || (outp & 63)) { cmd_done(hc, trbp, 17, slot); return; }
    }
    u32 *ctl = (u32 *)(uintptr_t)inp;
    u8 *out = (u8 *)(uintptr_t)outp;
    if (type == 11) {
        u32 *sc = (u32 *)(uintptr_t)(inp + csz), *e0 = (u32 *)(uintptr_t)(inp + 2 * csz);
        int port = (int)((sc[1] >> 16) & 0xFF) - 1;
        if ((ctl[1] & 3) != 3) SERR(hc, "address device without A0|A1 (%x)", ctl[1]);
        if (port < 0 || port >= hc->nports || !hc->ports[port].dev || !(hc->ports[port].sc & 2)) { SERR(hc, "address device on a port that is not enabled"); cmd_done(hc, trbp, 11, slot); return; }
        if (((sc[0] >> 20) & 0xF) != hc->ports[port].dev->speed) SERR(hc, "slot speed %u != port speed %u", (sc[0] >> 20) & 0xF, hc->ports[port].dev->speed);
        if ((sc[0] >> 27) < 1) SERR(hc, "context entries 0");
        if (((e0[1] >> 3) & 7) != 4) SERR(hc, "ep0 type %u", (e0[1] >> 3) & 7);
        if (((e0[1] >> 1) & 3) != 3) SERR(hc, "ep0 CErr %u", (e0[1] >> 1) & 3);
        if (!(e0[1] >> 16)) SERR(hc, "ep0 max packet 0");
        if (!(e0[2] & 1)) SERR(hc, "ep0 DCS not set");
        if (g64(e0[2], e0[3]) & 0xE) SERR(hc, "ep0 TR dequeue not 16-byte aligned");
        sl->port = (u8)port; sl->dev = hc->ports[port].dev; sl->mps0 = (u16)(e0[1] >> 16);
        if (sl->dev->in_use_by_slot) SERR(hc, "device addressed twice");
        sl->dev->in_use_by_slot = slot;
        memcpy(out, sc, 32); ((u32 *)out)[3] = (2u << 27) | (u32)slot;                      // slot state addressed, usb address
        memcpy(out + csz, e0, 20); ((u32 *)(out + csz))[0] = (((u32 *)(out + csz))[0] & ~7u) | EP_RUNNING;
        sl->epstate[1] = EP_RUNNING; sl->deq[1] = g64(e0[2], e0[3]) & ~0xFull; sl->dcs[1] = 1;
        cmd_done(hc, trbp, 1, slot); return;
    }
    if (type == 13) {
        if (ctl[0] != 0) SERR(hc, "evaluate context with drop flags");
        if (ctl[1] & 2) { u32 *e0 = (u32 *)(uintptr_t)(inp + 2 * csz); if (!(e0[1] >> 16)) SERR(hc, "evaluate: max packet 0"); sl->mps0 = (u16)(e0[1] >> 16); ((u32 *)(out + csz))[1] = (((u32 *)(out + csz))[1] & 0xFFFFu) | (e0[1] & 0xFFFF0000u); }
        cmd_done(hc, trbp, 1, slot); return;
    }
    if (type == 12) {
        u32 add = ctl[1]; u32 *sc = (u32 *)(uintptr_t)(inp + csz);
        if (!(add & 1)) SERR(hc, "configure endpoint without A0");
        if (!sl->dev->configured) SERR(hc, "configure endpoint before SET_CONFIGURATION");
        u32 maxdci = 0;
        for (u32 dci = 2; dci < 32; dci++) if (add & (1u << dci)) maxdci = dci;
        if ((sc[0] >> 27) < maxdci) SERR(hc, "context entries %u < highest endpoint %u", sc[0] >> 27, maxdci);
        for (u32 dci = 2; dci < 32; dci++) {
            if (!(add & (1u << dci))) continue;
            u32 *e = (u32 *)(uintptr_t)(inp + csz * (1 + dci));
            u8 addr = (u8)((dci & 1) ? (0x80 | (dci / 2)) : (dci / 2));
            sim_ep_t *de = dev_ep(sl->dev, addr);
            hc->n_cfg_ep[dci]++;
            if (!de) { SERR(hc, "endpoint dci %u configured but the device has no endpoint %x", dci, addr); cmd_done(hc, trbp, 17, slot); return; }
            u32 mps = e[1] >> 16, burst = (e[1] >> 8) & 0xFF, esit = (e[4] >> 16) | ((e[0] >> 24) << 16), avg = e[4] & 0xFFFF;
            if (((e[1] >> 3) & 7) != 7) SERR(hc, "endpoint %x type %u, want 7 (interrupt IN)", addr, (e[1] >> 3) & 7);
            if (((e[1] >> 1) & 3) != 3) SERR(hc, "endpoint %x CErr %u, want 3", addr, (e[1] >> 1) & 3);
            if (mps != (u32)(de->mps & 0x7FF)) SERR(hc, "endpoint %x max packet %u, device says %u", addr, mps, de->mps & 0x7FF);
            if (((e[0] >> 16) & 0xFF) != (u32)expect_interval(sl->dev->speed, de->interval)) SERR(hc, "endpoint %x interval %u, want %d (speed %u bInterval %u)", addr, (e[0] >> 16) & 0xFF, expect_interval(sl->dev->speed, de->interval), sl->dev->speed, de->interval);
            if (esit == 0 || esit < mps) SERR(hc, "endpoint %x max ESIT payload %u (periodic endpoints need >= max packet %u)", addr, esit, mps);
            if (avg == 0) SERR(hc, "endpoint %x average TRB length 0", addr);
            if (!(e[2] & 1)) SERR(hc, "endpoint %x DCS not set", addr);
            if (g64(e[2], e[3]) & 0xE) SERR(hc, "endpoint %x TR dequeue not 16-byte aligned", addr);
            (void)burst;
            memcpy(out + csz * dci, e, 20); ((u32 *)(out + csz * dci))[0] = (((u32 *)(out + csz * dci))[0] & ~7u) | EP_RUNNING;
            sl->epstate[dci] = EP_RUNNING; sl->cfged[dci] = 1; sl->deq[dci] = g64(e[2], e[3]) & ~0xFull; sl->dcs[dci] = 1;
        }
        ((u32 *)out)[0] = (((u32 *)out)[0] & ~(0x1Fu << 27)) | (sc[0] & (0x1Fu << 27));
        ((u32 *)out)[3] = (3u << 27) | (((u32 *)out)[3] & 0xFF);
        cmd_done(hc, trbp, 1, slot); return;
    }
    if (type == 14) {                                                   // reset endpoint
        u32 dci = (t->w3 >> 16) & 0x1F;
        hc->n_reset_ep++;
        if (sl->epstate[dci] != EP_HALTED) { cmd_done(hc, trbp, 19, slot); return; }
        sl->epstate[dci] = EP_STOPPED; cmd_done(hc, trbp, 1, slot); return;
    }
    if (type == 16) {                                                   // set TR dequeue pointer
        u32 dci = (t->w3 >> 16) & 0x1F;
        hc->n_set_deq++;
        if (sl->epstate[dci] != EP_STOPPED) { cmd_done(hc, trbp, 19, slot); return; }
        if (g64(t->w0, t->w1) & 0xE) SERR(hc, "set TR dequeue not 16-byte aligned");
        sl->deq[dci] = g64(t->w0, t->w1) & ~0xFull; sl->dcs[dci] = (u8)(t->w0 & 1);
        cmd_done(hc, trbp, 1, slot); return;
    }
    if (type == 10) {                                                   // disable slot
        hc->n_disable++;
        if (sl->dev) sl->dev->in_use_by_slot = 0;
        memset(sl, 0, sizeof *sl);
        cmd_done(hc, trbp, 1, slot); return;
    }
    SERR(hc, "unknown command type %u", type);
    cmd_done(hc, trbp, 5, slot);
}

static void run_commands(sim_hc_t *hc) {
    for (int guard = 0; guard < 64; guard++) {
        rawtrb_t *t = (rawtrb_t *)(uintptr_t)hc->crcr;
        if ((t->w3 & 1) != hc->crcr_ccs) break;
        u32 type = (t->w3 >> 10) & 0x3F;
        if (type == 6) { hc->crcr = g64(t->w0, t->w1) & ~0xFull; if (t->w3 & 2) hc->crcr_ccs ^= 1; continue; }
        u64 here = hc->crcr;
        hc->crcr += 16;
        do_command(hc, here, t);
    }
}

// ---- transfers

static void ring_advance(u64 *deq, u8 *dcs) { *deq += 16; (void)dcs; }

static void ep0_run(sim_hc_t *hc, int slot) {
    sim_slot_t *sl = &hc->slots[slot];
    if (sl->epstate[1] == EP_HALTED) { hc->n_halted_db++; return; }
    if (sl->epstate[1] != EP_RUNNING) { sl->epstate[1] = EP_RUNNING; }
    for (int guard = 0; guard < 64; guard++) {
        rawtrb_t *t = (rawtrb_t *)(uintptr_t)sl->deq[1];
        if ((t->w3 & 1) != sl->dcs[1]) break;
        u32 type = (t->w3 >> 10) & 0x3F;
        u64 here = sl->deq[1];
        if (type == 6) { sl->deq[1] = g64(t->w0, t->w1) & ~0xFull; if (t->w3 & 2) sl->dcs[1] ^= 1; continue; }
        ring_advance(&sl->deq[1], &sl->dcs[1]);
        if (type == 2) {
            if (!(t->w3 & (1u << 6))) SERR(hc, "setup stage without IDT");
            if ((t->w2 & 0x1FFFF) != 8) SERR(hc, "setup stage length %u", t->w2 & 0x1FFFF);
            memcpy(sl->setup, &t->w0, 4); memcpy(sl->setup + 4, &t->w1, 4);
            u32 trt = (t->w3 >> 16) & 3; u16 wlen = (u16)(sl->setup[6] | (sl->setup[7] << 8));
            if (trt != (wlen == 0 ? 0u : ((sl->setup[0] & 0x80) ? 3u : 2u))) SERR(hc, "setup TRT %u does not match the request", trt);
            sl->has_setup = 1; sl->dlen = 0; sl->dbuf = 0;
        } else if (type == 3) {
            sl->dbuf = g64(t->w0, t->w1); sl->dlen = t->w2 & 0x1FFFF; sl->ddir = (t->w3 >> 16) & 1;
            if (!sl->dbuf) SERR(hc, "data stage without a buffer");
            if (sl->dbuf && cross_64k(sl->dbuf, sl->dlen)) SERR(hc, "data buffer crosses 64 KiB");
            if (sl->ddir != ((sl->setup[0] & 0x80) != 0)) SERR(hc, "data stage direction wrong");
        } else if (type == 4) {
            if (!sl->has_setup) { SERR(hc, "status stage without setup"); continue; }
            int in = (sl->setup[0] & 0x80) != 0, wlen = sl->setup[6] | (sl->setup[7] << 8);
            if (((t->w3 >> 16) & 1) != ((wlen == 0 || !in) ? 1u : 0u)) SERR(hc, "status stage direction wrong");
            u8 tmp[600]; int n = 0;
            int stall = dev_control(sl->dev, sl->setup, tmp, &n);
            sl->has_setup = 0;
            if (stall) {
                hc->n_stalls++;
                sl->epstate[1] = EP_HALTED; sl->deq[1] = here;
                ev_xfer(hc, slot, 1, here, 6, 0);
                return;
            }
            if (sl->dbuf && in) memcpy((void *)(uintptr_t)sl->dbuf, tmp, (size_t)(n < (int)sl->dlen ? n : (int)sl->dlen));
            if (t->w3 & (1u << 5)) ev_xfer(hc, slot, 1, here, 1, 0);
        } else {
            SERR(hc, "unexpected TRB type %u on ep0", type);
        }
    }
}

static void intr_run(sim_hc_t *hc, int slot, int dci) {
    sim_slot_t *sl = &hc->slots[slot];
    if (!sl->used || !sl->cfged[dci]) return;
    if (sl->epstate[dci] == EP_HALTED) return;
    if (sl->epstate[dci] != EP_RUNNING) return;
    u8 addr = (u8)((dci & 1) ? (0x80 | (dci / 2)) : (dci / 2));
    sim_ep_t *de = dev_ep(sl->dev, addr);
    if (!de) return;
    for (int guard = 0; guard < 32; guard++) {
        if (!de->nq && !de->inject) return;
        rawtrb_t *t = (rawtrb_t *)(uintptr_t)sl->deq[dci];
        if ((t->w3 & 1) != sl->dcs[dci]) return;
        u32 type = (t->w3 >> 10) & 0x3F;
        u64 here = sl->deq[dci];
        if (type == 6) { sl->deq[dci] = g64(t->w0, t->w1) & ~0xFull; if (t->w3 & 2) sl->dcs[dci] ^= 1; continue; }
        if (type != 1) { SERR(hc, "interrupt ring holds TRB type %u", type); return; }
        u32 tl = t->w2 & 0x1FFFF;
        if (tl < (u32)(de->mps & 0x7FF)) SERR(hc, "interrupt TRB length %u smaller than max packet %u (babble)", tl, de->mps & 0x7FF);
        if (!(t->w3 & (1u << 5))) SERR(hc, "interrupt TRB without IOC, the driver would never hear about reports");
        if (de->inject) {                                               // transfer error: endpoint halts, TRB stays
            u32 cc = (u32)de->inject; de->inject = 0;
            sl->epstate[dci] = EP_HALTED;
            ev_xfer(hc, slot, dci, here, cc, tl);
            return;
        }
        u8 *rep = de->q[0]; u8 n = de->qlen[0];
        u32 cp = n < tl ? n : tl;
        memcpy((void *)(uintptr_t)g64(t->w0, t->w1), rep, cp);
        memmove(de->q[0], de->q[1], sizeof de->q - sizeof de->q[0]); memmove(&de->qlen[0], &de->qlen[1], 15); de->nq--;
        sl->deq[dci] += 16;
        ev_xfer(hc, slot, dci, here, cp < tl ? 13 : 1, tl - cp);
    }
}

static void deliver_pending(sim_hc_t *hc) {
    if (!hc->running) return;
    for (int s = 1; s <= 16; s++) if (hc->slots[s].used && hc->slots[s].dev)
        for (int dci = 2; dci < 32; dci++) intr_run(hc, s, dci);
}

static void doorbell(sim_hc_t *hc, int n, u32 v) {
    if (!hc->running) { SERR(hc, "doorbell %d while the controller is stopped", n); return; }
    if (n == 0) { run_commands(hc); return; }
    sim_slot_t *sl = &hc->slots[n];
    int dci = (int)(v & 0xFF);
    if (!sl->used) { SERR(hc, "doorbell for slot %d that is not enabled", n); return; }
    if (dci == 1) { ep0_run(hc, n); return; }
    if (dci < 2 || dci > 31 || !sl->cfged[dci]) { SERR(hc, "doorbell for endpoint %d of slot %d that is not configured", dci, n); return; }
    if (sl->epstate[dci] == EP_HALTED) { hc->n_halted_db++; return; }
    if (sl->epstate[dci] == EP_STOPPED) sl->epstate[dci] = EP_RUNNING;
    intr_run(hc, n, dci);
}

// ---- register writes (the hook the driver goes through)

static sim_hc_t *find_hc(volatile void *a) {
    for (int i = 0; i < g_nhc; i++) if ((u8 *)a >= g_hc[i]->regs && (u8 *)a < g_hc[i]->regs + 0x10000) return g_hc[i];
    return NULL;
}

void hw_spin(void) { for (int i = 0; i < g_nhc; i++) deliver_pending(g_hc[i]); }

void hw_write32(volatile void *addr, u32 v) {
    sim_hc_t *hc = find_hc(addr);
    if (!hc) { *(volatile u32 *)addr = v; return; }
    u32 off = (u32)((u8 *)addr - hc->regs);
    if (off == OP) {
        u32 cur = *R(hc, OP);
        if (v & 2) { hc_do_reset(hc); *R(hc, OP) = v & ~2u; return; }
        if ((v & 1) && !hc->running) {
            if (*R(hc, OP + 4) & (1u << 11)) SERR(hc, "run while controller not ready");
            hc_start_check(hc); hc->running = 1; *R(hc, OP + 4) &= ~1u;
        } else if (!(v & 1) && hc->running) { hc->running = 0; *R(hc, OP + 4) |= 1u; }
        (void)cur; *R(hc, OP) = v; return;
    }
    if (off == OP + 0x18) { hc->crcr = g64(v, (u32)(hc->crcr >> 32)); *R(hc, off) = v; return; }
    if (off == OP + 0x1C) { hc->crcr = g64((u32)hc->crcr, v); *R(hc, off) = v; return; }
    if (off == OP + 0x30) { hc->dcbaap = g64(v, (u32)(hc->dcbaap >> 32)); *R(hc, off) = v; return; }
    if (off == OP + 0x34) { hc->dcbaap = g64((u32)hc->dcbaap, v); *R(hc, off) = v; return; }
    if (off == OP + 0x38) { hc->config = v; *R(hc, off) = v; return; }
    if (off == RT + 0x28) { hc->erstsz = v; *R(hc, off) = v; return; }
    if (off == RT + 0x30) { hc->erstba = g64(v, (u32)(hc->erstba >> 32)); *R(hc, off) = v; return; }
    if (off == RT + 0x34) { hc->erstba = g64((u32)hc->erstba, v); *R(hc, off) = v; return; }
    if (off == RT + 0x38 || off == RT + 0x3C) {
        *R(hc, off) = v;
        u64 np = g64(*R(hc, RT + 0x38), *R(hc, RT + 0x3C)) & ~0xFull;
        if (hc->running && hc->ev_base) {
            if (np < hc->ev_base || np >= hc->ev_base + (u64)hc->ev_n * 16) SERR(hc, "ERDP outside the event ring");
            else {
                u32 oi = (u32)((hc->erdp - hc->ev_base) / 16), ni = (u32)((np - hc->ev_base) / 16);
                hc->ev_cons += (ni + hc->ev_n - oi) % hc->ev_n;
            }
        }
        hc->erdp = np; return;
    }
    if (off >= DBO && off < DBO + 4 * 256) { doorbell(hc, (int)((off - DBO) / 4), v); return; }
    if (hc->legacy && off == LEG) {
        u32 cur = *R(hc, LEG);
        if ((v & (1u << 24)) && !hc->bios_sticky) cur &= ~(1u << 16);                // firmware lets go once the OS asks
        *R(hc, LEG) = (cur & ~(1u << 24)) | (v & (1u << 24)); return;
    }
    if (hc->legacy && off == LEG + 4) { u32 cur = *R(hc, LEG + 4); cur = (cur & ~(0x7u << 29)) | (cur & ~v & (0x7u << 29)); *R(hc, LEG + 4) = (v & (0x7Fu << 0)) | (cur & (0x7u << 29)); return; }
    if (off >= PORTOFF(0) && off < (u32)PORTOFF(hc->nports) && ((off - PORTOFF(0)) % 16) == 0) {
        int p = (int)((off - PORTOFF(0)) / 16);
        sim_port_t *pt = &hc->ports[p];
        if (v & 2) SERR(hc, "port %d: driver wrote 1 to PED, that disables the port", p);
        pt->sc &= ~(v & 0x00FE0000u);                                                // RW1C change bits
        if ((v & (1u << 9)) && !pt->pp) {                                            // power on
            pt->pp = 1; pt->sc |= 1u << 9;
            if (pt->dev) { port_connect_state(hc, p); ev_port(hc, p); }
        } else if (!(v & (1u << 9)) && pt->pp) {
            SERR(hc, "port %d: driver switched the port power off", p);
        }
        if ((v & (1u << 4)) && (pt->sc & 1) && pt->pp) {                              // reset
            pt->sc |= 2u | (1u << 21);
            pt->sc = (pt->sc & ~(0xFu << 10)) | ((u32)pt->dev->speed << 10);
            ev_port(hc, p);
        }
        port_publish(hc, p);
        return;
    }
    *R(hc, off) = v;
}

// ---------------------------------------------------------------- fake pci and mmio

static pci_device_t fpci[4];
int pci_device_count(void) { return g_nhc; }
const pci_device_t *pci_device_at(int i) { return (i >= 0 && i < g_nhc) ? &fpci[i] : NULL; }
u32 pci_config_read32(u8 b, u8 s, u8 f, u8 off) {
    (void)s; (void)f;
    sim_hc_t *hc = g_hc[b];
    u64 a = (u64)(uintptr_t)hc->regs;
    if (off == 0x10) return (u32)a | 4u;                                              // 64-bit memory BAR
    if (off == 0x14) return (u32)(a >> 32);
    return 0;
}
u16 pci_config_read16(u8 b, u8 s, u8 f, u8 off) { (void)b; (void)s; (void)f; (void)off; return 0; }
void pci_config_write16(u8 b, u8 s, u8 f, u8 off, u16 v) { (void)s; (void)f; if (off == 4 && (v & 4) && (v & 2)) g_hc[b]->bus_master = 1; }
volatile void *mmio_map(u64 phys, u64 len) { (void)len; return (volatile void *)(uintptr_t)phys; }

// ---------------------------------------------------------------- test harness

static sim_hc_t *add_hc(int nports, int ctx64) {
    sim_hc_t *hc = calloc(1, sizeof *hc);
    hc->regs = aligned_alloc(4096, 0x10000);
    hc->idx = g_nhc; hc->nports = nports; hc->ctx64 = ctx64; hc->nscratch = 12; hc->legacy = 1; hc->maxslots = 16;
    g_hc[g_nhc] = hc;
    pci_device_t *d = &fpci[g_nhc];
    memset(d, 0, sizeof *d); d->bus = (u8)g_nhc; d->vendor_id = 0x1022; d->device_id = 0x149c; d->class_code = 0x0C; d->subclass = 0x03; d->prog_if = 0x30;
    g_nhc++;
    hc_regs_init(hc);
    return hc;
}

static void plug(sim_hc_t *hc, int p, sim_dev_t *d) {
    hc->ports[p].dev = d;
    if (hc->ports[p].pp) { hc->ports[p].sc |= 1u | (1u << 17) | ((u32)d->speed << 10); port_publish(hc, p); ev_port(hc, p); }
}
static void unplug(sim_hc_t *hc, int p) {
    hc->ports[p].dev = NULL;
    hc->ports[p].sc &= ~(1u | 2u | (0xFu << 10)); hc->ports[p].sc |= 1u << 17;
    port_publish(hc, p);
    ev_port(hc, p);
}

static void world_reset(void) {
    xhci_module_exit();
    for (int i = 0; i < g_nhc; i++) { free(g_hc[i]->regs); free(g_hc[i]); }
    for (int i = 0; i < n_all_devs; i++) free(all_devs[i]);
    n_all_devs = 0;
    g_nhc = 0; nhdevs = 0; memset(hdevs, 0, sizeof hdevs); keys_clear(); mouse_packets = 0;
}

static void settle(int rounds) { for (int i = 0; i < rounds; i++) { hw_spin(); xhci_poll(); } }
static int sim_errors(void) { int e = 0; for (int i = 0; i < g_nhc; i++) e += g_hc[i]->errors; return e; }
static int start(void) { int r = xhci_module_init(); xhci_enumerate(); settle(2); return r; }

static void press(sim_dev_t *d, u8 ep, u8 mods, u8 key) {
    u8 r[8] = { mods, 0, key, 0, 0, 0, 0, 0 }; dev_send(d, ep, r, 8);
    u8 z[8] = { 0 }; dev_send(d, ep, z, 8);
    settle(4);
}

typedef struct { char line[200]; int n; } linebuf_t;
static linebuf_t lb;
static void collect(const char *l) { if (lb.n < 40) lb.n++; snprintf(lb.line + strlen(lb.line), sizeof lb.line - strlen(lb.line), "%s|", l); }
static int diag_has(const char *needle) { lb.line[0] = 0; lb.n = 0; xhci_diag_lines(collect); return strstr(lb.line, needle) != NULL; }

static int claimed_dcis(sim_hc_t *hc) { int n = 0; for (int i = 2; i < 32; i++) n += hc->n_cfg_ep[i] ? 1 : 0; return n; }

// ---- scenarios

static int lines;
static void cnt(const char *s) { (void)s; lines++; }

static void test_boot_keyboard(int ctx64) {
    printf("boot keyboard, %d-byte contexts\n", ctx64 ? 64 : 32);
    world_reset();
    sim_hc_t *hc = add_hc(6, ctx64);
    sim_dev_t *k = new_kbd(1);
    plug(hc, 1, k);
    CHECK(start() == 1);
    CHECK(sim_errors() == 0 && k->errors == 0);
    CHECK(hc->resets == 1 && hc->owned_before_reset);                       // firmware handoff came first
    CHECK(xhci_hid_count() == 1 && active_hid(HID_KEYBOARD) == 1);
    CHECK(k->boot_proto[0] == 1);                                           // boot protocol selected
    CHECK(hc->n_cfg_ep[3] == 1 && claimed_dcis(hc) == 1);                   // ep 0x81 is dci 3, nothing else
    press(k, 0x81, 0, 11); press(k, 0x81, 0, 12); press(k, 0x81, 2, 30);
    CHECK(!strcmp(keybuf, "hi!"));
    char l[130]; CHECK(xhci_dev_line(0, l, sizeof l) && strstr(l, "258a:0010") && strstr(l, "kbd if0") && !xhci_dev_line(1, l, sizeof l));
    lines = 0;
    CHECK(xhci_dev_dump(0, cnt) && lines > 5);
}

static void test_dongle(void) {
    printf("composite 2.4 GHz dongle (boot keyboard + nkro + vendor channel that stalls)\n");
    world_reset();
    sim_hc_t *hc = add_hc(4, 0);
    sim_dev_t *d = new_dongle(1);
    plug(hc, 0, d);
    CHECK(start() == 1);
    CHECK(sim_errors() == 0 && d->errors == 0);
    CHECK(hc->n_stalls >= 1 && hc->n_reset_ep >= 1);                        // the vendor report descriptor stalled, ep0 recovered
    CHECK(d->boot_proto[0] == 1);                                           // later requests still worked
    CHECK(claimed_dcis(hc) == 1 && hc->n_cfg_ep[3] == 1);                   // only the typing interface
    CHECK(active_hid(HID_KEYBOARD) == 1);
    press(d, 0x81, 0, 4); CHECK(!strcmp(keybuf, "a"));
    char l[130]; xhci_dev_line(0, l, sizeof l); CHECK(strstr(l, "258a:00e0") && strstr(l, "3 if"));
}

static void test_nkro_only(void) {
    printf("keyboard with only a non-boot nkro interface, report id 1\n");
    world_reset();
    sim_hc_t *hc = add_hc(4, 0);
    sim_dev_t *d = new_nkro(3);
    plug(hc, 2, d);
    CHECK(start() == 1);
    CHECK(sim_errors() == 0 && d->errors == 0);
    CHECK(active_hid(HID_KEYBOARD) == 1 && d->boot_proto[0] == 0);          // not a boot interface: no SET_PROTOCOL
    CHECK(hc->n_cfg_ep[3] == 1);
    u8 r[30] = { 1, 0 }; r[2 + 0] = 1 << 4;                                 // usage 4
    dev_send(d, 0x81, r, 30); settle(4);
    r[2] = 0; dev_send(d, 0x81, r, 30); settle(4);
    CHECK(!strcmp(keybuf, "a"));
}

static void test_multi(void) {
    printf("two controllers, three devices, composite with mouse\n");
    world_reset();
    sim_hc_t *a = add_hc(6, 0), *b = add_hc(4, 1);
    sim_dev_t *d1 = new_dongle(1), *d2 = new_kbd(2), *d3 = new_kbd_mouse(3);
    plug(a, 1, d1); plug(a, 3, d2); plug(b, 0, d3);
    CHECK(start() == 1);
    CHECK(sim_errors() == 0 && d1->errors == 0 && d2->errors == 0 && d3->errors == 0);
    CHECK(xhci_hid_count() == 4 && active_hid(HID_KEYBOARD) == 3 && active_hid(HID_MOUSE) == 1);
    press(d1, 0x81, 0, 4); press(d2, 0x81, 0, 5); press(d3, 0x81, 0, 6);
    CHECK(!strcmp(keybuf, "abc"));
    u8 m[4] = { 1, 5, 5, 0 }; dev_send(d3, 0x82, m, 3); settle(3);
    CHECK(mouse_packets == 1);
    char l[130]; int n = 0; while (xhci_dev_line(n, l, sizeof l)) n++;
    CHECK(n == 3);
}

static void test_hotplug(void) {
    printf("hot plug, unplug, replug, plug while typing\n");
    world_reset();
    sim_hc_t *hc = add_hc(6, 0);
    sim_dev_t *k1 = new_kbd(1);
    CHECK(start() == 1);
    CHECK(xhci_hid_count() == 0);
    plug(hc, 3, k1); settle(6);
    CHECK(sim_errors() == 0 && k1->errors == 0);
    CHECK(xhci_hid_count() == 1);
    press(k1, 0x81, 0, 4); CHECK(!strcmp(keybuf, "a"));
    unplug(hc, 3); settle(6);
    CHECK(xhci_hid_count() == 0 && active_hid(HID_KEYBOARD) == 0 && hc->n_disable == 1);
    sim_dev_t *k2 = new_dongle(1);
    plug(hc, 3, k2); settle(6);                                            // same port, different device
    CHECK(xhci_hid_count() == 1);
    keys_clear(); press(k2, 0x81, 0, 5); CHECK(!strcmp(keybuf, "b"));
    // a report is waiting while another device is plugged in: neither may be lost
    sim_dev_t *k3 = new_nkro(3);
    keys_clear();
    u8 r[8] = { 0, 0, 6, 0, 0, 0, 0, 0 }; dev_send(k2, 0x81, r, 8);
    plug(hc, 5, k3); settle(8);
    CHECK(strchr(keybuf, 'c') != NULL);
    CHECK(xhci_hid_count() == 2);
    keys_clear(); press(k2, 0x81, 0, 7); CHECK(!strcmp(keybuf, "d"));       // first keyboard still armed after the other enumerated
    CHECK(sim_errors() == 0 && k2->errors == 0 && k3->errors == 0);
}

static void test_errors(void) {
    printf("transfer errors and stuck endpoints\n");
    world_reset();
    sim_hc_t *hc = add_hc(4, 0);
    sim_dev_t *k = new_kbd(1);
    plug(hc, 0, k);
    CHECK(start() == 1);
    k->ep[0].inject = 4;                                                    // usb transaction error halts the endpoint
    u8 r[8] = { 0, 0, 4, 0, 0, 0, 0, 0 }; dev_send(k, 0x81, r, 8); settle(8);
    CHECK(hc->n_reset_ep >= 1 && hc->n_set_deq >= 1);
    CHECK(strchr(keybuf, 'a') != NULL);                                     // report arrives after recovery
    keys_clear(); u8 z[8] = { 0 }; dev_send(k, 0x81, z, 8); settle(3);
    press(k, 0x81, 0, 5); CHECK(strchr(keybuf, 'b') != NULL);
    // an endpoint that fails forever must not hang the poll loop, the driver gives up
    for (int i = 0; i < 30; i++) { k->ep[0].inject = 3; settle(4); }
    CHECK(xhci_hid_count() == 0 && active_hid(HID_KEYBOARD) == 0);
    CHECK(sim_errors() == 0);
}

static void test_repeat(void) {
    printf("key repeat\n");
    world_reset();
    sim_hc_t *hc = add_hc(4, 0);
    sim_dev_t *k = new_kbd(1);
    plug(hc, 0, k);
    start();
    u8 r[8] = { 0, 0, 4, 0, 0, 0, 0, 0 }; dev_send(k, 0x81, r, 8); settle(4);
    CHECK(!strcmp(keybuf, "a"));
    fake_ms += 700; settle(2);
    CHECK(nkeys >= 2);
    int n = nkeys; fake_ms += 200; settle(2); CHECK(nkeys > n);
    u8 z[8] = { 0 }; dev_send(k, 0x81, z, 8); settle(3);
    n = nkeys; fake_ms += 1000; settle(2); CHECK(nkeys == n);
}

static void test_no_driver(void) {
    printf("device we cannot drive stays listed\n");
    world_reset();
    sim_hc_t *hc = add_hc(4, 0);
    sim_dev_t *m = new_msc();
    plug(hc, 1, m);
    start();
    CHECK(sim_errors() == 0 && xhci_hid_count() == 0);
    char l[130]; CHECK(xhci_dev_line(0, l, sizeof l) && strstr(l, "0781:5581") && strstr(l, "(no driver)"));
    unplug(hc, 1); settle(4);
    CHECK(!xhci_dev_line(0, l, sizeof l));
}

static void test_power_and_firmware(void) {
    printf("ports that need power, firmware that will not let go\n");
    world_reset();
    sim_hc_t *hc = add_hc(4, 0);
    hc->ppc = 1; hc->bios_sticky = 1; hc_regs_init(hc);
    sim_dev_t *k = new_kbd(1);
    plug(hc, 2, k);
    start();
    CHECK(sim_errors() == 0 && xhci_hid_count() == 1);                      // port power was switched on by the driver
    CHECK(diag_has("firmware handoff 2"));
    press(k, 0x81, 0, 4); CHECK(!strcmp(keybuf, "a"));
}

static void test_refusals(void) {
    printf("controllers that must be refused cleanly\n");
    world_reset();
    sim_hc_t *hc = add_hc(4, 0);
    hc->nscratch = 200; hc_regs_init(hc);
    sim_dev_t *k = new_kbd(1); plug(hc, 0, k);
    CHECK(start() == 0);
    CHECK(diag_has("scratchpad") && !xhci_present() && xhci_hid_count() == 0 && sim_errors() == 0);
    world_reset();
    hc = add_hc(4, 0); hc->pagesize_bad = 1; hc_regs_init(hc);
    CHECK(start() == 0 && diag_has("bigger pages"));
    world_reset();
    hc = add_hc(4, 0); hc->nscratch = 0; hc->legacy = 0; hc_regs_init(hc);        // no scratchpads, no firmware capability at all
    sim_dev_t *k2 = new_kbd(1); plug(hc, 0, k2);
    CHECK(start() == 1 && xhci_hid_count() == 1 && sim_errors() == 0);
    world_reset();
    hc = add_hc(4, 0); hc->nscratch = 33; hc_regs_init(hc);                       // needs the 'hi' field of HCSPARAMS2
    CHECK(start() == 1 && sim_errors() == 0);
}

static unsigned rng = 99;
static unsigned rnd(void) { rng = rng * 1103515245u + 12345u; return rng >> 8; }

static void test_fuzz(void) {
    printf("fuzz: random devices, errors, plugging\n");
    for (int round = 0; round < 60; round++) {
        world_reset();
        sim_hc_t *hc = add_hc(4, (int)(rnd() & 1));
        sim_dev_t *devs[4] = { 0 };
        int nd = 0;
        for (int i = 0; i < 4; i++) {
            u8 cfg[300]; int cl = 9;
            memset(cfg, 0, sizeof cfg);
            cfg[0] = 9; cfg[1] = 2; cfg[5] = 1; cfg[7] = 0xA0;
            int ni = (int)(rnd() % 5);
            for (int j = 0; j < ni && cl < 260; j++) {
                u8 sub = (u8)(rnd() & 1), pro = (u8)(rnd() % 3), cls = (u8)((rnd() % 4) ? 3 : 8);
                u8 ifc[9] = { 9, 4, (u8)j, 0, 1, cls, sub, pro, 0 }; memcpy(cfg + cl, ifc, 9); cl += 9;
                u16 rl = (u16)(rnd() % 200);
                u8 hd[9] = { 9, 0x21, 0x11, 1, 0, 1, 0x22, (u8)rl, (u8)(rl >> 8) }; memcpy(cfg + cl, hd, 9); cl += 9;
                u8 mps = (u8)(1 + rnd() % 64);
                u8 ep[7] = { 7, 5, (u8)(0x81 + j), 3, mps, 0, (u8)(1 + rnd() % 255) }; memcpy(cfg + cl, ep, 7); cl += 7;
            }
            sim_dev_t *d = mk_dev((u8)(1 + rnd() % 3), (u16)rnd(), (u16)rnd(), 0, cfg, (u16)cl);
            for (int j = 0; j < ni; j++) {
                static u8 junk[8][200]; for (int b = 0; b < 200; b++) junk[j][b] = (u8)rnd();
                if (rnd() & 1) memcpy(junk[j], boot_desc, sizeof boot_desc);
                dev_rd(d, (u8)j, junk[j], (u16)(rnd() % 200), (int)(rnd() % 4 == 0));
            }
            devs[nd++] = d;
            if (rnd() & 1) plug(hc, i, d);
        }
        xhci_module_init(); xhci_enumerate();
        for (int step = 0; step < 40; step++) {
            int p = (int)(rnd() % 4);
            if (rnd() % 5 == 0) { if (hc->ports[p].dev) unplug(hc, p); else if (devs[p]) plug(hc, p, devs[p]); }
            for (int i = 0; i < nd; i++) if (devs[i]) for (int e = 0; e < devs[i]->nep; e++) if (rnd() % 3 == 0) {
                u8 r[64]; for (int b = 0; b < 64; b++) r[b] = (u8)rnd();
                dev_send(devs[i], devs[i]->ep[e].addr, r, (int)(1 + rnd() % 64));
                if (rnd() % 8 == 0) devs[i]->ep[e].inject = (int)(3 + rnd() % 4);
            }
            fake_ms += rnd() % 300;
            settle(3);
        }
        CHECK(sim_errors() == 0);
        char l[130]; for (int i = 0; xhci_dev_line(i, l, sizeof l); i++) xhci_dev_dump(i, cnt);
    }
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    test_boot_keyboard(0); test_boot_keyboard(1); test_dongle(); test_nkro_only(); test_multi();
    test_hotplug(); test_errors(); test_repeat(); test_no_driver(); test_power_and_firmware(); test_refusals(); test_fuzz();
    world_reset();
    printf("xhci: %d passed, %d failed\n", n_pass, n_fail);
    return n_fail ? 1 : 0;
}
