// SPDX-License-Identifier: BSD-3-Clause
#ifndef VESPEROS_TWSH_H
#define VESPEROS_TWSH_H
#include "vfs.h"

// the console shell, started by /sbin/init once everything is up, never returns
void shell_main(void) __attribute__((noreturn));

// shell cwd, so apps like se can create files where the user is
vfs_node_t *agni_cwd(void);
void shell_set_cwd(vfs_node_t *dir);
void shell_register_commands(void);   // makes the built-in commands visible as programs in /bin, /sbin, /usr/bin and /usr/sbin

// services the keyboard, USB, network and TCP timers: call it in every loop that waits
void shell_pump_input(void);

// reads one line from the keyboard
int agni_readsecret(char *buf, int max);      // like agni_readline, nothing echoed (passwords)
int agni_readline(char *buf, int max);

#endif
