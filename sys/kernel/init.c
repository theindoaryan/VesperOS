// SPDX-License-Identifier: BSD-3-Clause
#include "init.h"
#include "rcconf.h"
#include "rc_template.h"
#include "services.h"
#include "storage_mount.h"
#include "vga.h"
#include "string.h"

#define OLD_LIST   "/var/lib/agni/enabled.list"       // what releases before VesperOS 1 used: one name per line
#define ENABLED    "/var/lib/agni/enabled"            // now: one empty file per enabled service
#define SEEDED     "/var/lib/agni/seeded"             // services whose DefaultEnabled= has been applied once, so disabling sticks

static void path_of(char *out, size_t n, const char *name) { k_strcpy(out, ENABLED "/"); size_t l = k_strlen(out); size_t nl = k_strlen(name); if (l + nl + 1 > n) nl = n - l - 1; k_memcpy(out + l, name, nl); out[l + nl] = 0; }

// the name must be a plain file name: it becomes a path
static bool plain(const char *name) { if (!name[0] || k_strlen(name) > 31) return false; for (const char *p = name; *p; p++) if (*p == '/' || *p == ' ') return false; return name[0] != '.'; }

bool init_is_enabled(const char *name) { char p[80]; if (!plain(name)) return false; path_of(p, sizeof p, name); return storage_exists(p); }

static int save_list(const char *name, bool add) {
    char p[80];
    if (!plain(name)) return -1;
    path_of(p, sizeof p, name);
    if (add) return storage_touch(p) < 0 ? -1 : 0;
    return storage_remove(p) < 0 ? -1 : 0;
}

// a volume from before VesperOS 1 has the old one-file list: turn every name in it into a marker file, then remove the list
static void migrate_old_list(void) {
    static char buf[1024];
    int r = storage_file_read(OLD_LIST, buf, sizeof buf - 1);
    if (r < 0) return;
    buf[r] = 0;
    for (char *p = buf; *p; ) {
        char *e = p; while (*e && *e != '\n') e++;
        char save = *e; *e = 0;
        if (plain(p)) save_list(p, true);
        *e = save; p = *e ? e + 1 : e;
    }
    storage_remove(OLD_LIST);
}

// DefaultEnabled=true in a definition enables the service the first time it is seen; after that only enable and disable decide
bool init_seed_default(const char *name) {
    static char seen[512]; char need[40];
    int r = storage_file_read(SEEDED, seen, sizeof seen - 1);
    seen[r < 0 ? 0 : r] = 0;
    k_strcpy(need, name); k_strcat(need, "\n");
    for (char *p = seen; *p; ) { char *e = p; while (*e && *e != '\n') e++; if ((size_t)(e - p) == k_strlen(name) && !k_strncmp(p, name, k_strlen(name))) return false; p = *e ? e + 1 : e; }
    if (k_strlen(seen) + k_strlen(need) + 1 < sizeof seen) { k_strcat(seen, need); storage_file_write(SEEDED, seen); }
    save_list(name, true);
    return true;
}
void init_migrate(void) { migrate_old_list(); }

int init_enable(const char *name) {
    if (service_status(name) < 0) return INIT_UNKNOWN;
    bool was = init_is_enabled(name);
    int r = service_start(name);
    if (!was && save_list(name, true) != 0) return INIT_SAVE_FAILED;
    if (r == -2) return INIT_START_FAILED;
    return (was && r == 0) ? INIT_ALREADY : INIT_ENABLED;
}

int init_disable(const char *name) {
    if (service_status(name) < 0) return -1;
    bool was = init_is_enabled(name);
    service_stop(name);
    if (was) save_list(name, false);
    return was ? 1 : 0;
}

// ---- /etc/agni/rc.conf

static rc_conf_t conf;
static bool conf_present = false;
static char conf_text[4096];

static void put_dec(int v) { char t[12]; int n = 0; if (v < 0) v = 0; do { t[n++] = (char)('0' + v % 10); v /= 10; } while (v); while (n) vga_putc(t[--n]); }

static void conf_warn(int line, const char *msg) {
    vga_puts_col("agni: " AGNI_RC_PATH ":", VGA_LIGHT_RED, VGA_BLACK); put_dec(line); vga_puts_col(": ", VGA_LIGHT_RED, VGA_BLACK); vga_puts_col(msg, VGA_LIGHT_RED, VGA_BLACK); vga_putc('\n');
}

void init_config_load(void) {
    k_memset(&conf, 0, sizeof conf);
    conf_present = false;
    int r = storage_file_read(AGNI_RC_PATH, conf_text, sizeof conf_text);
    if (r < 0) return;                                    // no file: all defaults, that is fine
    conf_present = true;
    if (r >= (int)sizeof conf_text - 1) conf_warn(1, "file is longer than 4 KiB, only the start is read");
    rc_parse(&conf, conf_text, conf_warn);
    for (int i = 0; i < conf.n; i++) {                    // an enable setting must be a boolean
        const char *k = conf.e[i].key;
        size_t kl = k_strlen(k);
        bool is_enable = (kl > 12 && !k_strcmp(k + kl - 12, "_enable_init")) || (kl > 7 && !k_strcmp(k + kl - 7, "_enable"));
        if (is_enable && rc_bool(conf.e[i].val) < 0) { conf_warn(conf.e[i].line, "expected TRUE or FALSE, setting ignored"); conf.warnings++; }
    }
}

