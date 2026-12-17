// SPDX-License-Identifier: BSD-3-Clause
// host test: accounts, groups, password hashes, the passwd/group/shadow files, permission checks, the aegis policy and command
// build and run: make test-acct
#include <stdio.h>
#include <string.h>
#include "../kernel/users.h"
#include "../kernel/aegis.h"

static int n_pass, n_fail;
static void check(int ok, const char *w, int line) { if (ok) n_pass++; else { n_fail++; printf("  FAIL (line %d): %s\n", line, w); } }
#define CHECK(c) check((c), #c, __LINE__)

static const u8 SALT[8] = { 1, 2, 3, 4, 5, 6, 7, 8 }, SALT2[8] = { 9, 9, 9, 9, 9, 9, 9, 9 };

// ---- a scripted environment for aegis_main
static char out[2048]; static int asked; static const char *typed; static u64 clock_ms; static int ran; static char ran_as[24], ran_cmd[64];
static void say(const char *s) { strcat(out, s); }
static int ask(const char *p, char *o, int max) { (void)p; asked++; snprintf(o, (size_t)max, "%s", typed); return 0; }
static u64 now(void) { return clock_ms; }
static int run(int argc, char **argv) { ran++; strcpy(ran_as, user_current()); snprintf(ran_cmd, sizeof ran_cmd, "%s%s%s", argv[0], argc > 1 ? " " : "", argc > 1 ? argv[1] : ""); return 0; }
static const char *CONF;
static int load(char *b, int max) { snprintf(b, (size_t)max, "%s", CONF); return (int)strlen(CONF); }
static aegis_env_t env = { ask, now, run, load, say };
static int ae(const char *line) {
    char buf[200]; strcpy(buf, line); char *av[12]; int n = 0;
    for (char *t = strtok(buf, " "); t && n < 12; t = strtok(NULL, " ")) av[n++] = t;
    out[0] = 0; return aegis_main(&env, n, av);
}

