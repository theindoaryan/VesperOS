// SPDX-License-Identifier: BSD-3-Clause
#ifdef __x86_64__
#include "tty.h"
#include "task.h"
#include "vga.h"
#include "string.h"
#include "../drivers/hid.h"
#include "../drivers/usbhid.h"
#include "../drivers/ps2kbd.h"

#define MAXR 60
#define MAXC 160
#define IFL_ICRNL 0400
#define OFL_OPOST 1
#define OFL_ONLCR 4
#define LFL_ISIG 1
#define LFL_ICANON 2
#define LFL_ECHO 010
#define LFL_ECHOE 020
#define V_INTR 0
#define V_ERASE 2
#define V_EOF 4
#define V_MIN 6

typedef struct { u32 iflag, oflag, cflag, lflag; u8 line; u8 cc[19]; } termios_t;
typedef struct {
    u16 cell[MAXR * MAXC];
    int row, col, srow, scol;
    u8 fg, bg; bool dim, rev, bold;
    int esc, nargs; int args[4]; bool priv;
    termios_t t;
    u8 line[256]; int ll;                         // the line being edited (canonical mode)
    u8 rq[1024]; int rh, rt;                      // bytes a read may take
    bool eof; int fg_pid;
} vt_t;
static vt_t vts[NVT];
static int active;
static int ROWS = 25, COLS = 80;

static const u8 ansi2vga[8] = { 0, 4, 2, 6, 1, 5, 3, 7 };
static u16 attr_of(const vt_t *v) { u8 f = v->fg, b = v->bg; if (v->bold && f < 8) f += 8; if (v->dim) f = 8; if (v->rev) { u8 x = f & 7; f = b; b = x; } return (u16)(f | (b << 4)); }
static void hw_cell(int r, int c, u16 cell) {
    if (r == ROWS - 1 && c == COLS - 1) return;       // writing the very last cell would scroll the screen
    u8 ch = (u8)(cell & 0xFF); if (ch < 32 || ch > 126) ch = ' ';
    vga_set_cursor(r, c); vga_set_color((u8)((cell >> 8) & 15), (u8)((cell >> 12) & 15)); vga_putc((char)ch);
}
static void redraw(const vt_t *v) {
    for (int r = 0; r < ROWS; r++) for (int c = 0; c < COLS; c++) hw_cell(r, c, v->cell[r * MAXC + c]);
    vga_set_cursor(v->row, v->col);
}
static void blank_range(vt_t *v, int r, int c0, int c1) {
    u16 blank = (u16)(' ' | (attr_of(v) & 0xF0) << 8 | (7 << 8)); (void)blank;
    for (int c = c0; c < c1; c++) { v->cell[r * MAXC + c] = (u16)(' ' | (7 << 8)); if (&vts[active] == v) hw_cell(r, c, v->cell[r * MAXC + c]); }
}
static void scroll(vt_t *v) {
    for (int r = 1; r < ROWS; r++) for (int c = 0; c < COLS; c++) v->cell[(r - 1) * MAXC + c] = v->cell[r * MAXC + c];
    for (int c = 0; c < COLS; c++) v->cell[(ROWS - 1) * MAXC + c] = (u16)(' ' | (7 << 8));
    if (&vts[active] == v) redraw(v);
}
static void newline(vt_t *v) { v->row++; if (v->row >= ROWS) { v->row = ROWS - 1; scroll(v); } }
static void cursor(vt_t *v) { if (&vts[active] == v) vga_set_cursor(v->row, v->col); }
static void sgr(vt_t *v, int n) {
    if (n == 0) { v->fg = 7; v->bg = 0; v->dim = v->rev = v->bold = false; }
    else if (n == 1) v->bold = true; else if (n == 2) v->dim = true; else if (n == 7) v->rev = true;
    else if (n == 22) v->bold = v->dim = false; else if (n == 27) v->rev = false;
    else if (n >= 30 && n <= 37) v->fg = ansi2vga[n - 30]; else if (n == 39) v->fg = 7;
    else if (n >= 40 && n <= 47) v->bg = ansi2vga[n - 40]; else if (n == 49) v->bg = 0;
    else if (n >= 90 && n <= 97) v->fg = (u8)(ansi2vga[n - 90] + 8);
}
static int arg(const vt_t *v, int i, int def) { return (i < v->nargs && v->args[i] > 0) ? v->args[i] : def; }
static void csi(vt_t *v, char f) {
    if (v->priv) return;                                              // ?25l, ?1000h ... are accepted and ignored
    switch (f) {
    case 'A': v->row -= arg(v, 0, 1); if (v->row < 0) v->row = 0; break;
    case 'B': v->row += arg(v, 0, 1); if (v->row >= ROWS) v->row = ROWS - 1; break;
    case 'C': v->col += arg(v, 0, 1); if (v->col >= COLS) v->col = COLS - 1; break;
    case 'D': v->col -= arg(v, 0, 1); if (v->col < 0) v->col = 0; break;
    case 'H': case 'f': v->row = arg(v, 0, 1) - 1; v->col = arg(v, 1, 1) - 1; if (v->row >= ROWS) v->row = ROWS - 1; if (v->col >= COLS) v->col = COLS - 1; if (v->row < 0) v->row = 0; if (v->col < 0) v->col = 0; break;
    case 'J': if (v->nargs && v->args[0] == 2) { for (int r = 0; r < ROWS; r++) for (int c = 0; c < COLS; c++) v->cell[r * MAXC + c] = (u16)(' ' | (7 << 8)); if (&vts[active] == v) vga_clear(); v->row = v->col = 0; } else { blank_range(v, v->row, v->col, COLS); for (int r = v->row + 1; r < ROWS; r++) blank_range(v, r, 0, COLS); } break;
    case 'K': if (!v->nargs || v->args[0] == 0) blank_range(v, v->row, v->col, COLS); else if (v->args[0] == 1) blank_range(v, v->row, 0, v->col + 1); else blank_range(v, v->row, 0, COLS); break;
    case 'm': if (!v->nargs) sgr(v, 0); for (int i = 0; i < v->nargs; i++) sgr(v, v->args[i]); break;
    case 's': v->srow = v->row; v->scol = v->col; break;
    case 'u': v->row = v->srow; v->col = v->scol; break;
    }
    cursor(v);
}
static void vt_putc(vt_t *v, u8 c) {
    if (v->esc == 1) { if (c == '[') { v->esc = 2; v->nargs = 0; v->priv = false; for (int i = 0; i < 4; i++) v->args[i] = 0; } else v->esc = 0; return; }
    if (v->esc == 2) {
        if (c == '?') { v->priv = true; return; }
        if (c >= '0' && c <= '9') { if (!v->nargs) v->nargs = 1; v->args[v->nargs - 1] = v->args[v->nargs - 1] * 10 + (c - '0'); return; }
        if (c == ';') { if (!v->nargs) v->nargs = 1; if (v->nargs < 4) v->nargs++; return; }
        v->esc = 0; csi(v, (char)c); return;
    }
    if (c == 27) { v->esc = 1; return; }
    if (c == '\n') { if (v->t.oflag & OFL_ONLCR) v->col = 0; newline(v); cursor(v); return; }
    if (c == '\r') { v->col = 0; cursor(v); return; }
    if (c == '\b') { if (v->col) v->col--; cursor(v); return; }
    if (c == '\t') { int n = (v->col + 8) & ~7; if (n >= COLS) n = COLS - 1; v->col = n; cursor(v); return; }
    if (c == 7 || c < 32) return;
    u16 cell = (u16)(c | (attr_of(v) << 8));
    v->cell[v->row * MAXC + v->col] = cell;
    if (&vts[active] == v) { hw_cell(v->row, v->col, cell); }
    if (++v->col >= COLS) { v->col = 0; newline(v); }
    cursor(v);
}

