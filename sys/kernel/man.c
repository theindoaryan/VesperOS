// SPDX-License-Identifier: BSD-3-Clause
#include "man.h"
#include "string.h"

static bool ieq(char a, char b) { if (a >= 'A' && a <= 'Z') a = (char)(a + 32); if (b >= 'A' && b <= 'Z') b = (char)(b + 32); return a == b; }
static bool contains(const char *h, const char *n) {
    if (!*n) return true;
    for (; *h; h++) { const char *a = h, *b = n; while (*a && *b && ieq(*a, *b)) { a++; b++; } if (!*b) return true; }
    return false;
}

const man_page_t *man_find(const char *name, char section) {
    static const char order[] = "187539246";
    for (int o = 0; order[o]; o++) {
        char want = section ? section : order[o];
        for (int i = 0; i < man_page_count; i++)
            if (man_pages[i].section == want && k_streq(man_pages[i].name, name)) return &man_pages[i];
        if (section) break;
    }
    return NULL;
}

int man_search(const char *word, int *out, int max) {
    int n = 0;
    for (int i = 0; i < man_page_count && n < max; i++)
        if (contains(man_pages[i].name, word) || contains(man_pages[i].summary, word)) out[n++] = i;
    return n;
}

// one screen line from the text at t. A logical line wider than the screen is cut at the last space that fits and continues on the next
// screen line with the same indent ("hang"). `first`: this is the start of a logical line. Returns how far the text advanced
static int piece(const char *t, int cols, int hang, bool first, char *out, int outmax, bool *heading, bool *ended) {
    int len = 0; while (t[len] && t[len] != '\n') len++;
    int room = cols - 1 - (first ? 0 : hang);
    if (room < 8) room = 8;
    int take = len, adv;
    if (len > room) {
        take = room;
        int sp = take; while (sp > 0 && t[sp] != ' ') sp--;
        int lead = 0; while (lead < len && t[lead] == ' ') lead++;
        if (sp > lead) take = sp;                                     // a space after the indent: break there
    }
    *heading = false;
    if (first && len > 0 && t[0] >= 'A' && t[0] <= 'Z') { *heading = true; for (int i = 0; i < len; i++) if (t[i] >= 'a' && t[i] <= 'z') *heading = false; }
    int o = 0;
    if (!first) for (int i = 0; i < hang && o + 1 < outmax; i++) out[o++] = ' ';
    for (int i = 0; i < take && o + 1 < outmax; i++) out[o++] = t[i];
    out[o] = 0;
    adv = take;
    *ended = take == len;
    if (*ended) { if (t[len] == '\n') adv++; }
    else while (t[adv] == ' ') adv++;
    return adv;
}

int man_wrap(const char *text, int cols, int line_from, char *out, int outmax) {
    bool h, e;
    return line_from + piece(text + line_from, cols, 0, true, out, outmax, &h, &e);
}

// Wraps a page for the screen into out: one title line (marked as a heading with \x01) and then the text, every line ending in '\n'.
// `src` is the page text without its title line. Returns the length.
static int render(const char *title, const char *src, int cols, char *out, int outmax) {
    int o = 0, pos = 0, hang = 0; bool first = true; char line[300];
    if (cols < 40) cols = 40;
    out[o++] = 1; for (const char *t = title; *t && o < outmax - 4; t++) out[o++] = *t; out[o++] = '\n';
    while (src[pos] && o < outmax - 320) {
        bool heading, ended;
        if (first) { int ind = 0; while (src[pos + ind] == ' ') ind++; hang = ind < cols / 2 ? ind : cols / 2; }
        pos += piece(src + pos, cols, hang, first, line, sizeof line - 2, &heading, &ended);
        first = ended;
        if (heading) out[o++] = 1;
        for (const char *t = line; *t; t++) out[o++] = *t;
        out[o++] = '\n';
    }
    out[o] = 0;
    return o;
}

