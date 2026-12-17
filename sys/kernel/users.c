// SPDX-License-Identifier: BSD-3-Clause
#include "users.h"
#include "string.h"
#include "sha256.h"
#ifndef HOST_TEST
#include "storage_mount.h"
#include "rtc.h"
#include "vfs.h"
#endif

// ---- names, lookup

bool acct_valid_name(const char *n) {
    size_t len = k_strlen(n);
    if (len == 0 || len >= USER_NAME_MAX) return false;
    for (size_t i = 0; i < len; i++) {
        char c = n[i];
        bool ok = (c >= 'a' && c <= 'z') || c == '_' || (i > 0 && ((c >= '0' && c <= '9') || c == '-'));
        if (!ok) return false;
    }
    return true;
}

int acct_find_user(const acct_db_t *db, const char *name) { for (int i = 0; i < db->nusers; i++) if (k_streq(db->users[i].name, name)) return i; return -1; }
int acct_find_uid(const acct_db_t *db, u32 uid) { for (int i = 0; i < db->nusers; i++) if (db->users[i].uid == uid) return i; return -1; }
int acct_find_group(const acct_db_t *db, const char *name) { for (int i = 0; i < db->ngroups; i++) if (k_streq(db->groups[i].name, name)) return i; return -1; }
int acct_find_gid(const acct_db_t *db, u32 gid) { for (int i = 0; i < db->ngroups; i++) if (db->groups[i].gid == gid) return i; return -1; }

int acct_add_group(acct_db_t *db, const char *name, u32 gid) {
    if (!acct_valid_name(name)) return -1;
    if (acct_find_group(db, name) >= 0) return -2;
    if (db->ngroups >= GROUPS_MAX) return -3;
    if (gid == (u32)-1) { gid = 200; while (acct_find_gid(db, gid) >= 0) gid++; }
    group_t *g = &db->groups[db->ngroups++];
    k_memset(g, 0, sizeof *g);
    k_strcpy(g->name, name); g->gid = gid;
    return 0;
}

void acct_defaults(acct_db_t *db) {
    k_memset(db, 0, sizeof *db);
    acct_add_group(db, "root", GID_ROOT);
    acct_add_group(db, "wheel", GID_WHEEL);
    acct_add_group(db, "users", GID_USERS);
    acct_add_user(db, "root", UID_ROOT, GID_ROOT, "System Administrator", "/root", "/bin/twsh");
}

int acct_add_user(acct_db_t *db, const char *name, u32 uid, u32 gid, const char *gecos, const char *home, const char *shell) {
    if (!acct_valid_name(name)) return -1;
    if (acct_find_user(db, name) >= 0) return -2;
    if (db->nusers >= USERS_MAX) return -3;
    if (uid == (u32)-1) { uid = UID_FIRST; while (acct_find_uid(db, uid) >= 0) uid++; }
    else if (acct_find_uid(db, uid) >= 0) return -2;
    user_t *u = &db->users[db->nusers++];
    k_memset(u, 0, sizeof *u);
    k_strcpy(u->name, name); u->uid = uid; u->gid = gid;
    if (gecos) { size_t n = k_strlen(gecos); if (n >= sizeof u->gecos) n = sizeof u->gecos - 1; k_memcpy(u->gecos, gecos, n); u->gecos[n] = 0; for (size_t i = 0; i < n; i++) if (u->gecos[i] == ':' || u->gecos[i] == '\n') u->gecos[i] = ' '; }
    if (home) k_strcpy(u->home, home); else { k_strcpy(u->home, "/home/"); k_strcat(u->home, name); }
    k_strcpy(u->shell, shell ? shell : "/bin/twsh");
    return 0;
}

int acct_add_member(acct_db_t *db, const char *group, const char *user) {
    int g = acct_find_group(db, group), u = acct_find_user(db, user);
    if (g < 0 || u < 0) return -1;
    group_t *gp = &db->groups[g];
    for (int i = 0; i < gp->nmembers; i++) if (gp->members[i] == db->users[u].uid) return 0;
    if (gp->nmembers >= GROUP_MEMBERS) return -3;
    gp->members[gp->nmembers++] = db->users[u].uid;
    return 0;
}

