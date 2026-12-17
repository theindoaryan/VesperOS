// SPDX-License-Identifier: BSD-3-Clause
#include "aegis.h"
#include "string.h"

const char aegis_default_conf[] =
    "# /etc/aegis.conf: who may run what as another user. See aegis.conf(5).\n"
    "# The last rule that matches wins. Nothing matches: denied. root does not need aegis.\n"
    "\n"
    "allow :wheel persist        # administrators: password once, then no questions for 5 minutes\n";

static bool is_sp(char c) { return c == ' ' || c == '\t'; }

// splits `line` into words in place (no quoting: a rule is plain words). returns the count
static int words(char *line, char **w, int max) {
    int n = 0;
    for (char *p = line; *p; ) {
        while (is_sp(*p)) p++;
        if (!*p || *p == '#') { *p = 0; break; }
        if (n >= max) return max + 1;
        w[n++] = p;
        while (*p && !is_sp(*p)) p++;
        if (*p) *p++ = 0;
    }
    return n;
}

static void reject(aegis_conf_t *c, int line, const char *why) {
    if (c->errors++ == 0) { c->err_line = line; size_t n = k_strlen(why); if (n >= sizeof c->err_msg) n = sizeof c->err_msg - 1; k_memcpy(c->err_msg, why, n); c->err_msg[n] = 0; }
}

void aegis_parse(aegis_conf_t *c, const char *text) {
    k_memset(c, 0, sizeof *c);
    c->persist_min = 5;
    int lineno = 0;
    for (const char *p = text; *p; ) {
        char line[200]; size_t n = 0;
        while (*p && *p != '\n') { if (n + 1 < sizeof line) line[n++] = *p; p++; }
        line[n] = 0; if (*p == '\n') p++;
        lineno++;
        char *w[4 + 2 + 1 + 1 + AEGIS_MAX_ARGS + 2];
        int nw = words(line, w, (int)(sizeof w / sizeof *w) - 1);
        if (nw == 0) continue;
        if (nw > (int)(sizeof w / sizeof *w) - 1) { reject(c, lineno, "line too long"); continue; }
        if (k_streq(w[0], "timeout")) {
            u32 v = 0; bool ok = nw == 2 && w[1][0];
            for (const char *d = w[1]; ok && *d; d++) { if (*d < '0' || *d > '9') ok = false; else v = v * 10 + (u32)(*d - '0'); }
            if (!ok || v > 1440) reject(c, lineno, "timeout needs minutes (0-1440)"); else c->persist_min = v;
            continue;
        }
        bool allow = k_streq(w[0], "allow");
        if (!allow && !k_streq(w[0], "deny")) { reject(c, lineno, "a rule starts with allow or deny"); continue; }
        if (nw < 2) { reject(c, lineno, "who is missing"); continue; }
        if (c->n >= AEGIS_MAX_RULES) { reject(c, lineno, "too many rules"); continue; }
        aegis_rule_t r; k_memset(&r, 0, sizeof r);
        r.allow = allow; r.line = lineno;
        const char *who = w[1];
        if (k_streq(who, "*")) r.who_kind = '*';
        else if (who[0] == ':') { r.who_kind = 'g'; who++; }
        else r.who_kind = 'u';
        if (r.who_kind != '*') { if (!acct_valid_name(who)) { reject(c, lineno, "bad user or group name"); continue; } k_strcpy(r.who, who); }
        int i = 2; bool bad = false;
        for (; i < nw && !bad; i++) {
            if (k_streq(w[i], "nopass")) r.nopass = true;
            else if (k_streq(w[i], "persist")) r.persist = true;
            else if (k_streq(w[i], "as")) { if (i + 1 >= nw || !acct_valid_name(w[i + 1])) bad = true; else k_strcpy(r.as, w[++i]); }
            else if (k_streq(w[i], "run")) {
                if (i + 1 >= nw || k_strlen(w[i + 1]) >= sizeof r.cmd) { bad = true; break; }
                r.has_cmd = true; k_strcpy(r.cmd, w[++i]);
                for (i++; i < nw; i++) { if (r.nargs >= AEGIS_MAX_ARGS || k_strlen(w[i]) >= sizeof r.args[0]) { bad = true; break; } k_strcpy(r.args[r.nargs++], w[i]); }
                break;
            } else bad = true;
        }
        if (bad) { reject(c, lineno, "unknown word or missing value (allow WHO [nopass|persist] [as USER] [run CMD [ARGS]])"); continue; }
        if (r.nopass && r.persist) { reject(c, lineno, "nopass and persist together make no sense"); continue; }
        if (!allow && (r.nopass || r.persist)) { reject(c, lineno, "deny takes no nopass or persist"); continue; }
        c->r[c->n++] = r;
    }
}

