// SPDX-License-Identifier: BSD-3-Clause
// parser for /etc/agni/rc.conf, FreeBSD rc.conf style
//   name="value"        # comment
// - several assignments may share a line, quotes are optional, "..." takes \" and \\, '...' takes nothing
// - no $variables, no shell code: it is a list of settings, nothing runs
// - the last assignment of a name wins
// - booleans are TRUE/FALSE, YES/NO, ON/OFF or 1/0 in any case
#ifndef VESPEROS_RCCONF_H
#define VESPEROS_RCCONF_H
#include "../include/types.h"

#define RC_KEY_MAX 48
#define RC_VAL_MAX 64
#define RC_MAX     64

typedef struct { char key[RC_KEY_MAX]; char val[RC_VAL_MAX]; u16 line; } rc_entry_t;
typedef struct { rc_entry_t e[RC_MAX]; int n; int warnings; } rc_conf_t;

typedef void (*rc_warn_t)(int line, const char *msg);

// bad lines are reported through warn() (may be NULL) and skipped, the rest still loads
void rc_parse(rc_conf_t *c, const char *text, rc_warn_t warn);
const rc_entry_t *rc_find(const rc_conf_t *c, const char *key);

// 1 true, 0 false, -1 not a boolean
int rc_bool(const char *v);

// the setting that switches a module, service or feature: <name>_enable_init, or <name>_enable as a FreeBSD-style alias
// a '-' in the name is written '_' (sh variable names cannot hold a '-')
const rc_entry_t *rc_find_enable(const rc_conf_t *c, const char *name);

#endif