bool acct_in_group(const acct_db_t *db, u32 uid, u32 gid) {
    int u = acct_find_uid(db, uid);
    if (u >= 0 && db->users[u].gid == gid) return true;
    int g = acct_find_gid(db, gid);
    if (g < 0) return false;
    for (int i = 0; i < db->groups[g].nmembers; i++) if (db->groups[g].members[i] == uid) return true;
    return false;
}

int acct_remove_user(acct_db_t *db, const char *name) {
    int u = acct_find_user(db, name);
    if (u < 0) return -1;
    if (db->users[u].uid == UID_ROOT) return -2;
    u32 uid = db->users[u].uid;
    for (int g = 0; g < db->ngroups; g++) {
        group_t *gp = &db->groups[g];
        for (int i = 0; i < gp->nmembers; i++) if (gp->members[i] == uid) { gp->members[i] = gp->members[--gp->nmembers]; break; }
    }
    db->users[u] = db->users[--db->nusers];
    return 0;
}

// ---- passwords: salted, iterated SHA-256. Not bcrypt, but not a bare hash either (rounds make guessing slower, the salt stops tables)

static void hexn(const u8 *b, int n, char *out) { static const char d[] = "0123456789abcdef"; for (int i = 0; i < n; i++) { out[2 * i] = d[b[i] >> 4]; out[2 * i + 1] = d[b[i] & 15]; } out[2 * n] = 0; }
static int unhex(char c) { return c >= '0' && c <= '9' ? c - '0' : (c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1); }

static void stretch(const char *pw, const u8 salt[8], u32 rounds, u8 out[32]) {
    sha256_t c; u8 h[32];
    sha256_init(&c); sha256_update(&c, salt, 8); sha256_update(&c, pw, (u32)k_strlen(pw)); sha256_final(&c, h);
    for (u32 i = 1; i < rounds; i++) { sha256_init(&c); sha256_update(&c, h, 32); sha256_update(&c, salt, 8); sha256_update(&c, pw, (u32)k_strlen(pw)); sha256_final(&c, h); }
    k_memcpy(out, h, 32);
}

void acct_make_hash(const char *pw, const u8 salt[8], u32 rounds, char out[USER_HASH_MAX]) {
    u8 h[32]; char dec[12], sh[17], hh[65];
    if (rounds < 1) rounds = 1;
    stretch(pw, salt, rounds, h);
    k_itoa(rounds, dec, 10); hexn(salt, 8, sh); hexn(h, 32, hh);
    k_strcpy(out, "$vs1$"); k_strcat(out, dec); k_strcat(out, "$"); k_strcat(out, sh); k_strcat(out, "$"); k_strcat(out, hh);
}

bool acct_hash_ok(const char *stored, const char *pw) {
    if (stored[0] == 0) return pw[0] == 0;
    if (stored[0] != '$' || k_strncmp(stored, "$vs1$", 5)) return false;           // "!" and anything unknown never match
    const char *p = stored + 5; u32 rounds = 0;
    while (*p >= '0' && *p <= '9') { rounds = rounds * 10 + (u32)(*p - '0'); p++; if (rounds > 1000000) return false; }
    if (*p++ != '$' || rounds == 0) return false;
    u8 salt[8];
    for (int i = 0; i < 8; i++) { int a = unhex(p[2 * i]), b = unhex(p[2 * i + 1]); if (a < 0 || b < 0) return false; salt[i] = (u8)(a * 16 + b); }
    p += 16;
    if (*p++ != '$') return false;
    u8 h[32]; stretch(pw, salt, rounds, h);
    u8 diff = 0;
    for (int i = 0; i < 32; i++) { int a = unhex(p[2 * i]), b = a < 0 ? -1 : unhex(p[2 * i + 1]); if (a < 0 || b < 0) return false; diff |= (u8)(h[i] ^ (a * 16 + b)); }   // no early exit on the digest
    return diff == 0 && p[64] == 0;
}

int acct_set_password(acct_db_t *db, const char *name, const char *pw, const u8 salt[8]) {
    int u = acct_find_user(db, name);
    if (u < 0) return -1;
    acct_make_hash(pw, salt, 2048, db->users[u].hash);
    return 0;
}
bool acct_check_password(const acct_db_t *db, const char *name, const char *pw) {
    int u = acct_find_user(db, name);
    return u >= 0 && acct_hash_ok(db->users[u].hash, pw);
}

// ---- text files