// "reboot" stands for /bin/reboot, /sbin/reboot, /usr/bin/reboot or /usr/sbin/reboot, on either side. Two full paths must be identical,
// and a program of that name anywhere else (/tmp/reboot) is not the same program.
static const char *std_name(const char *p) {
    static const char *dirs[] = { "/bin/", "/sbin/", "/usr/bin/", "/usr/sbin/" };
    for (int d = 0; d < 4; d++) { size_t dl = k_strlen(dirs[d]); if (!k_strncmp(p, dirs[d], dl) && p[dl]) return p + dl; }
    return NULL;
}
static bool same_program(const char *rule, const char *typed) {
    if (k_streq(rule, typed)) return true;
    if (rule[0] != '/' && typed[0] == '/') { const char *n = std_name(typed); return n && k_streq(n, rule); }
    if (rule[0] == '/' && typed[0] != '/') { const char *n = std_name(rule); return n && k_streq(n, typed); }
    return false;
}

static bool cmd_matches(const aegis_rule_t *r, int argc, char **argv) {
    if (!r->has_cmd) return true;
    if (argc < 1 || !same_program(r->cmd, argv[0])) return false;
    if (r->nargs == 0) return true;                                           // no arguments listed: any arguments
    if (argc - 1 != r->nargs) return false;                                   // listed: exactly these
    for (int i = 0; i < r->nargs; i++) if (!k_streq(argv[i + 1], r->args[i])) return false;
    return true;
}

aegis_dec_t aegis_decide(const aegis_conf_t *c, const acct_db_t *db, u32 uid, const char *as_user, int argc, char **argv) {
    aegis_dec_t d; k_memset(&d, 0, sizeof d); d.rule = -1;
    const char *target = (as_user && *as_user) ? as_user : "root";
    int ui = acct_find_uid(db, uid);
    for (int i = 0; i < c->n; i++) {
        const aegis_rule_t *r = &c->r[i];
        bool who = r->who_kind == '*' || (r->who_kind == 'u' && ui >= 0 && k_streq(db->users[ui].name, r->who));
        if (!who && r->who_kind == 'g') { int g = acct_find_group(db, r->who); who = g >= 0 && acct_in_group(db, uid, db->groups[g].gid); }
        if (!who) continue;
        if (!k_streq(r->as[0] ? r->as : "root", target)) continue;
        if (!cmd_matches(r, argc, argv)) continue;
        d.allow = r->allow; d.nopass = r->nopass; d.persist = r->persist; d.rule = i;          // last match wins: keep looking
    }
    k_strcpy(d.as, target);
    if (!d.allow) { d.nopass = d.persist = false; }
    return d;
}

// ---- the command

static u32 auth_uid = (u32)-1;                 // whose password was typed
static u64 auth_until;                         // until when it is remembered (ms), 0 = nothing

static void say(const aegis_env_t *e, const char *a, const char *b) { e->say(a); if (b) e->say(b); e->say("\n"); }