int main(void) {
    printf("[names and the database]\n");
    acct_db_t db; acct_defaults(&db);
    CHECK(db.nusers == 1 && db.users[0].uid == 0 && acct_find_group(&db, "wheel") >= 0 && acct_find_gid(&db, GID_WHEEL) >= 0);
    CHECK(acct_valid_name("alice") && acct_valid_name("_svc-1") && !acct_valid_name("") && !acct_valid_name("Alice") && !acct_valid_name("1abc") && !acct_valid_name("a b") && !acct_valid_name("a:b") && !acct_valid_name("-x"));
    CHECK(acct_add_user(&db, "alice", (u32)-1, GID_USERS, "Alice A", NULL, NULL) == 0 && db.users[1].uid == 1000 && !strcmp(db.users[1].home, "/home/alice"));
    CHECK(acct_add_user(&db, "bob", (u32)-1, GID_USERS, "Bob", "/home/bob", "/bin/twsh") == 0 && db.users[2].uid == 1001);
    CHECK(acct_add_user(&db, "alice", (u32)-1, GID_USERS, "", NULL, NULL) == -2 && acct_add_user(&db, "Bad Name", (u32)-1, 0, "", NULL, NULL) == -1);
    CHECK(acct_add_user(&db, "evil", 0, 0, "", NULL, NULL) == -2);                  // a second uid 0 is refused
    CHECK(acct_add_member(&db, "wheel", "alice") == 0 && acct_add_member(&db, "wheel", "alice") == 0 && db.groups[acct_find_group(&db, "wheel")].nmembers == 1);
    CHECK(acct_add_member(&db, "nosuch", "alice") == -1 && acct_add_member(&db, "wheel", "nobody") == -1);
    CHECK(acct_in_group(&db, 1000, GID_WHEEL) && !acct_in_group(&db, 1001, GID_WHEEL) && acct_in_group(&db, 1001, GID_USERS) && acct_in_group(&db, 1000, GID_USERS));
    CHECK(acct_add_group(&db, "staff", (u32)-1) == 0 && db.groups[acct_find_group(&db, "staff")].gid == 200);

    printf("[passwords]\n");
    CHECK(acct_set_password(&db, "alice", "correct horse", SALT) == 0 && acct_set_password(&db, "root", "toor", SALT2) == 0 && acct_set_password(&db, "ghost", "x", SALT) == -1);
    CHECK(!strncmp(db.users[1].hash, "$vs1$2048$0102030405060708$", 26) && strlen(db.users[1].hash) < USER_HASH_MAX);
    CHECK(acct_check_password(&db, "alice", "correct horse") && !acct_check_password(&db, "alice", "correct horsf") && !acct_check_password(&db, "alice", "") && !acct_check_password(&db, "alice", "correct horse "));
    CHECK(acct_check_password(&db, "root", "toor") && !acct_check_password(&db, "root", "correct horse") && !acct_check_password(&db, "ghost", "x"));
    { char a[USER_HASH_MAX], b[USER_HASH_MAX]; acct_make_hash("same", SALT, 100, a); acct_make_hash("same", SALT2, 100, b); CHECK(strcmp(a, b) != 0); CHECK(acct_hash_ok(a, "same") && acct_hash_ok(b, "same")); }
    CHECK(acct_hash_ok("", "") && !acct_hash_ok("", "x") && !acct_hash_ok("!", "") && !acct_hash_ok("!", "!") && !acct_hash_ok("garbage", "garbage") && !acct_hash_ok("$vs1$0$00$00", "x"));
    { char h[USER_HASH_MAX]; acct_make_hash("pw", SALT, 5, h); h[strlen(h) - 1] ^= 1; CHECK(!acct_hash_ok(h, "pw")); }   // one flipped digest nibble

    printf("[passwd, group and shadow files]\n");
    static char pw[2048], gr[1024], sh[2048];
    acct_render_passwd(&db, pw, sizeof pw); acct_render_group(&db, gr, sizeof gr); acct_render_shadow(&db, sh, sizeof sh);
    CHECK(strstr(pw, "root:x:0:0:System Administrator:/root:/bin/twsh\n") && strstr(pw, "alice:x:1000:100:Alice A:/home/alice:/bin/twsh\n"));
    CHECK(strstr(gr, "wheel:x:10:alice\n") && strstr(gr, "users:x:100:\n") && strstr(gr, "staff:x:200:\n"));
    CHECK(strstr(sh, "alice:$vs1$") && strstr(sh, "bob:\n"));
    acct_db_t b2;
    CHECK(acct_parse(&b2, pw, gr, sh) == 0 && b2.nusers == 3 && b2.ngroups == 4);
    CHECK(acct_check_password(&b2, "alice", "correct horse") && acct_in_group(&b2, 1000, GID_WHEEL) && !strcmp(b2.users[2].shell, "/bin/twsh") && b2.users[1].gid == 100);
    CHECK(acct_parse(&b2, "alice:x:1000:100::/home/alice:/bin/twsh\n", "", "") < 0);       // no root: refused, never an empty system
    CHECK(acct_parse(&b2, "# comment\n\nroot:x:0:0::/root:/bin/twsh\nbroken line\nbob:x:xx:1::/h:/s\n", "", "") == 0 && b2.nusers == 1);   // broken lines are skipped
    CHECK(acct_remove_user(&db, "bob") == 0 && acct_find_user(&db, "bob") < 0 && acct_remove_user(&db, "root") == -2 && acct_remove_user(&db, "bob") == -1);
    CHECK(acct_remove_user(&db, "alice") == 0 && db.groups[acct_find_group(&db, "wheel")].nmembers == 0);   // leaves the groups too
    acct_add_user(&db, "alice", 1000, GID_USERS, "", NULL, NULL); acct_add_member(&db, "wheel", "alice"); acct_set_password(&db, "alice", "correct horse", SALT);

    printf("[permissions]\n");
    CHECK(perm_allows(&db, 1000, 100, 0644, 1000, 4) && perm_allows(&db, 1000, 100, 0644, 1000, 6) && !perm_allows(&db, 1000, 100, 0444, 1000, 2));   // owner
    CHECK(perm_allows(&db, 0, 100, 0664, 1000, 6) && !perm_allows(&db, 0, 10, 0664, 1001, 2) && perm_allows(&db, 0, 10, 0664, 1000, 2));               // group, via wheel for alice only
    CHECK(perm_allows(&db, 0, 0, 0604, 1001, 4) && !perm_allows(&db, 0, 0, 0600, 1001, 4) && !perm_allows(&db, 0, 0, 0644, 1001, 2));                 // others
    CHECK(perm_allows(&db, 1000, 100, 0000, 0, 6) && !perm_allows(&db, 1000, 100, 0600, 0, 1) && perm_allows(&db, 1000, 100, 0700, 0, 1));            // root: all but execute needs an x bit
    CHECK(!perm_allows(&db, 1000, 100, 0077, 1000, 4) && perm_allows(&db, 1000, 100, 0077, 1001, 4));        // the owner class applies even when it is the stricter one

    printf("[aegis.conf parsing]\n");
    aegis_conf_t c;
    aegis_parse(&c, aegis_default_conf);
    CHECK(c.n == 1 && c.errors == 0 && c.r[0].allow && c.r[0].who_kind == 'g' && !strcmp(c.r[0].who, "wheel") && c.r[0].persist && c.persist_min == 5);
    aegis_parse(&c, "# a comment\n\n  allow   :wheel   persist  # trailing\ntimeout 10\nallow alice nopass run reboot\nallow bob as www run /bin/restart-web now please\ndeny * run rm -rf\n");
    CHECK(c.n == 4 && c.errors == 0 && c.persist_min == 10);
    CHECK(c.r[1].nopass && c.r[1].has_cmd && !strcmp(c.r[1].cmd, "reboot") && c.r[1].nargs == 0);
    CHECK(!strcmp(c.r[2].as, "www") && c.r[2].nargs == 2 && !strcmp(c.r[2].args[1], "please") && c.r[3].who_kind == '*' && !c.r[3].allow);
    aegis_parse(&c, "allow alice\nallowed bob\nallow\nallow bob nopass persist\ndeny bob nopass\nallow bob as\nallow B@D\nallow carol run\nallow dave frobnicate\ntimeout abc\nallow ok\n");
    CHECK(c.n == 2 && c.errors == 9 && c.err_line == 2);                                   // bad lines are dropped, the first one is reported, good ones stay
    aegis_parse(&c, "");
    CHECK(c.n == 0 && c.errors == 0);

    printf("[aegis decisions]\n");
    acct_add_user(&db, "bob", (u32)-1, GID_USERS, "", NULL, NULL); acct_add_user(&db, "www", (u32)-1, GID_USERS, "", NULL, NULL); acct_add_user(&db, "mallory", (u32)-1, GID_USERS, "", NULL, NULL);
    acct_add_member(&db, "wheel", "mallory");
    aegis_parse(&c, "allow :wheel persist\nallow bob nopass run reboot\nallow bob as www run /bin/restart-web\nallow bob run /bin/ls -l\ndeny mallory\n");
    char *ls[] = { "ls", "-l" }, *ls2[] = { "ls", "-la" }, *rb[] = { "reboot" }, *rw[] = { "restart-web", "--now" }, *sh2[] = { "sh" };
    aegis_dec_t d;
    d = aegis_decide(&c, &db, 1000, "", 1, sh2);   CHECK(d.allow && d.persist && !d.nopass && !strcmp(d.as, "root"));          // alice in wheel: anything, password, persist
    d = aegis_decide(&c, &db, 1001, "", 1, rb);    CHECK(d.allow && d.nopass && d.rule == 1);                                    // bob: reboot with no password
    d = aegis_decide(&c, &db, 1001, "", 1, sh2);   CHECK(!d.allow && d.rule == -1);                                              // bob: nothing else (not in wheel)
    d = aegis_decide(&c, &db, 1001, "www", 2, rw); CHECK(d.allow && !strcmp(d.as, "www"));                                       // any arguments when none listed
    d = aegis_decide(&c, &db, 1001, "", 2, rw);    CHECK(!d.allow);                                                              // as root: that rule is for www
    d = aegis_decide(&c, &db, 1001, "", 2, ls);    CHECK(d.allow);                                                               // "/bin/ls -l" matched by the bare name ls
    d = aegis_decide(&c, &db, 1001, "", 2, ls2);   CHECK(!d.allow);                                                              // listed arguments must match exactly
    d = aegis_decide(&c, &db, 1003, "", 1, sh2);   CHECK(!d.allow && d.rule == 4);                                               // mallory is in wheel, but the later deny wins
    d = aegis_decide(&c, &db, 4242, "", 1, sh2);   CHECK(!d.allow);                                                              // unknown uid
    { char *ab[] = { "/bin/reboot" }; d = aegis_decide(&c, &db, 1001, "", 1, ab); CHECK(d.allow && d.nopass); }                  // typed with the full path
    { char *ab[] = { "/tmp/reboot" }; d = aegis_decide(&c, &db, 1001, "", 1, ab); CHECK(!d.allow); }
    aegis_parse(&c, "allow bob nopass run /sbin/reboot\n");
    { char *ab[] = { "/sbin/reboot" }, *bb[] = { "/bin/reboot" }, *cc[] = { "reboot" }; CHECK(aegis_decide(&c, &db, 1001, "", 1, ab).allow && !aegis_decide(&c, &db, 1001, "", 1, bb).allow && aegis_decide(&c, &db, 1001, "", 1, cc).allow); }   // two full paths must be identical
    aegis_parse(&c, "allow :wheel persist\nallow bob nopass run reboot\nallow bob as www run /bin/restart-web\nallow bob run /bin/ls -l\ndeny mallory\n");                              // a program with that name elsewhere is not it
    aegis_parse(&c, "allow * nopass\ndeny * run rm\n");
    { char *rm[] = { "rm" }; d = aegis_decide(&c, &db, 1001, "", 1, rm); CHECK(!d.allow); d = aegis_decide(&c, &db, 1001, "", 1, sh2); CHECK(d.allow && d.nopass); }   // the last match wins: the later "deny rm" beats the general allow

    printf("[the aegis command]\n");
    users_init();
    { acct_db_t *g = users_db(); *g = db; }
    user_switch("alice"); CONF = aegis_default_conf; clock_ms = 1000;
    typed = "wrong"; ran = 0; asked = 0;
    CHECK(ae("aegis sh") == 1 && ran == 0 && asked == 3 && strstr(out, "authentication failed"));                                // three tries, then no
    typed = "correct horse"; asked = 0;
    CHECK(ae("aegis whoami now") == 0 && ran == 1 && asked == 1 && !strcmp(ran_as, "root") && !strcmp(ran_cmd, "whoami now") && !strcmp(user_current(), "alice"));   // ran as root, back to alice
    asked = 0; clock_ms = 1000 + 4 * 60000;
    CHECK(ae("aegis whoami") == 0 && asked == 0 && ran == 2);                                                                    // inside the 5 minutes: no prompt
    clock_ms = 1000 + 6 * 60000;
    CHECK(ae("aegis whoami") == 0 && asked == 1);                                                                                // expired: asked again
    CHECK(ae("aegis -k") == 0); asked = 0; CHECK(ae("aegis whoami") == 0 && asked == 1);                                         // -k forgets
    CHECK(ae("aegis -n whoami") == 0);                                                                                          // still remembered here
    ae("aegis -k"); CHECK(ae("aegis -n whoami") == 1 && strstr(out, "password is required"));
    CHECK(ae("aegis -u bob whoami") == 1 && strstr(out, "not permitted"));                                                       // the rule is for root
    CHECK(ae("aegis -u nosuch whoami") == 1 && strstr(out, "no such user"));
    CHECK(ae("aegis") == 1 && strstr(out, "usage"));
    user_switch("bob"); typed = "x"; asked = 0; ran = 0;
    CHECK(ae("aegis sh") == 1 && ran == 0 && asked == 0 && strstr(out, "not permitted"));                                        // not in wheel: refused without even asking
    CONF = "allow bob nopass run reboot\n"; ran = 0;
    CHECK(ae("aegis reboot") == 0 && ran == 1 && asked == 0);                                                                    // nopass
    CHECK(ae("aegis reboot -f") == 0);                                                                                          // no args listed: any
    CHECK(ae("aegis halt") == 1);
    CONF = "";                                                                                                                   // an empty or missing file: nobody but root
    CHECK(ae("aegis reboot") == 1 && strstr(out, "not permitted"));
    CONF = "allow bob\nbogus line\n";
    CHECK(ae("aegis -C") == 1 && strstr(out, ":2:")); CONF = aegis_default_conf; CHECK(ae("aegis -C") == 0 && strstr(out, "1 rule(s)"));
    user_switch("root"); typed = ""; asked = 0; ran = 0; CONF = "";
    CHECK(ae("aegis whoami") == 0 && asked == 0 && ran == 1);                                                                    // root needs nothing
    user_switch("alice"); CONF = aegis_default_conf; ae("aegis -l"); CHECK(strstr(out, "allow (anything)  as root  persist") != NULL);

    printf("\n%d checks passed, %d failed\n", n_pass, n_fail);
    return n_fail ? 1 : 0;
}
