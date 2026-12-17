// SPDX-License-Identifier: BSD-3-Clause
#ifndef VESPEROS_SERVICES_H
#define VESPEROS_SERVICES_H
#include "../include/types.h"

// openrc-style service system with start/stop hooks, enable/disable at runtime

typedef enum { RUNLEVEL_BOOT, RUNLEVEL_INTERACTIVE } runlevel_t;

typedef struct {
    char name[32];
    char desc[64];
    int (*start)(void);  // returns 0 on success
    void (*stop)(void);
    bool started;
    bool auto_start; // start inside services_register()
    bool default_on; // start at boot unless /etc/agni/rc.conf says otherwise
} service_t;

void services_init(void);
int  service_start(const char *name);
int  service_stop(const char *name);
int  service_status(const char *name);
void services_list(void (*printer)(const char *name, const char *desc, bool started));
void services_register(const char *name, const char *desc, int (*start)(void), void (*stop)(void), bool auto_start);

// init decides at boot what starts, so a service is registered stopped and marked on or off by default
void        services_set_default_on(const char *name, bool on);
bool        services_default_on(const char *name);
int         services_count(void);
const char *services_name_at(int i);

#endif
