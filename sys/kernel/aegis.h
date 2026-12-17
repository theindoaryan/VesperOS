// SPDX-License-Identifier: BSD-3-Clause
#ifndef VESPEROS_AEGIS_H
#define VESPEROS_AEGIS_H
#include "../include/types.h"
#include "users.h"

// aegis: run one command as another user (root by default), like sudo and doas, with a short policy file.
//
//   /etc/aegis.conf, one rule per line, the LAST rule that matches decides, nothing matching = denied:
//
//       allow :wheel persist                      # members of group wheel, password once per 5 minutes
//       allow alice nopass run reboot             # alice may reboot without a password
//       allow bob as www run /bin/restart-web     # bob may run that one command as user www
//       deny  mallory                             # mallory may never
//
//   rule   = allow|deny  WHO  [nopass|persist]  [as USER]  [run COMMAND [ARGS...]]
//   WHO    = a user name, :group, or * (everybody)
//   other lines: "timeout N" minutes for persist (default 5), "# comment", blank
//
// a rule with a syntax error is ignored (so it can only ever remove permissions) and reported by `aegis -C`.

#define AEGIS_CONF_PATH "/etc/aegis.conf"
#define AEGIS_MAX_RULES 48
#define AEGIS_MAX_ARGS  6

typedef struct {
    bool allow, nopass, persist;
    char who_kind;                          // 'u' user, 'g' group, '*' everybody
    char who[USER_NAME_MAX];
    char as[USER_NAME_MAX];                 // target user, "" = root
    bool has_cmd;
    char cmd[64];
    int  nargs; char args[AEGIS_MAX_ARGS][32];
    int  line;
} aegis_rule_t;

typedef struct {
    aegis_rule_t r[AEGIS_MAX_RULES]; int n;
    u32 persist_min;
    int errors, err_line; char err_msg[72];  // how many lines were rejected, the first one and why
} aegis_conf_t;

typedef struct { bool allow, nopass, persist; int rule; char as[USER_NAME_MAX]; } aegis_dec_t;

void aegis_parse(aegis_conf_t *c, const char *text);
// `as_user` NULL or "" = root. argv[0] is the command as typed (a bare name also matches /bin, /sbin, /usr/bin, /usr/sbin)
aegis_dec_t aegis_decide(const aegis_conf_t *c, const acct_db_t *db, u32 uid, const char *as_user, int argc, char **argv);

// the default file the installer writes: administrators (group wheel) may run anything after typing their password
extern const char aegis_default_conf[];

// ---- the shell side (kernel/twsh.c): returns 0 and runs `run(argc, argv)` as the target user if allowed
// authentication state: a password prompt callback, and a clock
typedef struct {
    int  (*ask_password)(const char *prompt, char *out, int max);
    u64  (*now_ms)(void);
    int  (*run)(int argc, char **argv);
    int  (*load_conf)(char *buf, int max);              // reads /etc/aegis.conf, bytes or <0
    void (*say)(const char *s);
} aegis_env_t;
int  aegis_main(const aegis_env_t *env, int argc, char **argv);    // the `aegis` command: 0 ok, 1 refused/failed, 126/127 like a shell

#endif
