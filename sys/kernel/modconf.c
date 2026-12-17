// SPDX-License-Identifier: BSD-3-Clause
#include "modconf.h"
#include "string.h"

static void bad(modconf_t *o, const char *msg, int line) {
    if (o->bad++ == 0) { size_t i = 0; for (; msg[i] && i < 60; i++) o->first_error[i] = msg[i]; o->first_error[i++] = ' '; o->first_error[i++] = '('; o->first_error[i++] = 'l'; o->first_error[i++] = 'i'; o->first_error[i++] = 'n'; o->first_error[i++] = 'e'; o->first_error[i++] = ' ';
        char t[8]; k_itoa((u32)line, t, 10); for (char *p = t; *p && i < 77; p++) o->first_error[i++] = *p; o->first_error[i++] = ')'; o->first_error[i] = 0; }
}

void modconf_parse(const char *text, u32 len, modconf_t *o) {
    k_memset(o, 0, sizeof *o);
    bool in_modules = false; int line = 0; u32 i = 0;
    while (i < len) {
        u32 s = i; while (i < len && text[i] != '\n') i++;
        u32 e = i; if (i < len) i++;
        line++;
        for (u32 k = s; k < e; k++) if (text[k] == '#' || text[k] == ';') { e = k; break; }           // comment to the end of the line
        while (s < e && (text[s] == ' ' || text[s] == '\t')) s++;
        while (e > s && (text[e - 1] == ' ' || text[e - 1] == '\t' || text[e - 1] == '\r')) e--;
        if (s == e) continue;
        if (text[s] == '[') { in_modules = (e - s == 9 && !k_strncmp(text + s, "[Modules]", 9)); if (text[e - 1] != ']') bad(o, "unterminated [section]", line); continue; }
        if (!in_modules) continue;
        u32 eq = s; while (eq < e && text[eq] != '=') eq++;
        if (eq == e) { bad(o, "expected name=true or name=false", line); continue; }
        u32 ne = eq; while (ne > s && text[ne - 1] == ' ') ne--;
        u32 vs = eq + 1; while (vs < e && text[vs] == ' ') vs++;
        u32 nl = ne - s, vl = e - vs;
        bool ok = nl > 0 && nl < 32;
        for (u32 k = 0; ok && k < nl; k++) { char c = text[s + k]; ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-'; }
        if (!ok) { bad(o, "bad module name", line); continue; }
        bool on;
        if ((vl == 4 && !k_strncmp(text + vs, "true", 4)) || (vl == 3 && !k_strncmp(text + vs, "yes", 3)) || (vl == 1 && text[vs] == '1')) on = true;
        else if ((vl == 5 && !k_strncmp(text + vs, "false", 5)) || (vl == 2 && !k_strncmp(text + vs, "no", 2)) || (vl == 1 && text[vs] == '0')) on = false;
        else { bad(o, "value must be true or false", line); continue; }
        if (o->n >= MODCONF_MAX) { bad(o, "too many modules listed", line); continue; }
        modconf_entry_t *m = &o->e[o->n++]; k_memcpy(m->name, text + s, nl); m->name[nl] = 0; m->on = on; m->line = line;
    }
}