typedef struct { char *o; u32 cap, n; } wr_t;
static void w_s(wr_t *w, const char *s) { while (*s && w->n + 1 < w->cap) w->o[w->n++] = *s++; w->o[w->n] = 0; }
static void w_u(wr_t *w, u32 v) { char b[12]; k_itoa(v, b, 10); w_s(w, b); }

u32 acct_render_passwd(const acct_db_t *db, char *out, u32 cap) {
    wr_t w = { out, cap, 0 }; out[0] = 0;
    for (int i = 0; i < db->nusers; i++) { const user_t *u = &db->users[i]; w_s(&w, u->name); w_s(&w, ":x:"); w_u(&w, u->uid); w_s(&w, ":"); w_u(&w, u->gid); w_s(&w, ":"); w_s(&w, u->gecos); w_s(&w, ":"); w_s(&w, u->home); w_s(&w, ":"); w_s(&w, u->shell); w_s(&w, "\n"); }
    return w.n;
}
u32 acct_render_group(const acct_db_t *db, char *out, u32 cap) {
    wr_t w = { out, cap, 0 }; out[0] = 0;
    for (int i = 0; i < db->ngroups; i++) {
        const group_t *g = &db->groups[i];
        w_s(&w, g->name); w_s(&w, ":x:"); w_u(&w, g->gid); w_s(&w, ":");
        for (int m = 0; m < g->nmembers; m++) { int u = acct_find_uid(db, g->members[m]); if (u < 0) continue; if (m) w_s(&w, ","); w_s(&w, db->users[u].name); }
        w_s(&w, "\n");
    }
    return w.n;
}
u32 acct_render_shadow(const acct_db_t *db, char *out, u32 cap) {
    wr_t w = { out, cap, 0 }; out[0] = 0;
    for (int i = 0; i < db->nusers; i++) { w_s(&w, db->users[i].name); w_s(&w, ":"); w_s(&w, db->users[i].hash); w_s(&w, "\n"); }
    return w.n;
}

// splits one line at ':' into at most n fields; returns how many. `line` is modified
static int fields(char *line, char **f, int n) {
    int c = 0; f[c++] = line;
    for (char *p = line; *p && c < n; p++) if (*p == ':') { *p = 0; f[c++] = p + 1; }
    return c;
}
static u32 to_u(const char *s, bool *ok) { u32 v = 0; if (!*s) *ok = false; for (; *s; s++) { if (*s < '0' || *s > '9') { *ok = false; return 0; } v = v * 10 + (u32)(*s - '0'); } return v; }

// iterates the lines of text into a scratch buffer
static const char *next_line(const char *p, char *buf, size_t cap) {
    if (!*p) return NULL;
    size_t n = 0;
    while (*p && *p != '\n') { if (n + 1 < cap) buf[n++] = *p; p++; }
    buf[n] = 0;
    return *p == '\n' ? p + 1 : p;
}

int acct_parse(acct_db_t *db, const char *passwd, const char *group, const char *shadow) {
    acct_db_t t; k_memset(&t, 0, sizeof t);
    char line[200], *f[8];
    for (const char *p = group; (p = next_line(p, line, sizeof line)); ) {              // groups first: users refer to gids only by number, members by name later
        if (line[0] == '#' || !line[0]) continue;
        if (fields(line, f, 4) < 3) continue;
        bool ok = true; u32 gid = to_u(f[2], &ok);
        if (ok && acct_valid_name(f[0]) && t.ngroups < GROUPS_MAX) { acct_add_group(&t, f[0], gid); }
    }
    for (const char *p = passwd; (p = next_line(p, line, sizeof line)); ) {
        if (line[0] == '#' || !line[0]) continue;
        if (fields(line, f, 7) < 7) continue;
        bool ok = true; u32 uid = to_u(f[2], &ok), gid = to_u(f[3], &ok);
        if (ok) acct_add_user(&t, f[0], uid, gid, f[4], f[5], f[6]);
    }
    if (acct_find_uid(&t, UID_ROOT) < 0) return -1;
    for (const char *p = group; (p = next_line(p, line, sizeof line)); ) {
        if (line[0] == '#' || !line[0]) continue;
        if (fields(line, f, 4) < 4) continue;
        for (char *m = f[3]; *m; ) { char *e = m; while (*e && *e != ',') e++; char save = *e; *e = 0; if (*m) acct_add_member(&t, f[0], m); if (!save) break; m = e + 1; }
    }
    for (const char *p = shadow; (p = next_line(p, line, sizeof line)); ) {
        if (line[0] == '#' || !line[0]) continue;
        char *c = line; while (*c && *c != ':') c++;
        if (!*c) continue;
        *c = 0;
        int u = acct_find_user(&t, line);
        if (u >= 0 && k_strlen(c + 1) < USER_HASH_MAX) k_strcpy(t.users[u].hash, c + 1);
    }
    *db = t;
    return 0;
}

