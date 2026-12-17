// SPDX-License-Identifier: BSD-3-Clause
// Copyright (C) 2026 the VesperOS project authors
#include "usbhid.h"

// ---- configuration descriptor

int usbhid_parse_config(const u8 *cfg, u16 len, usbhid_iface_t *out, int max) {
    int n = 0;
    usbhid_iface_t *cur = NULL;
    u16 off = 0;
    if (len < 4 || cfg[1] != 0x02) return 0;
    off = cfg[0];                                          // skip the configuration descriptor itself
    while (off + 2 <= len) {
        u8 dl = cfg[off], dt = cfg[off + 1];
        if (dl < 2 || off + dl > len) break;
        if (dt == 0x04 && dl >= 9) {                       // interface
            cur = NULL;
            if (cfg[off + 3] == 0 && n < max) {            // alternate setting 0 only
                cur = &out[n++];
                cur->number = cfg[off + 2]; cur->cls = cfg[off + 5];
                cur->subclass = cfg[off + 6]; cur->protocol = cfg[off + 7];
                cur->ep_addr = 0; cur->ep_mps = 0; cur->ep_interval = 0; cur->report_len = 0;
            }
        } else if (dt == 0x21 && cur && dl >= 9) {         // hid descriptor: bcdHID, country, count, then (type, len) pairs
            u8 cnt = cfg[off + 5];
            for (u8 i = 0; i < cnt && (u16)(off + 6 + 3 * i + 3) <= off + dl; i++) {
                u16 o = (u16)(off + 6 + 3 * i);
                if (cfg[o] == 0x22) cur->report_len = (u16)(cfg[o + 1] | (cfg[o + 2] << 8));
            }
        } else if (dt == 0x05 && cur && dl >= 7) {         // endpoint
            u8 addr = cfg[off + 2], attr = cfg[off + 3];
            if ((addr & 0x80) && (attr & 3) == 3 && cur->ep_addr == 0) {
                cur->ep_addr = addr;
                cur->ep_mps = (u16)(cfg[off + 4] | (cfg[off + 5] << 8));
                cur->ep_interval = cfg[off + 6];
            }
        }
        off = (u16)(off + dl);
    }
    return n;
}

// ---- report descriptor

void usbhid_boot_layout(usbhid_kbd_layout_t *l) {
    l->report_id = 0;
    l->mod_bit = 0;
    l->arr_bit = 16; l->arr_size = 8; l->arr_count = 6; l->arr_base = 0;
    l->map_bit = 0; l->map_first = 0; l->map_count = 0;
}

typedef struct { u8 id; u16 bits; } cursor_t;

static u16 *cursor_for(cursor_t *c, int *n, u8 id) {
    for (int i = 0; i < *n; i++) if (c[i].id == id) return &c[i].bits;
    if (*n >= 8) return NULL;
    c[*n].id = id; c[*n].bits = 0;
    return &c[(*n)++].bits;
}