int aegis_main(const aegis_env_t *e, int argc, char **argv) {
    static char text[2048];
    static aegis_conf_t conf;
    acct_db_t *db = users_db();
    const char *as = "";
    bool check_only = false, list = false, forget = false, noprompt = false;
    int i = 1;
    for (; i < argc && argv[i][0] == '-' && argv[i][1]; i++) {
        if (k_streq(argv[i], "--")) { i++; break; }
        if (k_streq(argv[i], "-u") && i + 1 < argc) as = argv[++i];
        else if (k_streq(argv[i], "-C")) check_only = true;
        else if (k_streq(argv[i], "-l")) list = true;
        else if (k_streq(argv[i], "-k")) forget = true;
        else if (k_streq(argv[i], "-n")) noprompt = true;
        else { say(e, "usage: aegis [-u user] [-n] command [args...]   |   aegis -l | -k | -C", NULL); return 1; }
    }
    int n = e->load_conf(text, sizeof text - 1);
    if (n < 0) { text[0] = 0; n = 0; }
    text[n] = 0;
    aegis_parse(&conf, text);
    if (forget) { auth_until = 0; auth_uid = (u32)-1; return 0; }
    if (check_only) {
        if (conf.errors) { char l[12]; k_itoa((u32)conf.err_line, l, 10); e->say("aegis: " AEGIS_CONF_PATH ":"); e->say(l); e->say(": "); say(e, conf.err_msg, NULL); return 1; }
        char l[12]; k_itoa((u32)conf.n, l, 10); e->say(l); say(e, " rule(s), no errors", NULL); return 0;
    }
    u32 uid = user_current_uid();
    if (list) {
        for (int r = 0; r < conf.n; r++) {
            const aegis_rule_t *x = &conf.r[r];
            bool who = x->who_kind == '*' || (x->who_kind == 'u' && k_streq(users_db()->users[acct_find_uid(db, uid) < 0 ? 0 : acct_find_uid(db, uid)].name, x->who)) ||
                       (x->who_kind == 'g' && acct_find_group(db, x->who) >= 0 && acct_in_group(db, uid, db->groups[acct_find_group(db, x->who)].gid));
            if (!who) continue;
            e->say(x->allow ? "allow " : "deny  "); e->say(x->has_cmd ? x->cmd : "(anything)"); e->say(x->as[0] ? "  as " : "  as root"); if (x->as[0]) e->say(x->as);
            e->say(x->nopass ? "  nopass" : (x->persist ? "  persist" : "")); e->say("\n");
        }
        return 0;
    }
    if (i >= argc) { say(e, "usage: aegis [-u user] [-n] command [args...]", NULL); return 1; }
    if (acct_find_user(db, *as ? as : "root") < 0) { say(e, "aegis: no such user: ", *as ? as : "root"); return 1; }
    int cargc = argc - i; char **cargv = argv + i;

    aegis_dec_t d = aegis_decide(&conf, db, uid, as, cargc, cargv);
    if (user_current_uid() == UID_ROOT && !(*as && !k_streq(as, "root"))) d.allow = true, d.nopass = true;     // root running as root: nothing to ask
    else if (user_current_uid() == UID_ROOT) d.allow = true, d.nopass = true;                                    // root may become anyone
    if (!d.allow) { say(e, "aegis: not permitted: ", cargv[0]); return 1; }

    if (!d.nopass) {
        u64 now = e->now_ms();
        bool cached = d.persist && auth_uid == uid && auth_until && now < auth_until;
        if (!cached) {
            if (noprompt) { say(e, "aegis: a password is required", NULL); return 1; }
            char pw[64]; int ok = 0;
            for (int t = 0; t < 3 && !ok; t++) {
                e->ask_password("aegis password: ", pw, sizeof pw);
                int ui = acct_find_uid(db, uid);
                ok = ui >= 0 && acct_hash_ok(db->users[ui].hash, pw);
                if (!ok) say(e, "Sorry, try again.", NULL);
            }
            k_memset(pw, 0, sizeof pw);
            if (!ok) { say(e, "aegis: authentication failed", NULL); return 1; }
            if (d.persist && conf.persist_min) { auth_uid = uid; auth_until = now + (u64)conf.persist_min * 60000u; }
        }
    }
    // run as the target user for the duration of the command, then back
    char saved[USER_NAME_MAX]; k_strcpy(saved, user_current());
    user_switch(d.as);
    int rc = e->run(cargc, cargv);
    user_switch(saved);
    return rc;
}
