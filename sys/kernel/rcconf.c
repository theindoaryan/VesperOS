// SPDX-License-Identifier: BSD-3-Clause
#include "rcconf.h"
#include "string.h"

static bool is_ws(char c) { return c == ' ' || c == '\t' || c == '\r'; }
static bool is_name0(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_'; }
static bool is_name(char c) { return is_name0(c) || (c >= '0' && c <= '9'); }

static void set(rc_conf_t *c, const char *key, const char *val, int line, rc_warn_t warn) {
    for (int i = 0; i < c->n; i++)
        if (k_streq(c->e[i].key, key)) { k_strcpy(c->e[i].val, val); c->e[i].line = (u16)line; return; }   // last one wins
    if (c->n >= RC_MAX) { c->warnings++; if (warn) warn(line, "too many settings, ignored"); return; }
    k_strcpy(c->e[c->n].key, key);
    k_strcpy(c->e[c->n].val, val);
    c->e[c->n].line = (u16)line;
    c->n++;
}

#define BAD(msg) do { c->warnings++; if (warn) warn(line, msg); goto next_line; } while (0)

void rc_parse(rc_conf_t *c, const char *text, rc_warn_t warn) {
    c->n = 0; c->warnings = 0;
    int line = 0;
    const char *p = text;
    while (*p) {
        line++;
        while (is_ws(*p)) p++;
        for (;;) {                                           // one assignment per round, a line may hold several
            while (is_ws(*p)) p++;
            if (*p == 0 || *p == '\n' || *p == '#') break;
            char key[RC_KEY_MAX], val[RC_VAL_MAX];
            size_t kl = 0;
            if (!is_name0(*p)) BAD("expected name=\"value\"");
            while (is_name(*p)) { if (kl + 1 < sizeof key) key[kl] = *p; kl++; p++; }
            if (kl >= sizeof key) BAD("name is too long");
            key[kl] = 0;
            while (is_ws(*p)) p++;
            if (*p != '=') BAD("expected name=\"value\"");
            p++;
            while (is_ws(*p)) p++;
            size_t vl = 0;
            int cut = 0;
            if (*p == '"') {
                p++;
                while (*p && *p != '"' && *p != '\n') {
                    char ch = *p++;
                    if (ch == '\\' && (*p == '"' || *p == '\\')) ch = *p++;
                    if (vl + 1 < sizeof val) val[vl++] = ch; else cut = 1;
                }
                if (*p != '"') BAD("missing closing quote");
                p++;
            } else if (*p == '\'') {
                p++;
                while (*p && *p != '\'' && *p != '\n') { if (vl + 1 < sizeof val) val[vl++] = *p; else cut = 1; p++; }
                if (*p != '\'') BAD("missing closing quote");
                p++;
            } else {
                while (*p && !is_ws(*p) && *p != '\n' && *p != '#') { if (vl + 1 < sizeof val) val[vl++] = *p; else cut = 1; p++; }
            }
            val[vl] = 0;
            if (cut) { c->warnings++; if (warn) warn(line, "value is too long, cut"); }
            if (*p && !is_ws(*p) && *p != '\n' && *p != '#') BAD("expected a space after the value");
            set(c, key, val, line, warn);
        }
    next_line:
        while (*p && *p != '\n') p++;                         // skip the rest of a bad line or a comment
        if (*p == '\n') p++;
    }
}

const rc_entry_t *rc_find(const rc_conf_t *c, const char *key) {
    for (int i = 0; i < c->n; i++) if (k_streq(c->e[i].key, key)) return &c->e[i];
    return NULL;
}

static bool ieq(const char *a, const char *b) {
    for (; *a && *b; a++, b++) {
        char x = *a, y = *b;
        if (x >= 'A' && x <= 'Z') x = (char)(x + 32);
        if (y >= 'A' && y <= 'Z') y = (char)(y + 32);
        if (x != y) return false;
    }
    return *a == *b;
}

int rc_bool(const char *v) {
    if (ieq(v, "true") || ieq(v, "yes") || ieq(v, "on") || k_streq(v, "1")) return 1;
    if (ieq(v, "false") || ieq(v, "no") || ieq(v, "off") || k_streq(v, "0")) return 0;
    return -1;
}

const rc_entry_t *rc_find_enable(const rc_conf_t *c, const char *name) {
    char key[RC_KEY_MAX];
    size_t n = k_strlen(name);
    if (n + 13 >= sizeof key) return NULL;
    for (size_t i = 0; i < n; i++) key[i] = name[i] == '-' ? '_' : name[i];
    k_strcpy(key + n, "_enable_init");
    const rc_entry_t *e = rc_find(c, key);
    if (e) return e;
    key[n] = 0;
    k_strcpy(key + n, "_enable");
    return rc_find(c, key);
}
