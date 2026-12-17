// SPDX-License-Identifier: BSD-3-Clause
#ifndef VESPEROS_KMOD_H
#define VESPEROS_KMOD_H
#include "../include/types.h"
// Loadable kernel modules (.ko), the way FreeBSD does it: the drivers that boot needs are compiled into vesperkrnl, and the same
// kind of driver can also be built as a relocatable ELF object in /lib/modules/aether/<name>.ko and loaded later (kldload, or a line
// in /etc/agni/modules.conf). The kernel links the object itself: places its sections, resolves its undefined symbols against the
// table of exported kernel functions (ksyms.c), applies the x86_64 relocations, and calls the module's init function. See kldload(8).
//
// A module is one C file, compiled with   -c -O1 -ffreestanding -fno-pic -mcmodel=small -mno-red-zone -mgeneral-regs-only
// and defines:
//     const char kmod_name[] = "hello";        const char kmod_desc[] = "what it is";      const int kmod_abi = KMOD_ABI;
//     int  kmod_init(void);   (0 = ok)         void kmod_exit(void);   (optional; without it the module cannot be unloaded)

#define KMOD_ABI        1
#define KMOD_MAX        16
#define KMOD_ARENA      (256 * 1024)         // memory for all loaded modules together
#define KMOD_FILE_MAX   (128 * 1024)         // largest .ko the loader reads
#define KMOD_DIR        "/lib/modules/aether"
#define KMOD_FIRMWARE_DIR "/lib/firmware"    // reserved for firmware blobs of hardware drivers; nothing reads it yet

typedef struct { const char *name; void *addr; } ksym_t;
extern const ksym_t ksyms[];                 // ksyms.c: what a module may call
extern const int    ksyms_count;

typedef struct {
    char name[32], desc[64];
    u64  base, size;                         // where in the arena
    void (*exit)(void);
    int  nsyms_resolved;
} kmod_info_t;

// load an object that is already in memory. 0 on success; on failure a negative code and a one line reason in err
int  kmod_load_image(const u8 *img, u32 len, char *err, size_t errsz);
// load KMOD_DIR/<name>.ko from the volume
int  kmod_load_name(const char *name, char *err, size_t errsz);
// unload by name: runs kmod_exit and gives the memory back if it is the most recently loaded one. 0 ok, <0 error
int  kmod_unload(const char *name, char *err, size_t errsz);
int  kmod_count(void);
const kmod_info_t *kmod_at(int i);
bool kmod_loaded(const char *name);
// the arena, for host tests that need to make it executable
void kmod_arena_range(void **base, size_t *len);
// storage access, supplied by the kernel (reads a file into buf, returns its size or < 0); host tests supply their own
extern int (*kmod_read_file)(const char *path, char *buf, int max);
#endif
