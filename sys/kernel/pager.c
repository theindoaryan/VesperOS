// SPDX-License-Identifier: BSD-3-Clause
#include "pager.h"
#include "string.h"

#define PG_MAX_LINES 2048
static u16 starts[PG_MAX_LINES];          // offset of every line in the text (the text is at most 64 KiB)
static int nlines;

static int lower(int c) { return (c >= 'A' && c <= 'Z') ? c + 32 : c; }

int pager_getkey(const pager_env_t *e) {
    int c = e->key();
    if (c != 27) return c;
    int n = e->key_nb();
    if (n == 0) return 27;                                    // a lone Esc
    if (n != '[' && n != 'O') return 27;
    int v = 0, c2;
    for (int guard = 0; guard < 8; guard++) {
        c2 = e->key_nb();
        if (c2 == 0) return 27;
        if (c2 >= '0' && c2 <= '9') { v = v * 10 + (c2 - '0'); continue; }
        switch (c2) {
        case 'A': return PK_UP;    case 'B': return PK_DOWN;
        case 'C': return PK_RIGHT; case 'D': return PK_LEFT;
        case 'H': return PK_HOME;  case 'F': return PK_END;
        case '~': return v == 5 ? PK_PGUP : v == 6 ? PK_PGDN : (v == 1 || v == 7) ? PK_HOME : (v == 4 || v == 8) ? PK_END : v == 3 ? PK_DEL : 0;
        default: return 0;
        }
    }
    return 0;
}

static void index_lines(const char *text) {
    nlines = 0;
    for (u32 i = 0; text[i] && nlines < PG_MAX_LINES; ) {
        starts[nlines++] = (u16)i;
        while (text[i] && text[i] != '\n') i++;
        if (text[i] == '\n') i++;
    }
}
static int line_len(const char *text, int i) { int n = 0; const char *p = text + starts[i]; if (*p == 1) { p++; } while (p[n] && p[n] != '\n') n++; return n; }

static bool line_has(const char *text, int i, const char *pat) {
    const char *p = text + starts[i]; if (*p == 1) p++;
    int n = line_len(text, i), m = (int)k_strlen(pat);
    for (int a = 0; a + m <= n; a++) { int b = 0; while (b < m && lower(p[a + b]) == lower(pat[b])) b++; if (b == m) return true; }
    return false;
}

static void draw(const pager_env_t *e, const char *title, const char *text, int top, const char *prompt, const char *note) {
    int body = e->rows - 1;
    static char buf[200], st[200];
    e->clear();
    for (int r = 0; r < body; r++) {
        int i = top + r;
        if (i >= nlines) { e->put("~\n", 0); continue; }
        const char *p = text + starts[i]; int heading = (*p == 1); if (heading) p++;
        int n = line_len(text, i); if (n > (int)sizeof buf - 2) n = (int)sizeof buf - 2;
        k_memcpy(buf, p, (size_t)n); buf[n] = '\n'; buf[n + 1] = 0;
        e->put(buf, heading ? 1 : 0);
    }
    // status bar: either the prompt being typed, or title and position
    int o = 0;
    if (prompt) { st[o++] = prompt[0]; for (const char *s = prompt + 1; *s && o < (int)sizeof st - 2; s++) st[o++] = *s; }
    else {
        const char *t = note ? note : title;
        for (; *t && o < 60; t++) st[o++] = *t;
        int last = top + body < nlines ? top + body : nlines;
        char num[24]; int pct = nlines ? (int)((long)last * 100 / nlines) : 100;
        const char *pre = last >= nlines ? "  (END)" : "  lines ";
        for (const char *s = pre; *s; s++) st[o++] = *s;
        if (last < nlines) { k_itoa((u32)top + 1, num, 10); for (char *s = num; *s; s++) st[o++] = *s; st[o++] = '-'; k_itoa((u32)last, num, 10); for (char *s = num; *s; s++) st[o++] = *s;
                             st[o++] = '/'; k_itoa((u32)nlines, num, 10); for (char *s = num; *s; s++) st[o++] = *s; st[o++] = ' '; k_itoa((u32)pct, num, 10); for (char *s = num; *s; s++) st[o++] = *s; st[o++] = '%'; }
        const char *help = "   h help  q quit";
        for (const char *s = help; *s && o < (int)sizeof st - 2; s++) st[o++] = *s;
    }
    while (o < e->cols - 1 && o < (int)sizeof st - 2) st[o++] = ' ';       // the bar covers the whole row; the last column is left free so the cursor does not wrap
    st[o] = 0;
    e->put(st, 2);
}