// ---- permissions

bool perm_allows(const acct_db_t *db, u32 fuid, u32 fgid, u32 mode, u32 uid, u32 want) {
    if (uid == UID_ROOT) return !(want & 1) || (mode & 0111) != 0;
    u32 bits = (uid == fuid) ? (mode >> 6) & 7 : (acct_in_group(db, uid, fgid) ? (mode >> 3) & 7 : mode & 7);
    return (bits & want) == want;
}

// ---- the running system

static acct_db_t g_db;
static int cur = 0;

acct_db_t *users_db(void) { return &g_db; }

void users_init(void) { acct_defaults(&g_db); cur = 0; users_load(); }

#ifndef HOST_TEST
int users_load(void) {
    static char pw[2048], gr[1024], sh[2048];
    if (storage_file_read("/etc/passwd", pw, sizeof pw - 1) <= 0) return 1;
    int a = storage_file_read("/etc/group", gr, sizeof gr - 1), b = storage_file_read("/etc/shadow", sh, sizeof sh - 1);
    pw[sizeof pw - 1] = 0; if (a < 0) gr[0] = 0; else gr[a] = 0; if (b < 0) sh[0] = 0; else sh[b] = 0;
    acct_db_t t;
    if (acct_parse(&t, pw, gr, sh) != 0) return 1;
    if (acct_find_group(&t, "wheel") < 0) acct_add_group(&t, "wheel", GID_WHEEL);
    g_db = t; cur = 0;
    return 0;
}
int users_save(void) {
    static char pw[2048], gr[1024], sh[2048];
    acct_render_passwd(&g_db, pw, sizeof pw); acct_render_group(&g_db, gr, sizeof gr); acct_render_shadow(&g_db, sh, sizeof sh);
    if (storage_file_write("/etc/passwd", pw) < 0 || storage_file_write("/etc/group", gr) < 0 || storage_file_write("/etc/shadow", sh) < 0) return -1;
    return 0;
}
void users_random_salt(u8 salt[8]) {
    u32 lo, hi; __asm__ volatile ("rdtsc" : "=a"(lo), "=d"(hi));
    rtc_time_t t; rtc_read(&t);
    sha256_t c; u8 h[32];
    sha256_init(&c); sha256_update(&c, &lo, 4); sha256_update(&c, &hi, 4); sha256_update(&c, &t, sizeof t); sha256_final(&c, h);
    k_memcpy(salt, h, 8);
}
#else
int users_load(void) { return 1; }
int users_save(void) { return 0; }
void users_random_salt(u8 salt[8]) { for (int i = 0; i < 8; i++) salt[i] = (u8)(i * 37 + 11); }
#endif

bool users_have_passwords(void) { for (int i = 0; i < g_db.nusers; i++) if (g_db.users[i].hash[0] == '$') return true; return false; }

int user_add(const char *name) {
    if (acct_find_user(&g_db, name) >= 0) return 0;
    return acct_add_user(&g_db, name, (u32)-1, GID_USERS, "", NULL, NULL) == 0 ? 1 : -1;
}
int user_switch(const char *name) {
    int i = acct_find_user(&g_db, name); if (i < 0) return -1;
    cur = i;
#ifndef HOST_TEST
    vfs_set_cred(g_db.users[i].uid, g_db.users[i].gid);
#endif
    return 1;
}
const char *user_current(void) { return g_db.users[cur].name; }
u32 user_current_uid(void) { return g_db.users[cur].uid; }
u32 user_current_gid(void) { return g_db.users[cur].gid; }
bool user_current_is_root(void) { return g_db.users[cur].uid == UID_ROOT; }
bool user_may(u32 fuid, u32 fgid, u32 mode, u32 want) { return perm_allows(&g_db, fuid, fgid, mode, g_db.users[cur].uid, want); }
void users_list(void (*printer)(const char *name, bool is_root, bool is_current)) { for (int i = 0; i < g_db.nusers; i++) printer(g_db.users[i].name, g_db.users[i].uid == 0, i == cur); }
