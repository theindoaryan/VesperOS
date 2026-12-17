// SPDX-License-Identifier: BSD-3-Clause
#ifndef VESPEROS_VPKG_CMD_H
#define VESPEROS_VPKG_CMD_H
#include "../include/types.h"
// vpkg v2 subcommands, returns true if handled, false falls through to the built-in package handling
bool vpkg2_command(int argc, char **argv);
#endif
