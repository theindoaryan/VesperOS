// SPDX-License-Identifier: BSD-3-Clause
#include "ps2kbd.h"
#include "ps2ctl.h"
#include "../include/io.h"

static bool shift_held = false;
// Unix mode (kernel/tty.c): Ctrl letters become control codes, the cursor keys become ANSI escape sequences, Alt+F1..F4 switch the virtual terminal.
static bool ctrl_held, alt_held, e0_prefix, unix_keys, cursor_keys;
static void (*vt_hook)(int);
static char pend[4]; static int pend_n, pend_i;
void ps2kbd_set_cursor_keys(bool on) { cursor_keys = on; }
void ps2kbd_set_unix_keys(bool on, void (*hook)(int)) { unix_keys = on; vt_hook = hook; }
static bool caps_lock  = false;

// scancodes currently held, so a repeated make-code without a break isn't typed twice
// side effect: no typematic auto-repeat
static bool key_down[128] = { false };

static const char sc_ascii[128] = {
    0,27,'1','2','3','4','5','6','7','8','9','0','-','=','\b',
    '\t','q','w','e','r','t','y','u','i','o','p','[',']','\n',
    0,'a','s','d','f','g','h','j','k','l',';','\'','`',
    0,'\\','z','x','c','v','b','n','m',',','.','/', 0,
    '*', 0,' ', 0,
};

static const char sc_ascii_shift[128] = {
    0,27,'!','@','#','$','%','^','&','*','(',')','_','+','\b',
    '\t','Q','W','E','R','T','Y','U','I','O','P','{','}','\n',
    0,'A','S','D','F','G','H','J','K','L',':','"','~',
    0,'|','Z','X','C','V','B','N','M','<','>','?', 0,
    '*', 0,' ', 0,
};

void ps2kbd_init(void) {
    shift_held = false;
    caps_lock  = false;
    for (int i = 0; i < 128; i++) key_down[i] = false;
}

char ps2kbd_poll(void) {
    if (pend_i < pend_n) { char c = pend[pend_i++]; if (pend_i == pend_n) pend_i = pend_n = 0; return c; }
    if (!ps2ctl_output_full()) return 0;
    if (ps2ctl_is_mouse_byte()) return 0;

    u8 sc = ps2ctl_read_data();
    if (sc == 0xE0) { e0_prefix = true; return 0; }                  // extended key: the next byte says which
    bool release = (sc & 0x80) != 0;
    sc &= 0x7F;
    if (sc >= 128) return 0;
    bool ext = e0_prefix; e0_prefix = false;
    if (sc == 0x1D) { ctrl_held = !release; return 0; }
    if (sc == 0x38) { alt_held = !release; return 0; }
    if (ext) {                                                         // cursor block: only Unix mode turns these into input
        if (release || !(unix_keys || cursor_keys)) return 0;
        const char *seq = 0;
        switch (sc) { case 0x48: seq = "A"; break; case 0x50: seq = "B"; break; case 0x4D: seq = "C"; break; case 0x4B: seq = "D"; break;
                      case 0x47: seq = "H"; break; case 0x4F: seq = "F"; break; case 0x49: seq = "5~"; break; case 0x51: seq = "6~"; break; case 0x53: seq = "3~"; break; }
        if (!seq) return 0;
        pend_n = 0; pend[pend_n++] = '['; for (; *seq; seq++) pend[pend_n++] = *seq; pend_i = 0;
        return 27;
    }
    if (unix_keys && alt_held && !release && sc >= 0x3B && sc <= 0x3E) { if (vt_hook) vt_hook(sc - 0x3B); return 0; }

    if (sc == 0x2A || sc == 0x36) {
        shift_held = !release;
        return 0;
    }
    if (sc == 0x3A && !release) {
        caps_lock = !caps_lock;
        return 0;
    }

    if (release) {
        key_down[sc] = false;
        return 0;
    }

    if (key_down[sc]) return 0;
    key_down[sc] = true;

    char c = shift_held ? sc_ascii_shift[sc] : sc_ascii[sc];
    if (unix_keys && ctrl_held && ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'))) return (char)(c & 0x1F);     // Ctrl-C = 3, Ctrl-D = 4 ...
    if (caps_lock && c >= 'a' && c <= 'z' && !shift_held) c -= 32;
    else if (caps_lock && c >= 'A' && c <= 'Z' && shift_held) c += 32;
    return c;
}

static void kbd_send_and_drain(u8 cmd, int drain_count) {
    ps2ctl_write_data(cmd);
    for (int i = 0; i < drain_count; i++) {
        int timeout = 2000000;
        while (!ps2ctl_output_full() && timeout--) io_wait();
        if (!ps2ctl_output_full()) return;
        if (ps2ctl_is_mouse_byte()) return;
        ps2ctl_read_data();
    }
}

int ps2kbd_module_init(void) {
    ps2kbd_init();
    kbd_send_and_drain(0xFF, 2);
    kbd_send_and_drain(0xF4, 1);
    return 0;
}
void ps2kbd_module_exit(void) {}
