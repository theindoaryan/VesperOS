// SPDX-License-Identifier: BSD-3-Clause
// Copyright (C) 2026 the VesperOS project authors
// host tests for drivers/usbhid.c: descriptor parsing, keyboard decoding, repeat, xhci interval
// build and run: make test-usbhid
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../drivers/usbhid.h"

static int n_pass = 0, n_fail = 0;
static void check(int ok, const char *what, int line) { if (ok) n_pass++; else { n_fail++; printf("  FAIL (line %d): %s\n", line, what); } }
#define CHECK(c) check((c), #c, __LINE__)

static char out[64]; static int nout;
static void emit(char c) { if (nout < (int)sizeof out - 1) { out[nout++] = c; out[nout] = 0; } }
static void clear(void) { nout = 0; out[0] = 0; }

// boot keyboard report descriptor from the hid spec (appendix b.1)
static const u8 boot_desc[] = {
    0x05,0x01,0x09,0x06,0xA1,0x01,0x05,0x07,0x19,0xE0,0x29,0xE7,0x15,0x00,0x25,0x01,0x75,0x01,0x95,0x08,0x81,0x02,
    0x95,0x01,0x75,0x08,0x81,0x01,0x95,0x05,0x75,0x01,0x05,0x08,0x19,0x01,0x29,0x05,0x91,0x02,0x95,0x01,0x75,0x03,
    0x91,0x01,0x95,0x06,0x75,0x08,0x15,0x00,0x25,0x65,0x05,0x07,0x19,0x00,0x29,0x65,0x81,0x00,0xC0 };

// nkro keyboard: report id 1, 8 modifier bits, 224-bit key bitmap
static const u8 nkro_desc[] = {
    0x05,0x01,0x09,0x06,0xA1,0x01,0x85,0x01,0x05,0x07,0x19,0xE0,0x29,0xE7,0x15,0x00,0x25,0x01,0x75,0x01,0x95,0x08,0x81,0x02,
    0x05,0x07,0x19,0x00,0x29,0xDF,0x15,0x00,0x25,0x01,0x75,0x01,0x95,0xE0,0x81,0x02,0xC0 };

// consumer control (volume knob) then a vendor page, no keys: must not be taken for a keyboard
static const u8 consumer_desc[] = {
    0x05,0x0C,0x09,0x01,0xA1,0x01,0x85,0x02,0x15,0x00,0x25,0x01,0x75,0x01,0x95,0x03,0x09,0xE9,0x09,0xEA,0x09,0xE2,0x81,0x02,
    0x95,0x01,0x75,0x05,0x81,0x01,0xC0 };

// boot mouse
static const u8 mouse_desc[] = {
    0x05,0x01,0x09,0x02,0xA1,0x01,0x09,0x01,0xA1,0x00,0x05,0x09,0x19,0x01,0x29,0x03,0x15,0x00,0x25,0x01,0x95,0x03,0x75,0x01,
    0x81,0x02,0x95,0x01,0x75,0x05,0x81,0x01,0x05,0x01,0x09,0x30,0x09,0x31,0x15,0x81,0x25,0x7F,0x75,0x08,0x95,0x02,0x81,0x06,0xC0,0xC0 };

// a composite 2.4ghz dongle: iface 0 boot keyboard, iface 1 nkro + media (non boot), iface 2 vendor with no endpoint
static const u8 dongle_cfg[] = {
    9,2, 0,0, 3,1,0,0xA0,50,
    9,4, 0,0,1, 3,1,1, 0,
    9,0x21, 0x11,0x01, 0,1, 0x22, sizeof boot_desc & 0xFF, 0,
    7,5, 0x81, 3, 8,0, 1,
    9,4, 1,0,1, 3,0,0, 0,
    9,0x21, 0x11,0x01, 0,1, 0x22, 0x7A,0x00,
    7,5, 0x82, 3, 64,0, 1,
    9,4, 2,0,0, 0xFF,0,0, 0,
    9,4, 0,1,1, 3,1,1, 0,                     // alternate setting 1 of iface 0, ignored
    7,5, 0x83, 3, 8,0, 4 };