bool init_config_present(void) { return conf_present; }
int  init_config_count(void) { return conf_present ? conf.n : 0; }
int  init_config_warnings(void) { return conf.warnings; }

const char *init_conf_get(const char *key) {
    if (!conf_present) return NULL;
    const rc_entry_t *e = rc_find(&conf, key);
    return e ? e->val : NULL;
}

bool init_conf_bool(const char *key, bool dflt) {
    const char *v = init_conf_get(key);
    int b = v ? rc_bool(v) : -1;
    return b < 0 ? dflt : b == 1;
}

const char *init_conf_key(int i, int *line) {
    if (!conf_present || i < 0 || i >= conf.n) return NULL;
    if (line) *line = conf.e[i].line;
    return conf.e[i].key;
}

bool init_wanted(const char *name, bool dflt, init_src_t *src) {
    if (conf_present) {
        const rc_entry_t *e = rc_find_enable(&conf, name);
        int b = e ? rc_bool(e->val) : -1;
        if (b >= 0) { if (src) *src = INIT_SRC_RCCONF; return b == 1; }
    }
    if (init_is_enabled(name)) { if (src) *src = INIT_SRC_LIST; return true; }
    if (src) *src = INIT_SRC_DEFAULT;
    return dflt;
}

void init_config_check_names(bool (*known)(const char *name)) {
    int n = conf_present ? conf.n : 0;
    for (int i = 0; i < n; i++) {
        const char *k = conf.e[i].key;
        size_t kl = k_strlen(k);
        if (kl <= 12 || k_strcmp(k + kl - 12, "_enable_init")) continue;
        char name[RC_KEY_MAX];
        k_memcpy(name, k, kl - 12); name[kl - 12] = 0;
        if (known(name)) continue;
        char alt[RC_KEY_MAX];                             // names with a '-' are written with '_'
        k_strcpy(alt, name);
        for (size_t j = 0; alt[j]; j++) if (alt[j] == '_') alt[j] = '-';
        if (known(alt)) continue;
        vga_puts_col("agni: " AGNI_RC_PATH ":", VGA_LIGHT_RED, VGA_BLACK); put_dec(conf.e[i].line); vga_puts_col(": '", VGA_LIGHT_RED, VGA_BLACK); vga_puts_col(name, VGA_LIGHT_RED, VGA_BLACK); vga_puts_col("' is not a module, service or feature\n", VGA_LIGHT_RED, VGA_BLACK);
    }
}

// writes the file if it does not exist (1), or rewrites one that has no active setting at all, which is what the
// old commented-out template looked like (2; `hostname` is the name to write). A file with settings is left alone (0).
int init_config_create(const char *hostname) {
    static char cur[4096], out[AGNI_RC_MAX];
    int r = storage_file_read(AGNI_RC_PATH, cur, sizeof cur);
    int made = 1;
    if (r >= 0) {
        rc_conf_t c;
        rc_parse(&c, cur, NULL);
        if (c.n != 0) return 0;
        made = 2;
    }
    agni_rc_render(out, sizeof out, hostname);
    return storage_file_write(AGNI_RC_PATH, out) < 0 ? -1 : made;
}

// ---- starting services: /services/*.service decide what exists, /var/lib/agni/enabled/ and rc.conf what starts, svcdef_plan the order

#include "svcdef.h"
#include "agni_init.h"
extern u32 net_time_ms(void);
extern void shell_pump_input(void) __attribute__((weak));       // the kernel shell's poll of keyboard and network; absent in host tests

static svcdef_t defs[SVC_MAX];
static int ndefs;
static void collect(const char *name, void *arg) {
    (void)arg;
    size_t l = k_strlen(name);
    if (l <= 8 || k_strcmp(name + l - 8, ".service") || ndefs >= SVC_MAX) return;
    char file[40], path[80], err[96]; static char text[SVC_FILE_MAX + 2];
    if (l - 8 >= sizeof file) return;
    k_memcpy(file, name, l - 8); file[l - 8] = 0;
    k_strcpy(path, "/services/"); k_strcat(path, name);
    int n = storage_file_read(path, text, SVC_FILE_MAX + 1);
    if (n < 0) { agni_rc_step(path, 0, "cannot read"); return; }
    if (svcdef_parse(file, text, (u32)n, &defs[ndefs], err, sizeof err) != 0) { k_strcpy(path, "service "); k_strcat(path, name); agni_rc_step(path, 0, err); return; }
    ndefs++;
}

