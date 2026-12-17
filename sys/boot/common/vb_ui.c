// SPDX-License-Identifier: BSD-3-Clause
// VesperBoot menu: black screen, the VesperOS orb and the copyright notice in a panel on the left, a GRUB 2 style list
// of boot entries on the right (arrows select, Enter boots, e edits the kernel arguments, 1-9 jump to an entry, r reboots).
// Without a framebuffer the same menu is drawn in 80x25 text mode.
#include "vb.h"
#include "../../kernel/font8x16.h"
#include "logo_data.h"

#define C_BG     0x000000u
#define C_FG     0xDCDCDCu
#define C_DIM    0x8A8A8Au
#define C_ACCENT 0x7B3FD0u          // the purple of the logo
#define C_SELBG  0x5B2A9Cu
#define C_WARN   0xFFB84Du

// the copyright sign is not in the ASCII font: character 1 draws it
static const u8 glyph_copy[16] = { 0, 0, 0, 0, 0x3C, 0x42, 0x99, 0xA1, 0xA1, 0x99, 0x42, 0x3C, 0, 0, 0, 0 };

static u32 pack(const vb_plat_t *p, u32 rgb) {
    return (((rgb >> 16) & 0xFF) << p->rpos) | (((rgb >> 8) & 0xFF) << p->gpos) | ((rgb & 0xFF) << p->bpos);
}
static void rect(const vb_plat_t *p, int x, int y, int w, int h, u32 rgb) {
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > (int)p->w) w = (int)p->w - x;
    if (y + h > (int)p->h) h = (int)p->h - y;
    u32 v = pack(p, rgb);
    for (int j = 0; j < h; j++) { u32 *row = (u32 *)(p->fb + (u32)(y + j) * p->pitch) + x; for (int i = 0; i < w; i++) row[i] = v; }
}
static void glyph(const vb_plat_t *p, int x, int y, char ch, int sc, u32 fg) {
    const u8 *g = ch == 1 ? glyph_copy : ((u8)ch >= 32 && (u8)ch < 127 ? font8x16[(u8)ch - 32] : font8x16[0]);
    u32 v = pack(p, fg);
    for (int r = 0; r < 16; r++)
        for (int b = 0; b < 8; b++) {
            if (!(g[r] & (0x80 >> b))) continue;
            int px = x + b * sc, py = y + r * sc;
            for (int j = 0; j < sc; j++) {
                if (py + j < 0 || py + j >= (int)p->h) continue;
                u32 *row = (u32 *)(p->fb + (u32)(py + j) * p->pitch);
                for (int i = 0; i < sc; i++) if (px + i >= 0 && px + i < (int)p->w) row[px + i] = v;
            }
        }
}
static void text(const vb_plat_t *p, int x, int y, const char *s, int sc, u32 fg) { for (; *s; s++, x += 8 * sc) glyph(p, x, y, *s, sc, fg); }
static int tw(const char *s, int sc) { return (int)k_strlen(s) * 8 * sc; }
static void text_c(const vb_plat_t *p, int cx, int y, const char *s, int sc, u32 fg) { text(p, cx - tw(s, sc) / 2, y, s, sc, fg); }

static void logo(const vb_plat_t *p, int x0, int y0) {
    for (int y = 0; y < VB_LOGO_H; y++) {
        u32 *row = (u32 *)(p->fb + (u32)(y0 + y) * p->pitch) + x0;
        const u8 *s = vb_logo + y * VB_LOGO_W * 3;
        for (int x = 0; x < VB_LOGO_W; x++, s += 3) row[x] = pack(p, ((u32)s[0] << 16) | ((u32)s[1] << 8) | s[2]);
    }
}

// ---- layout (graphics)
typedef struct { int panel, x0, bw, ey, rowh, boxy, boxh; } lay_t;
static lay_t layout(const vb_plat_t *p, int nrows) {
    lay_t l;
    l.panel = (int)p->w / 4; if (l.panel < 200) l.panel = 200;
    l.x0 = l.panel + 32; l.bw = (int)p->w - l.x0 - 32;
    l.rowh = 24; l.boxy = 132; l.boxh = nrows * l.rowh + 16;
    l.ey = l.boxy + l.boxh;
    return l;
}