static void test_config(void) {
    u8 cfg[sizeof dongle_cfg]; memcpy(cfg, dongle_cfg, sizeof cfg);
    cfg[2] = sizeof cfg;
    usbhid_iface_t f[USBHID_MAX_IFACES];
    int n = usbhid_parse_config(cfg, sizeof cfg, f, USBHID_MAX_IFACES);
    CHECK(n == 3);
    CHECK(f[0].number == 0 && f[0].cls == 3 && f[0].subclass == 1 && f[0].protocol == 1);
    CHECK(f[0].ep_addr == 0x81 && f[0].ep_mps == 8 && f[0].ep_interval == 1);
    CHECK(f[0].report_len == sizeof boot_desc);
    CHECK(f[1].number == 1 && f[1].subclass == 0 && f[1].ep_addr == 0x82 && f[1].ep_mps == 64 && f[1].report_len == 0x7A);
    CHECK(f[2].cls == 0xFF && f[2].ep_addr == 0);
    CHECK(usbhid_parse_config(cfg, sizeof cfg, f, 2) == 2);                       // honours max
    CHECK(usbhid_parse_config(cfg, 5, f, USBHID_MAX_IFACES) == 0);                // truncated
    CHECK(usbhid_parse_config(cfg, 40, f, USBHID_MAX_IFACES) >= 1);               // cut in the middle of a descriptor
    cfg[1] = 1; CHECK(usbhid_parse_config(cfg, sizeof cfg, f, 8) == 0);           // not a configuration descriptor
}

static void test_report_desc(void) {
    usbhid_kbd_layout_t l;
    CHECK(usbhid_parse_report_desc(boot_desc, sizeof boot_desc, &l) == 1);
    CHECK(l.report_id == 0 && l.mod_bit == 0 && l.arr_bit == 16 && l.arr_size == 8 && l.arr_count == 6 && l.map_count == 0);

    CHECK(usbhid_parse_report_desc(nkro_desc, sizeof nkro_desc, &l) == 1);
    CHECK(l.report_id == 1 && l.mod_bit == 8 && l.map_bit == 16 && l.map_first == 0 && l.map_count == 224 && l.arr_size == 0);

    CHECK(usbhid_parse_report_desc(consumer_desc, sizeof consumer_desc, &l) == 0);
    CHECK(usbhid_parse_report_desc(mouse_desc, sizeof mouse_desc, &l) == 0);
    CHECK(usbhid_parse_report_desc(boot_desc, 10, &l) == 0);                      // truncated
    CHECK(usbhid_parse_report_desc(boot_desc, 0, &l) == 0);

    // keyboard + consumer in one descriptor, the consumer report has its own id and must not move the key offsets
    u8 combo[sizeof nkro_desc + sizeof consumer_desc];
    memcpy(combo, nkro_desc, sizeof nkro_desc); memcpy(combo + sizeof nkro_desc, consumer_desc, sizeof consumer_desc);
    CHECK(usbhid_parse_report_desc(combo, sizeof combo, &l) == 1 && l.report_id == 1 && l.map_bit == 16);
}