int usbhid_parse_report_desc(const u8 *d, u16 len, usbhid_kbd_layout_t *l) {
    cursor_t cur[8]; int ncur = 0;
    u32 page = 0, rsize = 0, rcount = 0, umin = 0, umax = 0;
    s32 lmin = 0;
    u8 rid = 0, have_range = 0, bound = 0, kid = 0;
    usbhid_kbd_layout_t k;
    k.report_id = 0; k.mod_bit = 0xFFFF; k.arr_bit = 0; k.arr_size = 0; k.arr_count = 0; k.arr_base = 0;
    k.map_bit = 0; k.map_first = 0; k.map_count = 0;

    for (u16 i = 0; i < len; ) {
        u8 b = d[i];
        if (b == 0xFE) { if (i + 1 >= len) break; i = (u16)(i + 3 + d[i + 1]); continue; }   // long item
        u8 sz = b & 3; if (sz == 3) sz = 4;
        u8 type = (b >> 2) & 3, tag = b >> 4;
        if (i + 1 + sz > len) break;
        u32 v = 0;
        for (u8 j = 0; j < sz; j++) v |= (u32)d[i + 1 + j] << (8 * j);
        s32 sv = (s32)v;
        if (sz == 1) sv = (s8)v; else if (sz == 2) sv = (s16)v;
        i = (u16)(i + 1 + sz);

        if (type == 1) {                                   // global
            if (tag == 0) page = v;
            else if (tag == 1) lmin = sv;
            else if (tag == 7) rsize = v;
            else if (tag == 8) rid = (u8)v;
            else if (tag == 9) rcount = v;
        } else if (type == 2) {                            // local
            if (tag == 1) { umin = v; have_range = 1; }
            else if (tag == 2) umax = v;
        } else if (type == 0) {                            // main
            if (tag == 8) {                                // input
                u16 *pos = cursor_for(cur, &ncur, rid);
                if (!pos) return 0;
                int is_const = v & 1, is_var = (v >> 1) & 1;
                if (page == 7 && !is_const && rcount > 0 && (!bound || rid == kid)) {
                    int hit = 0;
                    if (is_var && rsize == 1 && have_range && umin == 0xE0 && umax == 0xE7 && rcount == 8) {
                        k.mod_bit = *pos; hit = 1;
                    } else if (is_var && rsize == 1 && rcount > 8 && have_range) {
                        k.map_bit = *pos; k.map_first = (u16)umin; k.map_count = (u16)(rcount > 256 ? 256 : rcount); hit = 1;
                    } else if (!is_var && rsize >= 8 && rsize <= 16 && k.arr_size == 0) {
                        k.arr_bit = *pos; k.arr_size = (u8)rsize; k.arr_count = (u8)(rcount > 32 ? 32 : rcount);
                        k.arr_base = have_range ? (s16)((s32)umin - lmin) : 0; hit = 1;
                    }
                    if (hit && !bound) { bound = 1; kid = rid; }
                }
                *pos = (u16)(*pos + rsize * rcount);
            }
            have_range = 0; umin = umax = 0;               // locals do not survive a main item
        }
    }
    if (!bound || (k.arr_size == 0 && k.map_count == 0)) return 0;
    k.report_id = kid;
    if (kid) {                                             // reports with an id start with the id byte
        if (k.mod_bit != 0xFFFF) k.mod_bit = (u16)(k.mod_bit + 8);
        k.arr_bit = (u16)(k.arr_bit + 8);
        k.map_bit = (u16)(k.map_bit + 8);
    }
    *l = k;
    return 1;
}

// ---- keyboard reports

static u32 get_bits(const u8 *r, u16 len, u32 bit, u32 size) {
    u32 v = 0;
    if (bit + size > (u32)len * 8) return 0;
    for (u32 i = 0; i < size; i++) {
        u32 b = bit + i;
        if (r[b >> 3] & (1u << (b & 7))) v |= 1u << i;
    }
    return v;
}

void usbhid_kbd_init(usbhid_kbd_t *k, const usbhid_kbd_layout_t *l) {
    u8 *p = (u8 *)k;
    for (unsigned i = 0; i < sizeof *k; i++) p[i] = 0;
    k->lay = *l;
    k->num = 1;
}

static const char plain[] = "abcdefghijklmnopqrstuvwxyz1234567890\n\x1b\b\t -=[]\\#;'`,./";   // usages 4..56
static const char shifted[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ!@#$%^&*()\n\x1b\b\t _+{}|~:\"~<>?";
static const char keypad_ops[] = "/*-+\n";                                                  // usages 84..88
static const char keypad_num[] = "1234567890.";                                             // usages 89..99

static char key_char(usbhid_kbd_t *k, u8 u, u8 mods) {
    int shift = (mods & 0x22) != 0, ctrl = (mods & 0x11) != 0;
    char c = 0;
    if (u >= 4 && u <= 56) {
        int letter = u <= 29;
        int up = letter ? (shift ^ k->caps) : shift;
        c = up ? shifted[u - 4] : plain[u - 4];
    } else if (u >= 84 && u <= 88) {
        c = keypad_ops[u - 84];
    } else if (u >= 89 && u <= 99) {
        if (k->num) c = keypad_num[u - 89];
    } else if (u == 100) {
        c = shift ? '|' : '\\';                            // non-US backslash key
    }
    if (c && ctrl) {
        if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 1);
        else if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 1);
        else if (c == '[') c = 27;
    }
    return c;
}