int init_service_defs(const svcdef_t **out) { *out = defs; return ndefs; }
// start one service and, first, whatever it Requires= (from /services). Same result codes as service_start
int init_start(const char *name) {
    int idx = -1;
    for (int i = 0; i < ndefs; i++) if (k_streq(defs[i].name, name)) idx = i;
    if (idx < 0) return service_start(name);                     // no definition: just the kernel service
    static bool want[SVC_MAX]; static int order[SVC_MAX]; static svc_skip_t skip[SVC_MAX];     // static: the kernel stack is small (include/stack.h)
    int nskip = 0;
    for (int i = 0; i < SVC_MAX; i++) want[i] = false;
    want[idx] = true;
    int n = svcdef_plan(defs, ndefs, want, order, skip, &nskip), result = -1;
    for (int k = 0; k < nskip; k++) if (skip[k].idx == idx) { vga_puts_col("agni: ", VGA_LIGHT_RED, VGA_BLACK); vga_puts_col(skip[k].why, VGA_LIGHT_RED, VGA_BLACK); vga_putc('\n'); return -2; }
    for (int k = 0; k < n; k++) { int r = service_start(defs[order[k]].name); if (order[k] == idx) result = r; else if (r == 1) { vga_puts("started "); vga_puts(defs[order[k]].name); vga_puts(" (required)\n"); } else if (r < 0) return -2; }
    return result;
}

void init_load_defs(void) { ndefs = 0; storage_list("/services", collect, NULL); }

void init_boot(void) {
    init_migrate();
    init_load_defs();
    static bool want[SVC_MAX]; static int order[SVC_MAX]; static svc_skip_t skip[SVC_MAX];
    int nskip = 0;
    for (int i = 0; i < ndefs; i++) {
        if (defs[i].default_enabled) init_seed_default(defs[i].name);
        init_src_t src;
        want[i] = init_wanted(defs[i].name, false, &src);
        if (src == INIT_SRC_RCCONF && !want[i]) {
            char m[80]; k_strcpy(m, "service "); k_strcat(m, defs[i].name); k_strcat(m, " is off ("); k_strcat(m, defs[i].name); k_strcat(m, "_enable_init=\"FALSE\" in rc.conf)");
            agni_boot_line(m, AGNI_INFO);
            if (service_status(defs[i].name) == 1) service_stop(defs[i].name);
        }
    }
    static int failed[SVC_MAX]; int nfailed = 0;
    int n = svcdef_plan(defs, ndefs, want, order, skip, &nskip);
    for (int k = 0; k < nskip; k++) { char m[64]; k_strcpy(m, "Starting "); k_strcat(m, defs[skip[k].idx].name); agni_rc_step(m, 0, skip[k].why); }
    for (int k = 0; k < n; k++) {
        const svcdef_t *d = &defs[order[k]];
        char m[64]; k_strcpy(m, "Starting "); k_strcat(m, d->name);
        int st = service_status(d->name);
        if (st < 0) { agni_rc_step(m, 0, "no program for it in this kernel yet (ExecStart is not run)"); continue; }
        if (st == 1) continue;
        int r = service_start(d->name);
        agni_rc_step(m, r >= 0, r < 0 ? "the start routine failed" : NULL);
        if (r < 0 && nfailed < SVC_MAX) failed[nfailed++] = order[k];
    }
    // a service that failed is tried again twice, a little later: a network manager often fails only because the link was not up yet
    for (int attempt = 1; attempt <= 2 && nfailed; attempt++) {
        u32 t0 = net_time_ms(); while (net_time_ms() - t0 < 800) { if (shell_pump_input) shell_pump_input(); }
        int still = 0;
        for (int f = 0; f < nfailed; f++) {
            const svcdef_t *d = &defs[failed[f]];
            char m[80]; k_strcpy(m, "Starting "); k_strcat(m, d->name); k_strcat(m, attempt == 1 ? " (second try)" : " (third try)");
            int r = service_start(d->name);
            agni_rc_step(m, r >= 0, r < 0 ? "still failing" : NULL);
            if (r < 0) failed[still++] = failed[f];
        }
        nfailed = still;
    }
    // registered in the kernel but without a definition in /services: the old rule, so nothing disappears on a volume made before /services existed
    for (int i = 0; i < services_count(); i++) {
        const char *name = services_name_at(i); bool has = false;
        for (int j = 0; j < ndefs; j++) if (k_streq(defs[j].name, name)) has = true;
        if (has) continue;
        init_src_t src; bool w = init_wanted(name, services_default_on(name), &src);
        if (w && service_status(name) != 1) { char m[64]; k_strcpy(m, "Starting "); k_strcat(m, name); int r = service_start(name); agni_rc_step(m, r >= 0, r < 0 ? "the start routine failed" : NULL); }
        else if (!w && src == INIT_SRC_RCCONF) {
            char m[80]; k_strcpy(m, "service "); k_strcat(m, name); k_strcat(m, " is off (rc.conf)"); agni_boot_line(m, AGNI_INFO);
            if (service_status(name) == 1) service_stop(name);
        }
    }
}