static void test_decode_boot(void) {
    usbhid_kbd_layout_t l; usbhid_boot_layout(&l);
    usbhid_kbd_t k; usbhid_kbd_init(&k, &l);
    u8 r[8];

    memset(r, 0, 8); r[2] = 4; clear();                                           // 'a'
    usbhid_kbd_report(&k, r, 8, 0, emit); CHECK(!strcmp(out, "a"));
    clear(); usbhid_kbd_report(&k, r, 8, 10, emit); CHECK(out[0] == 0);          // still held: no second press
    memset(r, 0, 8); usbhid_kbd_report(&k, r, 8, 20, emit);                       // release
    r[2] = 4; r[0] = 0x02; clear(); usbhid_kbd_report(&k, r, 8, 30, emit); CHECK(!strcmp(out, "A"));   // left shift
    memset(r, 0, 8); usbhid_kbd_report(&k, r, 8, 40, emit);
    /* Alt+F1..F4 switch terminals (only when the tty layer installed its hook); cursor keys send ANSI sequences (only when asked for) */
    { static int vt = -1; void hook(int n) { vt = n; }
      memset(r, 0, 8); r[0] = 0x04; r[2] = 0x3B; clear(); usbhid_kbd_report(&k, r, 8, 50, emit); CHECK(vt == -1 && out[0] == 0);   /* no hook: nothing */
      memset(r, 0, 8); usbhid_kbd_report(&k, r, 8, 55, emit);
      usbhid_vt_hook = hook;
      memset(r, 0, 8); r[0] = 0x04; r[2] = 0x3B; clear(); usbhid_kbd_report(&k, r, 8, 60, emit); CHECK(vt == 1 && out[0] == 0);    /* left Alt+F2 -> terminal 1 */
      memset(r, 0, 8); usbhid_kbd_report(&k, r, 8, 65, emit);
      memset(r, 0, 8); r[0] = 0x40; r[2] = 0x3D; usbhid_kbd_report(&k, r, 8, 70, emit); CHECK(vt == 3);                              /* right Alt+F4 -> terminal 3 */
      memset(r, 0, 8); usbhid_kbd_report(&k, r, 8, 75, emit);
      vt = -1; memset(r, 0, 8); r[2] = 0x3B; clear(); usbhid_kbd_report(&k, r, 8, 80, emit); CHECK(vt == -1);                         /* F2 alone is not a switch */
      memset(r, 0, 8); usbhid_kbd_report(&k, r, 8, 85, emit);
      usbhid_vt_hook = NULL;
      memset(r, 0, 8); r[2] = 0x52; clear(); usbhid_kbd_report(&k, r, 8, 90, emit); CHECK(out[0] == 0);                              /* Up arrow: nothing by default */
      memset(r, 0, 8); usbhid_kbd_report(&k, r, 8, 95, emit);
      usbhid_cursor_keys = 1;
      memset(r, 0, 8); r[2] = 0x52; clear(); usbhid_kbd_report(&k, r, 8, 100, emit); CHECK(!strcmp(out, "\x1b[A"));
      memset(r, 0, 8); usbhid_kbd_report(&k, r, 8, 105, emit);
      memset(r, 0, 8); r[2] = 0x4E; clear(); usbhid_kbd_report(&k, r, 8, 110, emit); CHECK(!strcmp(out, "\x1b[6~"));                  /* Page Down */
      memset(r, 0, 8); usbhid_kbd_report(&k, r, 8, 115, emit);
      usbhid_cursor_keys = 0; }
    r[0] = 0x20; r[2] = 30; clear(); usbhid_kbd_report(&k, r, 8, 50, emit); CHECK(!strcmp(out, "!"));  // right shift + 1
    memset(r, 0, 8); usbhid_kbd_report(&k, r, 8, 60, emit);
    r[0] = 0x01; r[2] = 6; clear(); usbhid_kbd_report(&k, r, 8, 70, emit); CHECK(out[0] == 3);         // ctrl+c
    memset(r, 0, 8); usbhid_kbd_report(&k, r, 8, 80, emit);

    r[2] = 0x39; clear(); usbhid_kbd_report(&k, r, 8, 90, emit); CHECK(out[0] == 0);                   // caps lock press
    memset(r, 0, 8); usbhid_kbd_report(&k, r, 8, 100, emit);
    r[2] = 4; clear(); usbhid_kbd_report(&k, r, 8, 110, emit); CHECK(!strcmp(out, "A"));
    memset(r, 0, 8); usbhid_kbd_report(&k, r, 8, 120, emit);
    r[0] = 0x02; r[2] = 4; clear(); usbhid_kbd_report(&k, r, 8, 130, emit); CHECK(!strcmp(out, "a"));  // shift undoes caps
    memset(r, 0, 8); usbhid_kbd_report(&k, r, 8, 140, emit);
    r[2] = 0x39; usbhid_kbd_report(&k, r, 8, 150, emit);                                                // caps off again
    memset(r, 0, 8); usbhid_kbd_report(&k, r, 8, 160, emit);

    r[2] = 5; r[3] = 6; r[4] = 7; clear(); usbhid_kbd_report(&k, r, 8, 170, emit); CHECK(!strcmp(out, "bcd"));
    memset(r, 1, 8); r[0] = 0; r[1] = 0; clear(); usbhid_kbd_report(&k, r, 8, 180, emit); CHECK(out[0] == 0); // ErrorRollOver ignored
    memset(r, 0, 8); r[2] = 5; r[3] = 6; r[4] = 7; clear(); usbhid_kbd_report(&k, r, 8, 190, emit); CHECK(out[0] == 0); // rollover kept old state
    memset(r, 0, 8); usbhid_kbd_report(&k, r, 8, 200, emit);

    clear(); r[2] = 40; usbhid_kbd_report(&k, r, 8, 210, emit); CHECK(!strcmp(out, "\n"));
    memset(r, 0, 8); usbhid_kbd_report(&k, r, 8, 220, emit);
    clear(); r[2] = 42; usbhid_kbd_report(&k, r, 8, 230, emit); CHECK(!strcmp(out, "\b"));
    memset(r, 0, 8); usbhid_kbd_report(&k, r, 8, 240, emit);
    clear(); r[2] = 98; usbhid_kbd_report(&k, r, 8, 250, emit); CHECK(!strcmp(out, "0"));             // keypad 0, num lock on
    memset(r, 0, 8); usbhid_kbd_report(&k, r, 8, 260, emit);
    clear(); r[2] = 0x53; usbhid_kbd_report(&k, r, 8, 270, emit);                                      // num lock off
    memset(r, 0, 8); usbhid_kbd_report(&k, r, 8, 280, emit);
    clear(); r[2] = 98; usbhid_kbd_report(&k, r, 8, 290, emit); CHECK(out[0] == 0);
    clear(); r[2] = 0xFF; usbhid_kbd_report(&k, r, 8, 300, emit); CHECK(out[0] == 0);                  // unmapped usage
    clear(); usbhid_kbd_report(&k, r, 3, 310, emit);                                                    // short report must not read past the end
}