void (*usbhid_vt_hook)(int n);   // Alt+F1..F4 (or Ctrl+Alt+F1..F4) switch to virtual terminal 0..3 when set; the tty layer sets it
int usbhid_cursor_keys;        // 1 = arrows, Home/End, PageUp/PageDown and Delete send ANSI sequences (ESC [ A ...); programs that read the keyboard turn it on

// usage -> the text after "ESC [" for a cursor key, or NULL
static const char *cursor_seq(u32 u) {
    switch (u) {
    case 0x52: return "A"; case 0x51: return "B"; case 0x4F: return "C"; case 0x50: return "D";
    case 0x4A: return "H"; case 0x4D: return "F"; case 0x4B: return "5~"; case 0x4E: return "6~"; case 0x4C: return "3~";
    default: return NULL;
    }
}

void usbhid_kbd_report(usbhid_kbd_t *k, const u8 *rep, u16 len, u32 now_ms, void (*emit)(char c)) {
    const usbhid_kbd_layout_t *l = &k->lay;
    u8 cur[32];
    u8 mods = 0;
    for (int i = 0; i < 32; i++) cur[i] = 0;
    if (l->report_id && (len < 1 || rep[0] != l->report_id)) return;

    if (l->mod_bit != 0xFFFF) mods = (u8)get_bits(rep, len, l->mod_bit, 8);
    for (u32 i = 0; i < l->arr_count; i++) {
        u32 v = get_bits(rep, len, l->arr_bit + i * l->arr_size, l->arr_size);
        if (v == 0) continue;
        if (v == 1) return;                                // ErrorRollOver: too many keys, keep the old state
        s32 u = (s32)v + l->arr_base;
        if (u >= 4 && u <= 255) cur[u >> 3] |= (u8)(1u << (u & 7));
    }
    for (u32 i = 0; i < l->map_count; i++) {
        if (!get_bits(rep, len, l->map_bit + i, 1)) continue;
        u32 u = l->map_first + i;
        if (u >= 4 && u <= 255) cur[u >> 3] |= (u8)(1u << (u & 7));
    }

    for (u32 u = 4; u < 256; u++) {
        int now = (cur[u >> 3] >> (u & 7)) & 1, was = (k->down[u >> 3] >> (u & 7)) & 1;
        if (!now || was) continue;
        if (u == 0x39) { k->caps ^= 1; continue; }         // caps lock
        if (u == 0x53) { k->num ^= 1; continue; }          // num lock
        if (usbhid_vt_hook && (mods & 0x44) && u >= 0x3A && u <= 0x3D) { usbhid_vt_hook((int)(u - 0x3A)); continue; }      // 0x44: left or right Alt
        if (usbhid_cursor_keys) { const char *seq = cursor_seq(u); if (seq) { emit(27); emit('['); for (; *seq; seq++) emit(*seq); continue; } }
        char c = key_char(k, (u8)u, mods);
        if (!c) continue;
        emit(c);
        k->rep_on = 1; k->rep_usage = (u8)u; k->rep_char = c;
        k->rep_next = now_ms + USBHID_REPEAT_DELAY_MS;
        k->rep_stop = now_ms + 10000;
    }
    for (int i = 0; i < 32; i++) k->down[i] = cur[i];
    if (k->rep_on && !((cur[k->rep_usage >> 3] >> (k->rep_usage & 7)) & 1)) k->rep_on = 0;
}

void usbhid_kbd_tick(usbhid_kbd_t *k, u32 now_ms, void (*emit)(char c)) {
    if (!k->rep_on) return;
    if ((s32)(now_ms - k->rep_stop) >= 0) { k->rep_on = 0; return; }   // lost release report, stop
    if ((s32)(now_ms - k->rep_next) < 0) return;
    emit(k->rep_char);
    k->rep_next = now_ms + USBHID_REPEAT_RATE_MS;
}

// ---- xhci interval

u8 usbhid_xhci_interval(u8 speed, u8 b) {
    if (speed >= 3) {                                      // high and super speed: 2^(b-1) microframes
        if (b < 1) b = 1;
        if (b > 16) b = 16;
        return (u8)(b - 1);
    }
    if (b < 1) b = 1;                                      // full and low speed: b is in ms, 8 microframes each
    u32 mf = (u32)b * 8;
    u8 e = 0;
    while ((2u << e) <= mf) e++;                           // floor(log2)
    if (e < 3) e = 3;
    if (e > 10) e = 10;
    return e;
}
