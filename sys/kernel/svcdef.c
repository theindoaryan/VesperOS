// SPDX-License-Identifier: BSD-3-Clause
#include "svcdef.h"
#include "string.h"

bool svcdef_name_ok(const char *n) {
    size_t l = k_strlen(n);
    if (l == 0 || l > SVC_NAME_MAX || n[0] == '.') return false;
    for (size_t i = 0; i < l; i++) {
        char c = n[i];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.')) return false;
    }
    return true;
}

static void fail(char *err, size_t n, const char *msg, int line) {
    size_t o = 0; for (; msg[o] && o + 12 < n; o++) err[o] = msg[o];
    if (line > 0 && o + 12 < n) { const char *s = " (line "; for (; *s; s++) err[o++] = *s; char t[8]; k_itoa((u32)line, t, 10); for (char *p = t; *p; p++) err[o++] = *p; err[o++] = ')'; }
    err[o] = 0;
}
static bool put(char *dst, size_t cap, const char *v, size_t vl) { if (vl == 0 || vl >= cap) return false; k_memcpy(dst, v, vl); dst[vl] = 0; return true; }

// "a b c" or "a, b" -> names
static bool add_list(char (*dst)[SVC_NAME_MAX + 1], int *n, const char *v, size_t vl) {
    size_t i = 0;
    while (i < vl) {
        while (i < vl && (v[i] == ' ' || v[i] == ',' || v[i] == '\t')) i++;
        size_t s = i; while (i < vl && v[i] != ' ' && v[i] != ',' && v[i] != '\t') i++;
        if (i == s) break;
        if (*n >= SVC_DEPS_MAX || i - s > SVC_NAME_MAX) return false;
        char tmp[SVC_NAME_MAX + 1]; k_memcpy(tmp, v + s, i - s); tmp[i - s] = 0;
        if (!svcdef_name_ok(tmp)) return false;
        k_strcpy(dst[(*n)++], tmp);
    }
    return true;
}

int svcdef_parse(const char *file, const char *text, u32 len, svcdef_t *o, char *err, size_t errsz) {
    k_memset(o, 0, sizeof *o);
    if (len > SVC_FILE_MAX) { fail(err, errsz, "file is larger than 2 KiB", 0); return -1; }
    enum { S_NONE, S_SERVICE, S_DEPS, S_START, S_INSTALL, S_UNKNOWN } sec = S_NONE;
    bool have_name = false; int line = 0;
    u32 i = 0;
    while (i < len) {
        u32 s = i; while (i < len && text[i] != '\n') i++;
        u32 e = i; if (i < len) i++;
        line++;
        if (e - s > 255) { fail(err, errsz, "line longer than 255 characters", line); return -1; }
        while (s < e && (text[s] == ' ' || text[s] == '\t')) s++;
        while (e > s && (text[e - 1] == ' ' || text[e - 1] == '\t' || text[e - 1] == '\r')) e--;
        if (s == e || text[s] == '#' || text[s] == ';') continue;
        if (text[s] == '[') {
            if (text[e - 1] != ']') { fail(err, errsz, "unterminated [section]", line); return -1; }
            size_t l = e - s - 2; const char *n = text + s + 1;
            sec = (l == 7 && !k_strncmp(n, "Service", 7)) ? S_SERVICE : (l == 12 && !k_strncmp(n, "Dependencies", 12)) ? S_DEPS :
                  (l == 5 && !k_strncmp(n, "Start", 5)) ? S_START : (l == 7 && !k_strncmp(n, "Install", 7)) ? S_INSTALL : S_UNKNOWN;
            continue;
        }
        u32 eq = s; while (eq < e && text[eq] != '=') eq++;
        if (eq == e) { fail(err, errsz, "expected Key=Value", line); return -1; }
        u32 ke = eq; while (ke > s && text[ke - 1] == ' ') ke--;
        u32 vs = eq + 1; while (vs < e && text[vs] == ' ') vs++;
        size_t kl = ke - s, vl = e - vs; const char *k = text + s, *v = text + vs;
#define KEY(x) (kl == sizeof x - 1 && !k_strncmp(k, x, kl))
        if (sec == S_NONE) { fail(err, errsz, "a key before any [section]", line); return -1; }
        if (sec == S_SERVICE && KEY("Name")) { if (!put(o->name, sizeof o->name, v, vl) || !svcdef_name_ok(o->name)) { fail(err, errsz, "bad Name", line); return -1; } have_name = true; }
        else if (sec == S_SERVICE && KEY("Description")) { if (vl >= sizeof o->desc) vl = sizeof o->desc - 1; k_memcpy(o->desc, v, vl); o->desc[vl] = 0; }
        else if (sec == S_START && KEY("ExecStart")) { if (!put(o->exec, sizeof o->exec, v, vl)) { fail(err, errsz, "ExecStart empty or too long", line); return -1; } }
        else if (sec == S_DEPS && KEY("Requires")) { if (!add_list(o->requires, &o->nrequires, v, vl)) { fail(err, errsz, "bad or too many Requires", line); return -1; } }
        else if (sec == S_DEPS && KEY("After")) { if (!add_list(o->after, &o->nafter, v, vl)) { fail(err, errsz, "bad or too many After", line); return -1; } }
        else if (sec == S_INSTALL && KEY("DefaultEnabled")) {
            if (vl == 4 && !k_strncmp(v, "true", 4)) o->default_enabled = true;
            else if (vl == 5 && !k_strncmp(v, "false", 5)) o->default_enabled = false;
            else { fail(err, errsz, "DefaultEnabled must be true or false", line); return -1; }
        }
        /* any other key is ignored, so newer definitions still load */
#undef KEY
    }
    if (!have_name) { fail(err, errsz, "no Name= in [Service]", 0); return -1; }
    if (!k_streq(o->name, file)) { fail(err, errsz, "Name= does not match the file name", 0); return -1; }
    for (int d = 0; d < o->nrequires; d++) if (k_streq(o->requires[d], o->name)) { fail(err, errsz, "a service cannot require itself", 0); return -1; }
    return 0;
}