static void test_all_printable(void) {
    // every US key with and without shift, checked against an independent table
    usbhid_kbd_layout_t l; usbhid_boot_layout(&l);
    usbhid_kbd_t k; usbhid_kbd_init(&k, &l);
    const char *norm = "abcdefghijklmnopqrstuvwxyz1234567890";
    const char *shf  = "ABCDEFGHIJKLMNOPQRSTUVWXYZ!@#$%^&*()";
    for (int i = 0; i < 36; i++) {
        u8 r[8] = {0}; r[2] = (u8)(4 + i); clear();
        usbhid_kbd_report(&k, r, 8, 0, emit); CHECK(out[0] == norm[i]);
        r[2] = 0; usbhid_kbd_report(&k, r, 8, 0, emit);
        r[0] = 2; r[2] = (u8)(4 + i); clear(); usbhid_kbd_report(&k, r, 8, 0, emit); CHECK(out[0] == shf[i]);
        memset(r, 0, 8); usbhid_kbd_report(&k, r, 8, 0, emit);
    }
    const char *p1 = "-=[]\\#;'`,./", *p2 = "_+{}|~:\"~<>?";
    for (int i = 0; i < 12; i++) {
        u8 r[8] = {0}; r[2] = (u8)(45 + i); clear();
        usbhid_kbd_report(&k, r, 8, 0, emit); CHECK(out[0] == p1[i]);
        r[2] = 0; usbhid_kbd_report(&k, r, 8, 0, emit);
        r[0] = 2; r[2] = (u8)(45 + i); clear(); usbhid_kbd_report(&k, r, 8, 0, emit); CHECK(out[0] == p2[i]);
        memset(r, 0, 8); usbhid_kbd_report(&k, r, 8, 0, emit);
    }
}

static void test_decode_nkro(void) {
    usbhid_kbd_layout_t l; CHECK(usbhid_parse_report_desc(nkro_desc, sizeof nkro_desc, &l) == 1);
    usbhid_kbd_t k; usbhid_kbd_init(&k, &l);
    u8 r[1 + 1 + 28]; memset(r, 0, sizeof r); r[0] = 1;
    r[2 + 0] |= 1 << 4;                                                                // usage 4 = a
    clear(); usbhid_kbd_report(&k, r, sizeof r, 0, emit); CHECK(!strcmp(out, "a"));
    r[2 + 3] |= 1 << 1;                                                                // usage 25 = v, two keys now
    clear(); usbhid_kbd_report(&k, r, sizeof r, 5, emit); CHECK(!strcmp(out, "v"));
    r[0] = 2; r[2] = 0; clear(); usbhid_kbd_report(&k, r, sizeof r, 6, emit); CHECK(out[0] == 0);   // other report id ignored
    memset(r, 0, sizeof r); r[0] = 1; usbhid_kbd_report(&k, r, sizeof r, 7, emit);
    // six or more keys at once, which a boot report cannot do
    for (int u = 4; u < 12; u++) r[2 + (u >> 3)] |= (u8)(1u << (u & 7));
    clear(); usbhid_kbd_report(&k, r, sizeof r, 8, emit); CHECK(strlen(out) == 8);
}

