// SPDX-License-Identifier: BSD-3-Clause
#ifndef VESPEROS_MODCONF_H
#define VESPEROS_MODCONF_H
#include "../include/types.h"
// /etc/agni/modules.conf: [Modules] then one `name=true` or `name=false` per line, # starts a comment. Pure parser, see modules.conf(5).
#define MODCONF_MAX 32
typedef struct { char name[32]; bool on; int line; } modconf_entry_t;
typedef struct { modconf_entry_t e[MODCONF_MAX]; int n; int bad; char first_error[80]; } modconf_t;
void modconf_parse(const char *text, u32 len, modconf_t *out);   // never fails: bad lines are counted in out->bad, the first one described
#endif