static int find(const svcdef_t *defs, int n, const char *name) { for (int i = 0; i < n; i++) if (k_streq(defs[i].name, name)) return i; return -1; }

// depth first: state 0 new, 1 on the stack, 2 done, 3 refused
int svcdef_plan(const svcdef_t *defs, int n, const bool *want, int *order, svc_skip_t *skipped, int *nskipped) {
    u8 st[SVC_MAX]; bool need[SVC_MAX]; int cnt = 0, ns = 0;
    if (n > SVC_MAX) n = SVC_MAX;
    for (int i = 0; i < n; i++) { st[i] = 0; need[i] = want[i]; }
    for (int pass = 0; pass < n; pass++)                                  // pull in what the wanted services require
        for (int i = 0; i < n; i++) if (need[i]) for (int d = 0; d < defs[i].nrequires; d++) { int j = find(defs, n, defs[i].requires[d]); if (j >= 0) need[j] = true; }
    int stack[SVC_MAX], sp;
    for (int root = 0; root < n; root++) {
        if (!need[root] || st[root]) continue;
        // iterative DFS with an explicit stack of (node, next dependency index)
        int idx[SVC_MAX]; sp = 0; stack[sp] = root; idx[sp] = 0; st[root] = 1;
        while (sp >= 0) {
            int v = stack[sp];
            const svcdef_t *dv = &defs[v];
            int total = dv->nrequires + dv->nafter;
            if (idx[sp] < total) {
                int k = idx[sp]++;
                const char *dn = k < dv->nrequires ? dv->requires[k] : dv->after[k - dv->nrequires];
                bool hard = k < dv->nrequires;
                int j = find(defs, n, dn);
                if (j < 0) {
                    if (hard) { st[v] = 3; if (ns < SVC_MAX) { skipped[ns].idx = v; k_strcpy(skipped[ns].why, "requires a service that is not installed: "); k_strcat(skipped[ns].why, dn); ns++; } }
                    continue;
                }
                if (!need[j] && !hard) continue;                          // After= only matters for services that run anyway
                if (st[j] == 1) { st[v] = 3; if (ns < SVC_MAX) { skipped[ns].idx = v; k_strcpy(skipped[ns].why, "dependency cycle through "); k_strcat(skipped[ns].why, dn); ns++; } continue; }
                if (st[j] == 0) { sp++; stack[sp] = j; idx[sp] = 0; st[j] = 1; }
                else if (st[j] == 3 && hard && st[v] != 3) { st[v] = 3; if (ns < SVC_MAX) { skipped[ns].idx = v; k_strcpy(skipped[ns].why, "requirement failed to qualify: "); k_strcat(skipped[ns].why, dn); ns++; } }
                continue;
            }
            // all dependencies visited: a node whose hard dependency was refused is refused too
            if (st[v] != 3) {
                for (int d = 0; d < dv->nrequires; d++) { int j = find(defs, n, dv->requires[d]); if (j >= 0 && st[j] == 3) { st[v] = 3; if (ns < SVC_MAX) { skipped[ns].idx = v; k_strcpy(skipped[ns].why, "requirement not started: "); k_strcat(skipped[ns].why, dv->requires[d]); ns++; } break; } }
            }
            if (st[v] != 3) { st[v] = 2; order[cnt++] = v; }
            sp--;
        }
    }
    *nskipped = ns;
    return cnt;
}