// ---- input ----
static void rq_put(vt_t *v, u8 c) { int n = (v->rt + 1) % (int)sizeof v->rq; if (n != v->rh) { v->rq[v->rt] = c; v->rt = n; } }
static void echo(vt_t *v, u8 c) { if (!(v->t.lflag & LFL_ECHO)) return; if (c == '\n') vt_putc(v, '\r'); vt_putc(v, c); }
static void input_char(int vi, u8 c) {
    vt_t *v = &vts[vi];
    if ((v->t.lflag & LFL_ISIG) && c == v->t.cc[V_INTR]) {
        vt_putc(v, '^'); vt_putc(v, 'C'); vt_putc(v, '\r'); vt_putc(v, '\n'); v->ll = 0;
        if (v->fg_pid > 1) task_kill(v->fg_pid, 2);
        return;
    }
    if (c == '\r' && (v->t.iflag & IFL_ICRNL)) c = '\n';
    if (!(v->t.lflag & LFL_ICANON)) { rq_put(v, c); echo(v, c); return; }
    if (c == 127 || c == 8) { if (v->ll) { v->ll--; if (v->t.lflag & LFL_ECHO) { vt_putc(v, '\b'); vt_putc(v, ' '); vt_putc(v, '\b'); } } return; }
    if (c == 21) { while (v->ll) { v->ll--; if (v->t.lflag & LFL_ECHO) { vt_putc(v, '\b'); vt_putc(v, ' '); vt_putc(v, '\b'); } } return; }
    if (c == v->t.cc[V_EOF]) { if (!v->ll) v->eof = true; else { for (int i = 0; i < v->ll; i++) rq_put(v, v->line[i]); v->ll = 0; } return; }
    if (c == '\n') { echo(v, c); for (int i = 0; i < v->ll; i++) rq_put(v, v->line[i]); rq_put(v, '\n'); v->ll = 0; return; }
    if (c >= 32 && v->ll < (int)sizeof v->line - 1) { v->line[v->ll++] = c; echo(v, c); }
}
void tty_poll(void) {
    hid_poll_all();
    char c;
    while ((c = hid_getchar())) input_char(active, (u8)c);
    for (int i = 0; i < NVT; i++) if (vts[i].rh != vts[i].rt || vts[i].eof) wakeup(&vts[i]);
}
long tty_read(int vi, u8 *buf, u32 n) {
    vt_t *v = &vts[vi];
    if (!n) return 0;
    for (;;) {
        if (v->rh != v->rt) {
            u32 k = 0;
            while (k < n && v->rh != v->rt) { buf[k++] = v->rq[v->rh]; v->rh = (v->rh + 1) % (int)sizeof v->rq; if (v->t.lflag & LFL_ICANON && buf[k - 1] == '\n') break; }
            return k;
        }
        if (v->eof) { v->eof = false; return 0; }
        if (!(v->t.lflag & LFL_ICANON) && v->t.cc[V_MIN] == 0) return 0;
        sleep_on(v);
        if (task_cur()->killed) return -4;
    }
}
long tty_write(int vi, const u8 *buf, u32 n) {
    vt_t *v = &vts[vi];
    for (u32 i = 0; i < n; i++) { if (buf[i] == '\n' && (v->t.oflag & OFL_OPOST) && (v->t.oflag & OFL_ONLCR)) vt_putc(v, '\r'); vt_putc(v, buf[i]); }
    return (long)n;
}
void tty_switch(int vi) { if (vi < 0 || vi >= NVT || vi == active) return; active = vi; vga_clear(); redraw(&vts[vi]); }
int tty_active(void) { return active; }
void tty_set_fg(int vi, int pid) { vts[vi].fg_pid = pid; }
int tty_ioctl(int vi, u64 req, u64 a, vm_space_t *sp) {
    vt_t *v = &vts[vi];
    switch (req) {
    case 0x5401: return vm_copy_to_user(sp, a, &v->t, sizeof v->t) ? -14 : 0;                          // TCGETS
    case 0x5402: case 0x5403: case 0x5404: { termios_t t; if (vm_copy_from_user(sp, &t, a, sizeof t)) return -14; v->t = t; return 0; }
    case 0x5413: { u16 ws[4] = { (u16)ROWS, (u16)COLS, 0, 0 }; return vm_copy_to_user(sp, a, ws, sizeof ws) ? -14 : 0; }
    case 0x540F: { int p = v->fg_pid; return vm_copy_to_user(sp, a, &p, sizeof p) ? -14 : 0; }
    case 0x5410: { int p; if (vm_copy_from_user(sp, &p, a, sizeof p)) return -14; v->fg_pid = p; return 0; }
    case 0x5606: tty_switch((int)a - 1); return 0;                                                      // VT_ACTIVATE (1-based, like Linux)
    }
    return -25;                                                                                          // ENOTTY
}
static void on_alt_fn(int n) { tty_switch(n); }
void tty_init(void) {
    ROWS = vga_rows(); COLS = vga_cols(); if (ROWS > MAXR) ROWS = MAXR; if (COLS > MAXC) COLS = MAXC;
    for (int i = 0; i < NVT; i++) {
        vt_t *v = &vts[i]; k_memset(v, 0, sizeof *v);
        for (int k = 0; k < MAXR * MAXC; k++) v->cell[k] = (u16)(' ' | (7 << 8));
        v->fg = 7; v->t.iflag = IFL_ICRNL; v->t.oflag = OFL_OPOST | OFL_ONLCR; v->t.cflag = 0xBF; v->t.lflag = LFL_ISIG | LFL_ICANON | LFL_ECHO | LFL_ECHOE;
        v->t.cc[V_INTR] = 3; v->t.cc[1] = 28; v->t.cc[V_ERASE] = 127; v->t.cc[3] = 21; v->t.cc[V_EOF] = 4; v->t.cc[V_MIN] = 1;
    }
    active = 0; vga_clear(); vga_set_cursor(0, 0);
    ps2kbd_set_unix_keys(true, on_alt_fn);
    hid_set_cursor_keys(true);                      // USB keyboards get arrows too
    usbhid_vt_hook = on_alt_fn;                     // and Alt+F1..F4, like the PS/2 keyboard
}
#endif