static void status(const vb_plat_t *p, const lay_t *l, int secs, const char *notice, int editing, const char *edit) {
    int y = (int)p->h - 112, w = l->bw;
    rect(p, l->x0, y, w, 100, C_BG);
    if (editing) {
        text(p, l->x0, y, "Kernel arguments (Enter boots, Esc cancels):", 1, C_FG);
        rect(p, l->x0, y + 24, w, 24, 0x151515);
        text(p, l->x0 + 8, y + 28, edit, 1, 0xFFFFFF);
        rect(p, l->x0 + 8 + tw(edit, 1), y + 28, 8, 16, C_ACCENT);
        return;
    }
    text(p, l->x0, y, "Use the UP and DOWN arrow keys to select an entry, HOME/END jump.", 1, C_DIM);
    text(p, l->x0, y + 20, "ENTER boots it, 'e' edits its kernel arguments, 1-9 pick an entry, 'r' reboots.", 1, C_DIM);
    if (secs >= 0) {
        char t[80] = "The highlighted entry will be started automatically in ";
        size_t n = k_strlen(t);
        char d[12]; k_itoa((u32)secs, d, 10);
        k_strcpy(t + n, d); k_strcat(t, "s.");
        text(p, l->x0, y + 52, t, 1, C_FG);
    }
    if (notice && *notice) text(p, l->x0, y + 76, notice, 1, C_WARN);
}

static void entries_gfx(const vb_plat_t *p, const lay_t *l, const vb_config_t *c, int sel) {
    rect(p, l->x0 + 1, l->boxy + 1, l->bw - 2, l->boxh - 2, C_BG);
    for (int i = 0; i <= c->n; i++) {
        int y = l->boxy + 8 + i * l->rowh;
        char line[96];
        const char *label = i < c->n ? c->e[i].title : "Reboot";
        k_strcpy(line, " "); k_strcat(line, label);
        if (i == sel) rect(p, l->x0 + 4, y, l->bw - 8, l->rowh - 2, C_SELBG);
        text(p, l->x0 + 12, y + 4, line, 1, i == sel ? 0xFFFFFF : C_FG);
        if (i < 9) { char n[3] = { (char)('1' + i), 0, 0 }; if (i == c->n) n[0] = 'r'; text(p, l->x0 + l->bw - 28, y + 4, n, 1, i == sel ? 0xD8C8F8 : C_DIM); }
    }
}

static void draw_gfx(const vb_plat_t *p, const vb_config_t *c, int sel, int secs, const char *notice) {
    lay_t l = layout(p, c->n + 1);
    rect(p, 0, 0, (int)p->w, (int)p->h, C_BG);
    int cx = l.panel / 2, top = ((int)p->h - 250) / 2;
    if (top < 8) top = 8;
    logo(p, cx - VB_LOGO_W / 2, top);
    text_c(p, cx, top + VB_LOGO_H + 14, "VesperOS", 2, 0xFFFFFF);
    text_c(p, cx, top + VB_LOGO_H + 52, "VesperOS(TM)", 1, C_DIM);
    text_c(p, cx, top + VB_LOGO_H + 72, "\x01 Sajid Vinayak Ramnarine", 1, C_FG);
    rect(p, l.panel, 24, 1, (int)p->h - 48, C_ACCENT);                          // divider
    text(p, l.x0, 40, VB_NAME, 2, 0xFFFFFF);
    text(p, l.x0 + tw(VB_NAME, 2) + 12, 48, "version " VB_VERSION, 1, C_DIM);
    text(p, l.x0, 100, "Choose what to start:", 1, C_DIM);
    rect(p, l.x0, l.boxy, l.bw, 1, C_ACCENT); rect(p, l.x0, l.boxy + l.boxh - 1, l.bw, 1, C_ACCENT);
    rect(p, l.x0, l.boxy, 1, l.boxh, C_ACCENT); rect(p, l.x0 + l.bw - 1, l.boxy, 1, l.boxh, C_ACCENT);
    entries_gfx(p, &l, c, sel);
    status(p, &l, secs, notice, 0, "");
}

// ---- text mode fallback
static void tput(const vb_plat_t *p, int r, int col, const char *s, u8 attr) { for (; *s && col < 80; s++, col++) p->text_put(r, col, *s == 1 ? '(' : *s, attr); }
static void tfill(const vb_plat_t *p, int r, int c0, int c1, u8 attr) { for (int c = c0; c < c1; c++) p->text_put(r, c, ' ', attr); }

