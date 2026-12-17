// SPDX-License-Identifier: BSD-3-Clause
// Kernel stack sizes. Processes get 16 KiB (what Linux uses on x86_64). The boot thread runs the shell, the installer and the volume
// mount, whose frames add up to far more than 16 KiB, so it keeps 64 KiB for now. 4 KiB is the goal, see kernel(7): it needs every
// function with a big buffer on its stack to move that buffer elsewhere first. `make stackcheck` lists the ones that are left.
#ifndef VESPEROS_STACK_H
#define VESPEROS_STACK_H
#define KSTACK_BYTES   16384                       /* every process's kernel stack */
#define BOOT_STACK_BYTES 65536                     /* the boot thread (shell, installer, volume mount): mfs_mount alone needs ~31 KB, so it keeps 64 KiB until stackcheck is clean */
#define KSTACK_CANARY  0x5645535045524B53ull       /* "VESPERKS" */
#define KSTACK_FRAME_BUDGET 512                    /* bytes: the largest frame allowed once the stack is 4 KiB */
#endif
