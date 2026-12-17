// SPDX-License-Identifier: BSD-3-Clause
// processes: struct task, the open-file table, pipes, the scheduler (cooperative: a task runs until it blocks, exits or returns from a syscall)
#ifndef VESPEROS_TASK_H
#define VESPEROS_TASK_H
#include "../include/types.h"
#include "vm.h"
#include "vfs.h"
#include "../arch/x86_64/traps.h"

#define TASK_MAX   32
#define FD_MAX     32
#include "../include/stack.h"
#define KSTACK_SZ  KSTACK_BYTES

typedef enum { T_FREE, T_RUN, T_SLEEP, T_ZOMBIE } tstate_t;
enum { OF_NONE, OF_FILE, OF_DIR, OF_PIPE_R, OF_PIPE_W, OF_TTY, OF_NULL, OF_SOCK };
typedef struct pipe pipe_t;
typedef struct { int kind, refs; vfs_node_t *node; u64 off; u32 cookie; int flags; pipe_t *pipe; int vt; int sock; } ofile_t;       // sock: TCP handle of an OF_SOCK, -1 until connected

typedef struct task {
    int pid, ppid; tstate_t state; int wstatus;          // wstatus: what wait4 reports (exit code << 8, or the signal number)
    vm_space_t space;                                    // its own 4-level page tables (CR3 = space.pml4)
    u64 ksp, ktop;                                       // saved kernel stack pointer while switched out / the top of its kernel stack
    ofile_t *fd[FD_MAX];                                 // per-process descriptor table
    char cwd[128];
    u64 brk_start, brk, mmap_next, fs_base;
    int vt;                                              // controlling terminal 0..NVT-1
    const void *chan; u64 wake_ms;                       // what a sleeping task waits for
    bool killed; int kill_sig;
    trap_frame_t *tf;                                    // the frame of the syscall/exception being served
    char name[16];
    u32 uid, gid;
    u8 fx[512] __attribute__((aligned(16)));             // FPU/SSE state while switched out
} task_t;

task_t *task_cur(void);
bool unix_boot_wanted(void);        // /sbin/init present on the root volume (after unpacking base.tar) and not a legacy/installer boot
void unix_start(void);              // runs /sbin/init as PID 1 and never returns; returns only when it cannot start
void schedule(void);
void sleep_on(const void *chan);
void wakeup(const void *chan);
long do_fork(void);
long do_execve(const char *path, const char *const *argv, const char *const *envp);
void do_exit(int code) __attribute__((noreturn));
void do_exit_sig(int sig) __attribute__((noreturn));
long do_wait4(int pid, int *ustatus, int options);
int  task_kill(int pid, int sig);
void unix_trap(trap_frame_t *f);

ofile_t *of_new(int kind);
void of_ref(ofile_t *f);
void of_unref(ofile_t *f);
long of_read(ofile_t *f, u8 *buf, u32 n);
long of_write(ofile_t *f, const u8 *buf, u32 n);
int  pipe_create(ofile_t **r, ofile_t **w);
int  fd_install(task_t *t, ofile_t *f, int min);
#endif
