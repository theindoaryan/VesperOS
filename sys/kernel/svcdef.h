// SPDX-License-Identifier: BSD-3-Clause
#ifndef VESPEROS_SVCDEF_H
#define VESPEROS_SVCDEF_H
#include "../include/types.h"
// Agni service definitions: the text of /services/<name>.service, parsed safely, and the start order worked out from their
// dependencies. Pure functions, no kernel calls, so they are tested on the host. Format: agni.service(5).

#define SVC_NAME_MAX   31
#define SVC_DEPS_MAX    6
#define SVC_FILE_MAX 2048          // larger files are refused
#define SVC_MAX        32

typedef struct svcdef {
    char name[SVC_NAME_MAX + 1];
    char desc[64];
    char exec[96];
    char requires[SVC_DEPS_MAX][SVC_NAME_MAX + 1]; int nrequires;
    char after[SVC_DEPS_MAX][SVC_NAME_MAX + 1];    int nafter;
    bool default_enabled;
} svcdef_t;

// a service name: 1..31 characters of a-z 0-9 _ - . (no slash, no leading dot)
bool svcdef_name_ok(const char *n);
// parses one definition. `file` is the file name without ".service" and must equal Name=. Returns 0, or -1 with a one line reason in err
int  svcdef_parse(const char *file, const char *text, u32 len, svcdef_t *out, char *err, size_t errsz);

// Which services to start and in which order. want[i] = definition i is enabled (or was asked for). Every Requires= of a wanted service is
// pulled in too; After= only orders. Fills order[] with indexes into defs, dependencies first, returns how many.
// A service whose requirement is missing, or that is part of a cycle, is left out and listed in skipped[] with a reason in why[].
typedef struct { int idx; char why[80]; } svc_skip_t;
int  svcdef_plan(const svcdef_t *defs, int n, const bool *want, int *order, svc_skip_t *skipped, int *nskipped);
#endif
