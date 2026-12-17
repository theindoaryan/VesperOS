// SPDX-License-Identifier: BSD-3-Clause
#ifndef VESPEROS_INIT_H
#define VESPEROS_INIT_H
#include "svcdef.h"
#include "../include/types.h"

// what /sbin/init starts at boot, in this order of priority:
//   1. /etc/agni/rc.conf   <name>_enable_init="TRUE" or "FALSE", optional, wins over everything
//   2. /var/lib/agni/enabled/      one file per service turned on with `agni enable <svc>`
//   3. the built-in default of each module, service and feature
// without the config file nothing changes: step 1 simply has nothing to say

typedef enum { INIT_SRC_DEFAULT, INIT_SRC_LIST, INIT_SRC_RCCONF } init_src_t;

void init_config_load(void);                  // read /etc/agni/rc.conf (call once the root volume is mounted)
bool init_config_present(void);
int  init_config_count(void);                 // settings found
int  init_config_warnings(void);
const char *init_conf_get(const char *key);   // raw value from the file, NULL if not set there
bool init_conf_bool(const char *key, bool dflt);
const char *init_conf_key(int i, int *line);  // i-th setting of the file, for `agni conf`

// should a module, service or feature start at boot, and which of the three layers decided
bool init_wanted(const char *name, bool dflt, init_src_t *src);

// warns about <name>_enable_init settings for things that do not exist (a typo would otherwise be silent)
void init_config_check_names(bool (*known)(const char *name));

void init_boot(void);                         // start the registered services, call once they are registered and / is mounted
bool init_is_enabled(const char *name);       // there is a file for it in /var/lib/agni/enabled/
bool init_seed_default(const char *name);     // first sight of a service with DefaultEnabled=true: enable it once. true if it was enabled just now
void init_migrate(void);
int  init_start(const char *name);            // service_start, but starts what the definition Requires= first
int  init_service_defs(const svcdef_t **out);   // the definitions read from /services at boot                      // turns an old /var/lib/agni/enabled.list into marker files

// `agni enable <svc>` starts it now and records it, `agni disable <svc>` stops it and removes the record
#define INIT_ENABLED       1                  // started now and enabled at boot
#define INIT_ALREADY       0                  // was already enabled and running
#define INIT_UNKNOWN      (-1)                // no such service
#define INIT_START_FAILED (-2)                // recorded for boot, but the service did not start now
#define INIT_SAVE_FAILED  (-3)                // started, but could not be recorded (volume full / I/O error)
int  init_enable(const char *name);
int  init_disable(const char *name);          // 1 stopped+removed, 0 was not enabled, -1 unknown

int  init_config_create(const char *hostname);                // write the settings file if missing (1) or if it has no active setting (2); 0 = has settings, left alone; <0 error
#endif
