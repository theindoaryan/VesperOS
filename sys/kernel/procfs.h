// SPDX-License-Identifier: BSD-3-Clause
#ifndef VESPEROS_PROCFS_H
#define VESPEROS_PROCFS_H
#include "../include/types.h"
// /proc and /sys as virtual filesystems on the VFS: nothing is stored, every read asks the kernel. See proc(5).
// procfs_init() must run after vfs_init() and before the volume is mounted.
void procfs_init(void);

// what procfs needs from the rest of the kernel; the kernel fills it with the real thing, host tests with fakes
typedef struct {
    u64  (*uptime_ms)(void);
    u64  (*free_bytes)(void);
    u64  (*total_bytes)(void);
    u64  (*boot_epoch)(void);                                   // wall clock at boot, seconds since 1970 (0 = unknown)
    const char *(*cmdline)(void);
    void (*cpu_brand)(char out[49]);
    void (*cpu_vendor)(char out[13]);
    int  (*root_is_persistent)(void);
    // processes: slot 0..n-1 of the task table, returns 0 when the slot is free
    int  (*task_at)(int slot, int *pid, int *ppid, char *state, char name[16], u32 *uid, u32 *gid, u64 *pages, char cwd[128]);
    int  (*cur_pid)(void);                                      // process id of the running task, 0 = the kernel's own shell
    int  nslots;
} procfs_ops_t;
void procfs_set_ops(const procfs_ops_t *ops);
void procfs_attach_kernel(void);        // kernel only (procfs_glue.c): hooks the real task table, memory manager and clock up and calls procfs_init()
#endif
