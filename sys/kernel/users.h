// SPDX-License-Identifier: BSD-3-Clause
#ifndef VESPEROS_USERS_H
#define VESPEROS_USERS_H
#include "../include/types.h"

// accounts: users, groups, salted password hashes and Unix permission checks.
// stored as /etc/passwd, /etc/group, /etc/shadow on the root volume (text, one record per line, ':' separated like every Unix):
//   passwd  name:x:uid:gid:full name:home:shell
//   group   name:x:gid:member,member
//   shadow  name:hash          hash = $vs1$<rounds>$<salt hex>$<sha256 hex>,  "!" = locked,  empty = no password
// there are no processes yet, so "the current user" is the shell's: files are checked against it (kernel/twsh.c) and
// aegis (kernel/aegis.c) is how a normal user runs one command as root. Real enforcement for programs comes with ring 3.

#define USERS_MAX      16
#define GROUPS_MAX     16
#define USER_NAME_MAX  24
#define USER_HASH_MAX  112
#define GROUP_MEMBERS  USERS_MAX
#define UID_ROOT       0
#define GID_ROOT       0
#define GID_WHEEL      10        // administrators: may use aegis (see /etc/aegis.conf)
#define GID_USERS      100       // ordinary users
#define UID_FIRST      1000

typedef struct {
    char name[USER_NAME_MAX], gecos[32], home[40], shell[24];
    u32  uid, gid;
    char hash[USER_HASH_MAX];
} user_t;

typedef struct {
    char name[USER_NAME_MAX];
    u32  gid;
    u32  members[GROUP_MEMBERS]; int nmembers;      // uids
} group_t;

typedef struct acct_db {
    user_t  users[USERS_MAX];   int nusers;
    group_t groups[GROUPS_MAX]; int ngroups;
} acct_db_t;

// ---- the database (pure functions on a db: host tests and the installer use scratch ones)
void acct_defaults(acct_db_t *db);                     // root (uid 0) and the groups root, wheel, users
int  acct_find_user(const acct_db_t *db, const char *name);        // index or -1
int  acct_find_uid(const acct_db_t *db, u32 uid);
int  acct_find_group(const acct_db_t *db, const char *name);
int  acct_find_gid(const acct_db_t *db, u32 gid);
bool acct_valid_name(const char *name);                // lowercase letters, digits, '_' and '-', starts with a letter or '_', 1..23 chars
// 0 added, <0: -1 bad name, -2 exists, -3 table full. uid = (u32)-1 picks the next free one from 1000. A private group of the same name is not made: gid is `gid`
int  acct_add_user(acct_db_t *db, const char *name, u32 uid, u32 gid, const char *gecos, const char *home, const char *shell);
int  acct_add_group(acct_db_t *db, const char *name, u32 gid);     // 0, -1 bad name, -2 exists, -3 full
int  acct_add_member(acct_db_t *db, const char *group, const char *user);   // 0, -1 no such group/user, -3 full
bool acct_in_group(const acct_db_t *db, u32 uid, u32 gid);          // primary group or listed member
int  acct_remove_user(acct_db_t *db, const char *name);             // 0, -1 no such user, -2 root cannot be removed
// passwords
void acct_make_hash(const char *password, const u8 salt[8], u32 rounds, char out[USER_HASH_MAX]);
bool acct_hash_ok(const char *stored, const char *password);       // "" accepts the empty password only, "!" nothing
int  acct_set_password(acct_db_t *db, const char *name, const char *password, const u8 salt[8]);   // 0 or -1
bool acct_check_password(const acct_db_t *db, const char *name, const char *password);
// text files
u32  acct_render_passwd(const acct_db_t *db, char *out, u32 outsz);
u32  acct_render_group(const acct_db_t *db, char *out, u32 outsz);
u32  acct_render_shadow(const acct_db_t *db, char *out, u32 outsz);
int  acct_parse(acct_db_t *db, const char *passwd, const char *group, const char *shadow);   // replaces the db; 0 ok, <0 broken passwd (no root)

// ---- Unix permission check: want = 4 read, 2 write, 1 execute (or'ed). root may read and write anything, execute needs an x bit somewhere
bool perm_allows(const acct_db_t *db, u32 file_uid, u32 file_gid, u32 mode, u32 uid, u32 want);

// ---- the running system: one global db, one "current user" (the shell's session)
void users_init(void);                                  // defaults, then /etc files if the volume has them
int  users_load(void);                                  // 0 read from the volume, 1 no files there (kept the defaults)
int  users_save(void);                                  // writes the three files; 0 or <0
acct_db_t *users_db(void);
bool users_have_passwords(void);                        // some account has a real password: the console asks for a login
int  user_add(const char *name);                        // compat: 1 added (no password, group users), 0 exists, -1 full/bad name
int  user_switch(const char *name);                     // 1 switched, -1 no such user. No password check: login/su/aegis do that first
const char *user_current(void);
u32  user_current_uid(void);
u32  user_current_gid(void);
bool user_current_is_root(void);
bool user_may(u32 file_uid, u32 file_gid, u32 mode, u32 want);      // the current user against a file
void users_list(void (*printer)(const char *name, bool is_root, bool is_current));
void users_random_salt(u8 salt[8]);                     // from the TSC and the RTC (not a CSPRNG, enough for a salt)

#endif