static void test_repeat(void) {
    usbhid_kbd_layout_t l; usbhid_boot_layout(&l);
    usbhid_kbd_t k; usbhid_kbd_init(&k, &l);
    u8 r[8] = {0}; r[2] = 4;
    clear(); usbhid_kbd_report(&k, r, 8, 1000, emit); CHECK(!strcmp(out, "a"));
    usbhid_kbd_tick(&k, 1499, emit); CHECK(nout == 1);
    usbhid_kbd_tick(&k, 1500, emit); CHECK(nout == 2);
    usbhid_kbd_tick(&k, 1510, emit); CHECK(nout == 2);                                 // not due yet
    usbhid_kbd_tick(&k, 1545, emit); CHECK(nout == 3);
    r[3] = 5; usbhid_kbd_report(&k, r, 8, 1600, emit);                                 // second key takes over the repeat
    usbhid_kbd_tick(&k, 2100, emit); CHECK(out[nout - 1] == 'b');
    memset(r, 0, 8); usbhid_kbd_report(&k, r, 8, 2200, emit);                          // release
    int n = nout; usbhid_kbd_tick(&k, 3000, emit); CHECK(nout == n);
    // a lost release report: repeat gives up after 10 s instead of typing forever
    r[2] = 4; usbhid_kbd_report(&k, r, 8, 5000, emit);
    n = nout; usbhid_kbd_tick(&k, 15001, emit); CHECK(nout == n);
    usbhid_kbd_tick(&k, 20000, emit); CHECK(nout == n);
    // clock wrap
    memset(r, 0, 8); usbhid_kbd_report(&k, r, 8, 0xFFFFFF00u, emit);
    r[2] = 4; usbhid_kbd_report(&k, r, 8, 0xFFFFFF00u, emit); n = nout;
    usbhid_kbd_tick(&k, 0xFFFFFF00u + 600, emit); CHECK(nout == n + 1);
}

static void test_interval(void) {
    CHECK(usbhid_xhci_interval(1, 1) == 3);      // full speed, 1 ms
    CHECK(usbhid_xhci_interval(2, 10) == 6);     // low speed keyboard, 10 ms -> 8 ms
    CHECK(usbhid_xhci_interval(1, 255) == 10);   // clamped
    CHECK(usbhid_xhci_interval(1, 0) == 3);
    CHECK(usbhid_xhci_interval(3, 1) == 0);      // high speed
    CHECK(usbhid_xhci_interval(3, 4) == 3);
    CHECK(usbhid_xhci_interval(4, 16) == 15);
    CHECK(usbhid_xhci_interval(4, 0) == 0);
    CHECK(usbhid_xhci_interval(3, 200) == 15);
}

static unsigned rng = 12345;
static unsigned rnd(void) { rng = rng * 1103515245u + 12345u; return rng >> 8; }

static void test_fuzz(void) {
    u8 buf[300];
    usbhid_iface_t f[USBHID_MAX_IFACES]; usbhid_kbd_layout_t l;
    for (int it = 0; it < 20000; it++) {
        int len = rnd() % sizeof buf;
        for (int i = 0; i < len; i++) buf[i] = (u8)rnd();
        if (it % 3 == 0 && len > 4) { buf[0] = 9; buf[1] = 2; }          // look like a config descriptor
        usbhid_parse_config(buf, (u16)len, f, USBHID_MAX_IFACES);
        usbhid_parse_report_desc(buf, (u16)len, &l);
        // mutate the real descriptors too
        u8 m[sizeof boot_desc]; memcpy(m, boot_desc, sizeof m);
        for (int j = 0; j < 4; j++) m[rnd() % sizeof m] = (u8)rnd();
        if (usbhid_parse_report_desc(m, sizeof m, &l)) {
            usbhid_kbd_t k; usbhid_kbd_init(&k, &l);
            for (int j = 0; j < 8; j++) { u8 rep[70]; for (int i = 0; i < 70; i++) rep[i] = (u8)rnd(); usbhid_kbd_report(&k, rep, (u16)(rnd() % 70), (u32)it, emit); usbhid_kbd_tick(&k, (u32)it * 3, emit); }
        }
    }
    CHECK(1);
}

int main(void) {
    test_config(); test_report_desc(); test_decode_boot(); test_all_printable(); test_decode_nkro();
    test_repeat(); test_interval(); test_fuzz();
    printf("usbhid: %d passed, %d failed\n", n_pass, n_fail);
    return n_fail ? 1 : 0;
}