static void show_text(const man_env_t *env, const char *title, const char *src) {
    static char wrapped[24576];
    int cols = env->cols < 40 ? 40 : env->cols;
    render(title, src, cols, wrapped, sizeof wrapped);
    if (env->pager) { pager_env_t pe = *env->pager; pe.cols = cols; pe.rows = env->rows; pager_run(&pe, title, wrapped); return; }
    // no full-screen pager (the old path, and the tests): print, and pause with a prompt after every screen
    int page_rows = env->rows - 1 < 5 ? 5 : env->rows - 1, row = 0;
    for (const char *p = wrapped; *p; ) {
        bool heading = (*p == 1); if (heading) p++;
        char l[320]; int n = 0; while (*p && *p != '\n' && n < 318) l[n++] = *p++;
        if (*p == '\n') p++;
        l[n++] = '\n'; l[n] = 0;
        env->put(l, heading);
        if (++row >= page_rows && *p) {
            env->put("-- more: space = next page, enter = next line, q = quit --", true);
            int k = env->key();
            env->put("\n", false);
            if (k == 'q' || k == 'Q' || k == 27) return;
            row = (k == '\n' || k == '\r') ? page_rows - 1 : 0;
        }
    }
}

static void show(const man_env_t *env, const man_page_t *pg) {
    char head[96]; k_strcpy(head, pg->name); k_strcat(head, "("); { char s[2] = { pg->section, 0 }; k_strcat(head, s); } k_strcat(head, ")  VesperOS Manual");
    show_text(env, head, pg->text);
}

// a page file on the volume: first line is the title, then a blank line, then the text
static bool show_file(const man_env_t *env, char section, const char *name) {
    static char buf[12288];
    static const char order[] = "187539246";
    for (int o = 0; order[o]; o++) {
        char want = section ? section : order[o];
        int n = env->read_page(want, name, buf, sizeof buf);
        if (n > 0) {
            int t = 0; while (buf[t] && buf[t] != '\n') t++;
            char title[100]; int tl = t < (int)sizeof title - 1 ? t : (int)sizeof title - 1; k_memcpy(title, buf, (size_t)tl); title[tl] = 0;
            const char *body = buf + t; while (*body == '\n') body++;
            show_text(env, title, body);
            return true;
        }
        if (section) break;
    }
    return false;
}

int man_main(const man_env_t *env, int argc, char **argv) {
    if (argc >= 2 && (k_streq(argv[1], "-k") || k_streq(argv[1], "-f"))) {
        if (argc < 3) { env->put("usage: man -k <word>\n", false); return 1; }
        int hits[64]; int n = man_search(argv[2], hits, 64);
        if (!n) { env->put("man: nothing appropriate\n", false); return 1; }
        for (int i = 0; i < n; i++) {
            const man_page_t *p = &man_pages[hits[i]]; char l[160];
            k_strcpy(l, p->name); k_strcat(l, "("); { char s[2] = { p->section, 0 }; k_strcat(l, s); } k_strcat(l, ")");
            while (k_strlen(l) < 22) k_strcat(l, " ");
            k_strcat(l, "- "); k_strcat(l, p->summary); k_strcat(l, "\n"); env->put(l, false);
        }
        return 0;
    }
    if (argc < 2) {
        env->put("usage: man [section] <page>      man -k <word>\nstart with: man vesperos      pages:\n", false);
        for (int i = 0; i < man_page_count; i++) { char l[96]; k_strcpy(l, "  "); k_strcat(l, man_pages[i].name); k_strcat(l, "("); { char s[2] = { man_pages[i].section, 0 }; k_strcat(l, s); } k_strcat(l, ")\n"); env->put(l, false); }
        return 0;
    }
    char section = 0; int ai = 1;
    if (argc >= 3 && argv[1][0] >= '1' && argv[1][0] <= '9' && !argv[1][1]) { section = argv[1][0]; ai = 2; }
    if (env->read_page && show_file(env, section, argv[ai])) return 0;       // the volume's /usr/share/man first, so an edited or added page wins
    const man_page_t *pg = man_find(argv[ai], section);
    if (!pg) { env->put("man: no manual entry for ", false); env->put(argv[ai], false); env->put("\n", false); return 1; }
    show(env, pg);
    return 0;
}