static void help(const pager_env_t *e) {
    e->clear();
    e->put("\x01" "Pager keys\n", 1);
    e->put("\n  Down, j, Enter       one line down\n  Up, k                one line up\n  Space, PageDown, f   one screen down\n"
           "  PageUp, b            one screen up\n  g, Home              top            G, End   bottom\n"
           "  /text                search forward  n next  N previous\n  :NUMBER              go to that line\n"
           "  q, :q Enter, Esc     quit\n\n  press any key to go back\n", 0);
    (void)e->key();
}

// reads a line at the bottom (for / and :). Returns 1 on Enter, 0 on Esc or when everything was erased.
static int read_prompt(const pager_env_t *e, const char *title, const char *text, int top, char lead, char *out, int max) {
    int n = 0; char shown[96];
    for (;;) {
        shown[0] = lead; int i = 0; for (; i < n && i < (int)sizeof shown - 3; i++) shown[1 + i] = out[i]; shown[1 + i] = '_'; shown[2 + i] = 0;
        draw(e, title, text, top, shown, NULL);
        int c = pager_getkey(e);
        if (c == '\n' || c == '\r') { out[n] = 0; return 1; }
        if (c == 27) return 0;
        if (c == 8 || c == 127) { if (n == 0) return 0; n--; continue; }
        if (c >= 32 && c < 127 && n < max - 1) out[n++] = (char)c;
    }
}

int pager_run(const pager_env_t *e, const char *title, const char *text) {
    index_lines(text);
    int body = e->rows - 1 < 3 ? 3 : e->rows - 1;
    int maxtop = nlines > body ? nlines - body : 0;
    int top = 0; char pat[64] = ""; const char *note = NULL;
    for (;;) {
        draw(e, title, text, top, NULL, note); note = NULL;
        int c = pager_getkey(e);
        switch (c) {
        case 'q': case 'Q': case 27: e->clear(); return 0;
        case PK_DOWN: case 'j': case '\n': case '\r': case 14 /* ^N */: if (top < maxtop) top++; break;
        case PK_UP: case 'k': case 16 /* ^P */: if (top > 0) top--; break;
        case ' ': case PK_PGDN: case 'f': case 6 /* ^F */: top += body - 1; if (top > maxtop) top = maxtop; break;
        case PK_PGUP: case 'b': case 2 /* ^B */: top -= body - 1; if (top < 0) top = 0; break;
        case 'd': top += body / 2; if (top > maxtop) top = maxtop; break;
        case 'u': top -= body / 2; if (top < 0) top = 0; break;
        case PK_HOME: case 'g': case '<': top = 0; break;
        case PK_END: case 'G': case '>': top = maxtop; break;
        case 'h': case '?': help(e); break;
        case ':': {
            char cmd[24];
            if (read_prompt(e, title, text, top, ':', cmd, sizeof cmd)) {
                if (!k_strcmp(cmd, "q") || !k_strcmp(cmd, "q!") || !k_strcmp(cmd, "quit") || !k_strcmp(cmd, "x")) { e->clear(); return 0; }
                int v = 0, ok = cmd[0] != 0; for (int i = 0; cmd[i]; i++) { if (cmd[i] < '0' || cmd[i] > '9') ok = 0; else v = v * 10 + (cmd[i] - '0'); }
                if (ok) { top = v > 0 ? v - 1 : 0; if (top > maxtop) top = maxtop; } else note = "unknown command (q quits, h is help)";
            }
            break; }
        case '/': {
            char in[64];
            if (!read_prompt(e, title, text, top, '/', in, sizeof in)) break;           // Esc: back to reading
            if (in[0]) k_strcpy(pat, in);
        }   __attribute__((fallthrough));   /* go to the first match after the current top line */
        case 'n': case 'N': {
            if (!pat[0]) { note = "no search pattern"; break; }
            int dir = (c == 'N') ? -1 : 1, found = -1;
            int from = (c == '/') ? top : top + dir;
            for (int step = 0; step < nlines; step++) {
                int i = ((from + dir * step) % nlines + nlines) % nlines;
                if (line_has(text, i, pat)) { found = i; break; }
            }
            if (found < 0) note = "pattern not found"; else { top = found > maxtop ? maxtop : found; if (found > maxtop) top = maxtop; }
            break; }
        default: break;
        }
    }
}
