// SPDX-License-Identifier: BSD-3-Clause
// Agni, the init system
// stage 1 is the kernel's side: console, PCI, storage drivers, mount / (everything needed to read a file)
// then the kernel runs the init program. init=<path> on the kernel command line picks it, the default is /sbin/init
// /sbin/init is the program that reads /etc/agni/rc.conf, starts what is wanted, shows the banner and starts the shell
#ifndef VESPEROS_AGNI_INIT_H
#define VESPEROS_AGNI_INIT_H
#include "../include/types.h"

void agni_boot(void) __attribute__((noreturn));          // kernel_main calls this
void agni_init_main(int argc, char **argv);              // the /sbin/init program

const char *agni_hostname(void);                         // /etc/agni/rc.conf hostname="...", else the built-in one
// Boot output. Colours: white is plain information, green is something that loaded or worked, red is something that failed.
void snapboot_glue_run(void);        // vesper.snapshot= / vesper.snapshots on the kernel command line: restore a snapshot (kernel/snapboot_glue.c)
void kld_boot(void);                 // modules.conf: start/load what it lists
void kld_command(int argc, char **argv);   // kldload, kldunload, kldstat
void agni_stack_check(void);          // halts with a message if a kernel stack overflowed
#define AGNI_FAIL 0
#define AGNI_OK   1
#define AGNI_INFO 2
void agni_boot_line(const char *msg, int status);        // one line in the colour of its status; green and white lines are hidden when verbose_boot is off, red never is
void agni_rc_step(const char *what, int ok, const char *detail);   // FreeBSD rc style: "Starting hespernetd: done" (done green) or ": FAILED (detail)" (red). Always shown

// switches `agni list` shows next to modules and services
typedef struct { const char *name; const char *desc; bool enabled; } agni_feature_t;
int              agni_feature_count(void);
agni_feature_t *agni_feature_at(int i);
agni_feature_t *agni_feature_find(const char *name);

void agni_conf_command(int argc, char **argv);           // `agni conf [create]`

#endif
