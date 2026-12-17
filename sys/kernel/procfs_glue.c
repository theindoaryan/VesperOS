// SPDX-License-Identifier: BSD-3-Clause
// connects procfs.c to the running kernel (kept apart so procfs.c builds in host tests)
#include "procfs.h"
#include "task.h"
#include "pmm.h"
#include "cpuid.h"
#include "multiboot2.h"
#include "storage_mount.h"
#include "string.h"
#include "../drivers/hwio.h"

extern mb2_info_t g_mb2;
int task_info(int slot, int *pid, int *ppid, char *state, char name[16], u32 *uid, u32 *gid, u64 *pages, char cwd[128]);
int task_cur_pid(void);

static u64 boot_epoch;
static u64 k_uptime(void)  { return net_time_ms(); }
static u64 k_free(void)    { return pmm_free_frames() * PMM_PAGE; }
static u64 k_total(void)   { return pmm_total_frames() * PMM_PAGE; }
static u64 k_boot(void)    { return boot_epoch; }
static const char *k_cmd(void) { return g_mb2.cmdline; }
static int k_persist(void) { return storage_mfs_persistent(); }

void procfs_attach_kernel(void) {
    static const procfs_ops_t o = { k_uptime, k_free, k_total, k_boot, k_cmd, cpuid_brand, cpuid_vendor, k_persist, task_info, task_cur_pid, TASK_MAX };
    boot_epoch = storage_clock();
    procfs_set_ops(&o);
    procfs_init();
}