static void draw_txt(const vb_plat_t *p, const vb_config_t *c, int sel, int secs, const char *notice, int editing, const char *edit) {
    for (int r = 0; r < 25; r++) tfill(p, r, 0, 80, 0x07);
    tput(p, 1, 3, VB_NAME " " VB_VERSION, 0x0F);
    tput(p, 2, 3, "VesperOS 1  -  \x01 Sajid Vinayak Ramnarine", 0x07);
    for (int c0 = 2; c0 < 78; c0++) { p->text_put(3, c0, '-', 0x05); p->text_put(5 + c->n + 2, c0, '-', 0x05); }
    for (int i = 0; i <= c->n && i < 14; i++) {
        char line[80]; k_strcpy(line, " "); k_strcat(line, i < c->n ? c->e[i].title : "Reboot");
        u8 a = i == sel ? 0x5F : 0x07;
        tfill(p, 5 + i, 3, 77, a); tput(p, 5 + i, 3, line, a);
    }
    int y = 5 + c->n + 4;
    if (editing) { tput(p, y, 3, "Kernel arguments (Enter boots, Esc cancels):", 0x07); tput(p, y + 1, 3, edit, 0x0F); return; }
    tput(p, y, 3, "UP/DOWN select, ENTER boots, 'e' edits the arguments, 'r' reboots.", 0x08);
    if (secs >= 0) { char t[80] = "Starting the highlighted entry in "; char d[12]; k_itoa((u32)secs, d, 10); k_strcat(t, d); k_strcat(t, "s."); tput(p, y + 2, 3, t, 0x07); }
    if (notice && *notice) tput(p, y + 4, 3, notice, 0x0E);
}

void vb_draw_menu(const vb_plat_t *p, const vb_config_t *c, int sel, int secs, const char *notice) {
    if (p->fb) draw_gfx(p, c, sel, secs, notice); else draw_txt(p, c, sel, secs, notice, 0, "");
}

void vb_message(const vb_plat_t *p, const char *msg) {
    if (p->fb) { lay_t l = layout(p, 1); rect(p, l.x0, (int)p->h - 36, l.bw, 24, C_BG); text(p, l.x0, (int)p->h - 32, msg, 1, C_WARN); }
    else { tfill(p, 23, 0, 80, 0x07); tput(p, 23, 3, msg, 0x0E); }
}

int vb_menu(const vb_plat_t *p, const vb_config_t *c, char *args, size_t argsz, const char *notice) {
    (void)argsz;                                                                 // args is VB_ARGS_MAX (64) bytes, same as the config values
    int sel = c->def, rows = c->n + 1;
    if (sel < 0 || sel >= c->n) sel = 0;
    int secs = c->timeout;
    if (secs == 0) { k_strcpy(args, c->e[sel].args); return sel; }              // boot at once, no menu
    lay_t l = layout(p, rows);
    vb_draw_menu(p, c, sel, secs, notice);
    int ms = 0, editing = 0;
    char edit[64];
    for (;;) {
        int k = p->getkey();
        if (k < 0) {
            p->idle();
            if (secs >= 0 && !editing && (ms += 10) >= 1000) {
                ms = 0;
                if (--secs <= 0) { k_strcpy(args, c->e[sel].args); return sel; }       // timeout="3" boots after 3 seconds
                if (p->fb) status(p, &l, secs, notice, 0, ""); else vb_draw_menu(p, c, sel, secs, notice);
            }
            continue;
        }
        if (secs >= 0) { secs = -1; }                                            // any key cancels the countdown
        if (editing) {
            size_t n = k_strlen(edit);
            if (k == VB_K_ENTER) { k_strcpy(args, edit); return sel; }
            if (k == VB_K_ESC) editing = 0;
            else if (k == VB_K_BS) { if (n) edit[n - 1] = 0; }
            else if (k >= 32 && k < 127 && n + 1 < sizeof edit) { edit[n] = (char)k; edit[n + 1] = 0; }
            if (p->fb) status(p, &l, -1, notice, editing, edit); else draw_txt(p, c, sel, -1, notice, editing, edit);
            if (!editing) vb_draw_menu(p, c, sel, -1, notice);
            continue;
        }
        int old = sel;
        if (k == VB_K_UP && sel > 0) sel--;
        else if (k == VB_K_DOWN && sel < rows - 1) sel++;
        else if (k == VB_K_HOME) sel = 0;
        else if (k == VB_K_END) sel = rows - 1;
        else if (k >= '1' && k <= '9' && k - '1' < rows) { sel = k - '1'; k = VB_K_ENTER; }
        else if (k == 'r' || k == 'R') { sel = rows - 1; k = VB_K_ENTER; }
        else if ((k == 'e' || k == 'E') && sel < c->n) {
            k_strcpy(edit, c->e[sel].args); editing = 1;
            if (p->fb) status(p, &l, -1, notice, 1, edit); else draw_txt(p, c, sel, -1, notice, 1, edit);
            continue;
        }
        if (k == VB_K_ENTER) {
            if (sel == rows - 1) return -1;
            k_strcpy(args, c->e[sel].args);
            return sel;
        }
        if (sel != old || k) { if (p->fb) { entries_gfx(p, &l, c, sel); status(p, &l, -1, notice, 0, ""); } else vb_draw_menu(p, c, sel, -1, notice); }
    }
}
