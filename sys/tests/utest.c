// SPDX-License-Identifier: BSD-3-Clause
// host test of the user-space foundation: physical memory manager, user page tables, the ELF loader (on the real hello program),
// the process start layout (argc/argv/envp/auxv) and the Linux syscalls. "RAM" is a buffer; page tables are real, walked in software.
// not covered here (needs hardware): the ring-3 switch, SYSCALL/SYSRET and the CR3 change (arch/x86_64/userentry.S, user.c)
// build and run: make test-user   (needs build/hello: make userland)
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../kernel/pmm.h"
#include "../kernel/vm.h"
#include "../kernel/uexec.h"
#include "../kernel/syscall.h"

static int n_pass, n_fail;
static void check(int ok, const char *w, int line) { if (ok) n_pass++; else { n_fail++; printf("  FAIL (line %d): %s\n", line, w); } }
#define CHECK(c) check((c), #c, __LINE__)

#define RAM_BYTES (64ull << 20)                 // addresses 0 .. 64 MiB; frames from 16 MiB up are the manager's
static u8 *ram;

static u8 *slurp(const char *path, u32 *len) {
    FILE *f = fopen(path, "rb"); if (!f) return NULL;
    fseek(f, 0, SEEK_END); *len = (u32)ftell(f); fseek(f, 0, SEEK_SET);
    u8 *b = malloc(*len); if (fread(b, 1, *len, f) != *len) { fclose(f); free(b); return NULL; } fclose(f); return b;
}

// ---- a scripted host for the syscalls
static char con[4096]; static int con_len;
static int h_cw(const char *b, int n) { memcpy(con + con_len, b, (size_t)n); con_len += n; con[con_len] = 0; return n; }
static const char *input = "typed line\n"; static int in_pos;
static int h_cr(char *b, int max) { int n = 0; while (n < max && input[in_pos]) b[n++] = input[in_pos++]; return n; }
static const char *file_data = "contents of /etc/motd\nsecond line\n";
static int h_fo(const char *p, u64 *h, u64 *sz) { if (strcmp(p, "/etc/motd")) return -ENOENT; *h = 7; *sz = strlen(file_data); return 0; }
static int h_fr(u64 h, u64 off, void *b, u32 n) { if (h != 7) return -EBADF; size_t len = strlen(file_data); if (off >= len) return 0; if (n > len - off) n = (u32)(len - off); memcpy(b, file_data + off, n); return (int)n; }
static u64 h_ms(void) { return 123456; }
static u64 h_wall(void) { return 1793000000ull; }
static const char *h_host(void) { return "testbox"; }
static u64 fs_set;
static void h_fs(u64 b) { fs_set = b; }
static usys_host_t H = { h_cw, h_cr, h_fo, h_fr, h_ms, h_wall, h_host, h_fs };

static uproc_t P;
static long sc(u64 n, u64 a, u64 b, u64 c, u64 d, u64 e) { return usys_dispatch(&P, &H, n, a, b, c, d, e, 0); }

// put a string on the program's heap and return its address
static u64 put(const char *s) { static u64 off; u64 va = P.brk_start - 4096 + 3000 + off; (void)va; u64 a = UE_STACK_TOP - UE_STACK_SIZE + 64 + off; vm_copy_to_user(&P.space, a, s, strlen(s) + 1); off += strlen(s) + 8; return a; }

int main(void) {
    ram = calloc(1, RAM_BYTES);
    vm_set_phys_base(ram);
    vm_set_kernel_entry(0x1000003ull);

    printf("[physical memory manager]\n");
    pmm_range_t r[] = { { 0, 0x2000000 }, { 0x2800000, 0x1000000 }, { 0x3800000 + 123, 0x100000 } };      // 0-32 MiB, 40-56 MiB, a small unaligned one
    pmm_init(r, 3);
    CHECK(pmm_total_frames() == (0x2000000 - 0x1000000) / 4096 + 0x1000000 / 4096 + (0x100000 / 4096 - 1));     // below 16 MiB ignored, the unaligned edges trimmed
    u64 f0 = pmm_free_frames();
    u64 a = pmm_alloc(), b = pmm_alloc();
    CHECK(a == 0x1000000 && b == 0x1001000 && pmm_free_frames() == f0 - 2);
    pmm_free(a); CHECK(pmm_free_frames() == f0 - 1);
    CHECK(pmm_alloc() == a);                                                // a freed frame comes back
    pmm_free(a); pmm_free(a); CHECK(pmm_bad_frees() == 1);                  // a double free is counted, not applied
    pmm_free(0x500000); pmm_free(0x1000800); pmm_free(0x2400000); CHECK(pmm_bad_frees() == 4 && pmm_free_frames() == f0 - 1);   // below the pool, unaligned, a hole between regions
    { u64 n = 0, last = 0; int dup = 0, inram = 1; for (;;) { u64 x = pmm_alloc(); if (!x) break; n++; if (x <= last && last) dup = 1; last = x; if (!((x >= 0x1000000 && x < 0x2000000) || (x >= 0x2800000 && x < 0x3800000) || (x >= 0x3801000 && x < 0x3900000))) inram = 0; }
      CHECK(n == f0 - 1 && !dup && inram && pmm_free_frames() == 0 && pmm_alloc() == 0); }                // everything handed out once, only RAM, then empty
    pmm_init(r, 3);

    printf("[user page tables]\n");
    vm_space_t sp; CHECK(vm_space_new(&sp) == 0);
    u64 *pml4 = (u64 *)(ram + sp.pml4);
    CHECK(pml4[0] == 0x1000003ull && (pml4[0] & 4) == 0);                   // the kernel's slot is copied and has no user bit
    CHECK(vm_map_anon(&sp, VM_USER_BASE + 0x1000, 3 * 4096, VM_W) == 0);
    u64 pa; u32 fl;
    CHECK(vm_translate(&sp, VM_USER_BASE + 0x1000, &pa, &fl) && (fl & VM_W) && pa >= 0x1000000 && pa < 0x4000000);
    CHECK(vm_translate(&sp, VM_USER_BASE + 0x1000 + 0x2ABC, &pa, NULL) && (pa & 0xFFF) == 0xABC);
    CHECK(!vm_translate(&sp, VM_USER_BASE, NULL, NULL) && !vm_translate(&sp, VM_USER_BASE + 0x4000, NULL, NULL));       // neighbours are not mapped
    CHECK(vm_map(&sp, 0x400000, 0x2000000, VM_W) == -2 && vm_map(&sp, VM_USER_BASE + 1, 0x2000000, 0) == -2 && vm_map(&sp, VM_USER_TOP, 0x2000000, 0) == -2);   // kernel range, unaligned, beyond the top
    CHECK(vm_map(&sp, VM_USER_BASE + 0x1000, 0x2000000, 0) == -3);          // already mapped
    CHECK(!vm_translate(&sp, 0x500000, NULL, NULL) && !vm_translate(&sp, 0xFFFF800000000000ull, NULL, NULL));        // addresses ring 3 must not reach
    // read-only page
    CHECK(vm_map(&sp, VM_USER_BASE + 0x10000, pmm_alloc(), 0) == 0);
    CHECK(vm_range_ok(&sp, VM_USER_BASE + 0x10000, 4096, false) && !vm_range_ok(&sp, VM_USER_BASE + 0x10000, 4096, true));
    CHECK(vm_copy_to_user(&sp, VM_USER_BASE + 0x10000, "x", 1) == -1);      // a syscall must not write to a read-only page
    // copies across page boundaries
    u8 pat[10000]; for (int i = 0; i < 10000; i++) pat[i] = (u8)(i * 7 + 3);
    u64 wva = VM_USER_BASE + 0x1000 + 100;
    CHECK(vm_copy_to_user(&sp, wva, pat, 8000) == 0);                       // 100 .. 8100 spans three pages
    u8 back[10000]; memset(back, 0, sizeof back);
    CHECK(vm_copy_from_user(&sp, back, wva, 8000) == 0 && !memcmp(back, pat, 8000));
    CHECK(vm_copy_to_user(&sp, VM_USER_BASE + 0x1000 + 3 * 4096 - 10, pat, 20) == -1);       // runs off the end into an unmapped page: nothing written
    { u8 z[10]; memset(z, 0xEE, 10); vm_copy_from_user(&sp, z, VM_USER_BASE + 0x1000 + 3 * 4096 - 10, 10); int clean = 1; for (int i = 0; i < 10; i++) if (z[i] == 0xEE) clean = 0; CHECK(clean); }
    CHECK(vm_copy_from_user(&sp, back, VM_USER_BASE + 0x9000, 4) == -1 && vm_copy_from_user(&sp, back, 0x1000, 4) == -1);
    CHECK(vm_copy_to_user(&sp, VM_USER_TOP - 2, "abcd", 4) == -1);          // the very top
    vm_copy_to_user(&sp, wva, "hello\0tail", 11);
    { char s[16]; CHECK(vm_strncpy_from_user(&sp, s, wva, 16) == 5 && !strcmp(s, "hello") && vm_strncpy_from_user(&sp, s, wva, 3) == -2 && vm_strncpy_from_user(&sp, s, VM_USER_BASE + 0x9000, 8) == -1); }
    CHECK(vm_pages_used(&sp) == 4);
    vm_unmap(&sp, VM_USER_BASE + 0x2000, 4096);
    CHECK(!vm_translate(&sp, VM_USER_BASE + 0x2000, NULL, NULL) && vm_translate(&sp, VM_USER_BASE + 0x1000, NULL, NULL) && vm_pages_used(&sp) == 3);
    u64 free_before = pmm_free_frames();
    vm_space_free(&sp);
    CHECK(sp.pml4 == 0 && pmm_free_frames() > free_before && pmm_bad_frees() == 0);
    pmm_init(r, 3); u64 fresh = pmm_free_frames();
    { vm_space_t s2; vm_space_new(&s2); vm_map_anon(&s2, VM_USER_BASE, 100 * 4096, VM_W); vm_map_anon(&s2, VM_USER_BASE + (5ull << 30), 4096, VM_W); vm_space_free(&s2); CHECK(pmm_free_frames() == fresh); }   // tables and pages all come back, including a far-away mapping

    printf("[the ELF loader on the real hello program]\n");
    u32 hlen; u8 *hello = slurp("build/hello", &hlen);
    if (!hello) { printf("build/hello is missing: run `make userland`\n"); return 2; }
    const char *argv[] = { "/usr/bin/hello", "one", "two words", NULL };
    const char *envp[] = { "PATH=/bin:/usr/bin", "USER=alice", NULL };
    pmm_init(r, 3); fresh = pmm_free_frames();
    int lr = uexec_load(&P, hello, hlen, argv, envp, 1000, 100, 42);
    CHECK(lr == 0);
    CHECK(P.entry >= UE_PIE_BASE && P.entry < UE_PIE_BASE + 0x10000);          // static-pie: placed at the user base
    u64 elf_entry = *(u64 *)(hello + 24);
    CHECK(P.entry == UE_PIE_BASE + elf_entry);
    // the code and data are in the pages, byte for byte
    { u64 phoff = *(u64 *)(hello + 32); u16 phn = *(u16 *)(hello + 56); int segs = 0, same = 1;
      for (int i = 0; i < phn; i++) { u8 *ph = hello + phoff + i * 56; if (*(u32 *)ph != 1) continue; u64 off = *(u64 *)(ph + 8), va = *(u64 *)(ph + 16), fsz = *(u64 *)(ph + 32);
          u8 *chk = malloc(fsz); if (vm_copy_from_user(&P.space, chk, UE_PIE_BASE + va, fsz) || memcmp(chk, hello + off, fsz)) same = 0; free(chk); segs++; }
      CHECK(segs == 2 && same); }
    CHECK(P.brk_start % 4096 == 0 && P.brk_start > P.entry && P.brk == P.brk_start && P.mmap_next == UE_MMAP_BASE);
    // the initial stack: argc, argv[], NULL, envp[], NULL, auxv
    u64 sp0 = P.sp; CHECK(sp0 % 16 == 0 && sp0 < UE_STACK_TOP && sp0 > UE_STACK_TOP - 4096);
    u64 w[64]; memset(w, 0, sizeof w); vm_copy_from_user(&P.space, w, sp0, UE_STACK_TOP - sp0 < sizeof w ? UE_STACK_TOP - sp0 : sizeof w);
    CHECK(w[0] == 3);                                                          // argc
    char s[64];
    vm_strncpy_from_user(&P.space, s, w[1], 64); CHECK(!strcmp(s, "/usr/bin/hello"));
    vm_strncpy_from_user(&P.space, s, w[2], 64); CHECK(!strcmp(s, "one"));
    vm_strncpy_from_user(&P.space, s, w[3], 64); CHECK(!strcmp(s, "two words"));
    CHECK(w[4] == 0);                                                          // argv terminator
    vm_strncpy_from_user(&P.space, s, w[5], 64); CHECK(!strcmp(s, "PATH=/bin:/usr/bin"));
    vm_strncpy_from_user(&P.space, s, w[6], 64); CHECK(!strcmp(s, "USER=alice"));
    CHECK(w[7] == 0);                                                          // envp terminator
    { u64 *aux = &w[8]; u64 find[40]; memset(find, 0, sizeof find); int i = 0; for (; aux[i] || aux[i + 1]; i += 2) if (aux[i] < 40) find[aux[i]] = aux[i + 1]; (void)i;
      CHECK(find[6] == 4096 && find[9] == P.entry && find[11] == 1000 && find[12] == 1000 && find[13] == 100 && find[14] == 100 && find[4] == 56 && find[5] == *(u16 *)(hello + 56) && find[23] == 0);
      CHECK(find[3] >= UE_PIE_BASE && find[3] < UE_PIE_BASE + 0x1000);        // AT_PHDR points at the program headers in memory
      u8 rb[16]; CHECK(vm_copy_from_user(&P.space, rb, find[25], 16) == 0);   // AT_RANDOM is readable
      vm_strncpy_from_user(&P.space, s, find[15], 64); CHECK(!strcmp(s, "x86_64")); }
    CHECK(P.fd[0].kind == 1 && P.fd[1].kind == 1 && P.fd[2].kind == 1 && P.fd[3].kind == 0);
    // stack below sp is mapped (it grows down), the page below the stack is not (a guard)
    CHECK(vm_range_ok(&P.space, UE_STACK_TOP - UE_STACK_SIZE, UE_STACK_SIZE, true) && !vm_translate(&P.space, UE_STACK_TOP - UE_STACK_SIZE - 4096, NULL, NULL) && !vm_translate(&P.space, UE_STACK_TOP, NULL, NULL));

    printf("[syscalls: what the hello program does]\n");
    u64 buf = UE_STACK_TOP - UE_STACK_SIZE + 4096;                            // some stack memory to use as the program's buffers
    con_len = 0; con[0] = 0;
    vm_copy_to_user(&P.space, buf, "Hello from VesperOS!\n", 22);
    CHECK(sc(1, 1, buf, 21, 0, 0) == 21 && !strcmp(con, "Hello from VesperOS!\n"));                 // write(1, ...)
    CHECK(sc(1, 2, buf, 5, 0, 0) == 5 && con_len == 26);                                            // stderr goes to the same console
    CHECK(sc(1, 0, buf, 5, 0, 0) == -EBADF && sc(1, 9, buf, 5, 0, 0) == -EBADF && sc(1, 1, 0x1234, 5, 0, 0) == -EFAULT);   // read-only stdin, bad fd, bad pointer
    { u64 iov = buf + 256; u64 v[4] = { buf, 5, buf + 6, 4 }; vm_copy_to_user(&P.space, iov, v, 32); con_len = 0; CHECK(sc(20, 1, iov, 2, 0, 0) == 9 && !strcmp(con, "Hellofrom")); }
    // uname
    { u64 ub = buf + 1024; CHECK(sc(63, ub, 0, 0, 0, 0) == 0); char u[6][65]; vm_copy_from_user(&P.space, u, ub, sizeof u); CHECK(!strcmp(u[0], "VesperOS") && !strcmp(u[1], "testbox") && !strcmp(u[4], "x86_64")); }
    // brk
    u64 top = (u64)sc(12, 0, 0, 0, 0, 0); CHECK(top == P.brk_start);
    CHECK((u64)sc(12, top + 8192, 0, 0, 0, 0) == top + 8192);
    { u8 x[8192]; for (int i = 0; i < 8192; i++) x[i] = (u8)i; CHECK(vm_copy_to_user(&P.space, top, x, 8192) == 0); }               // the new heap is usable
    CHECK(vm_copy_to_user(&P.space, top + 8192, "x", 1) == -1);                                                                     // and ends where brk says
    CHECK((u64)sc(12, top + 4096, 0, 0, 0, 0) == top + 4096 && vm_copy_to_user(&P.space, top + 4096, "x", 1) == -1);                // shrinking unmaps
    CHECK((u64)sc(12, top - 4096, 0, 0, 0, 0) == top + 4096);                                                                      // below the start: refused, unchanged
    CHECK((u64)sc(12, top + UE_BRK_MAX + 4096, 0, 0, 0, 0) == top + 4096);                                                          // beyond the limit: unchanged
    // mmap
    long m = sc(9, 0, 65536, 3, 0x22, (u64)-1);
    CHECK(m == (long)UE_MMAP_BASE && vm_range_ok(&P.space, (u64)m, 65536, true) && !vm_translate(&P.space, (u64)m + 65536, NULL, NULL));
    { u64 zero[8] = { 1, 1, 1, 1, 1, 1, 1, 1 }; vm_copy_from_user(&P.space, zero, (u64)m + 800, 64); int z = 1; for (int i = 0; i < 8; i++) if (zero[i]) z = 0; CHECK(z); }   // mmap memory is zeroed
    long m2 = sc(9, 0, 4096, 3, 0x22, (u64)-1); CHECK(m2 == m + 65536);                                                              // the next one follows
    CHECK(usys_dispatch(&P, &H, 9, 0, 4096, 3, 0x2, 3, 0) == -ENOSYS && sc(9, 0, 0, 3, 0x22, (u64)-1) == -ENOSYS);                                      // file mappings and empty ones are not supported
    CHECK(sc(11, (u64)m, 65536, 0, 0, 0) == 0 && !vm_translate(&P.space, (u64)m, NULL, NULL));
    CHECK(sc(11, (u64)m + 1, 4096, 0, 0, 0) == -EINVAL);
    CHECK(sc(9, VM_USER_BASE + 0x80000000ull, 4096, 3, 0x32, (u64)-1) == (long)(VM_USER_BASE + 0x80000000ull));                       // MAP_FIXED
    CHECK(sc(9, 0, 1ull << 40, 3, 0x22, (u64)-1) == -ENOMEM);                                                                         // too big
    // exit
    CHECK(!P.exited && sc(231, 3, 0, 0, 0, 0) == 0 && P.exited && P.status == 3);
    P.exited = false;

    printf("[syscalls: files, console input, the rest]\n");
    { u64 path = put("/etc/motd"); long fd = sc(2, path, 0, 0, 0, 0); CHECK(fd == 3);
      u64 rb = buf + 2048; CHECK(sc(0, 3, rb, 10, 0, 0) == 10); char t[32] = ""; vm_copy_from_user(&P.space, t, rb, 10); CHECK(!strncmp(t, "contents o", 10));
      CHECK(sc(0, 3, rb, 4096, 0, 0) == (long)strlen(file_data) - 10);                                // the rest, then end of file
      CHECK(sc(0, 3, rb, 10, 0, 0) == 0);
      CHECK(sc(8, 3, 0, 0, 0, 0) == 0 && sc(8, 3, 3, 1, 0, 0) == 3 && sc(8, 3, 0, 2, 0, 0) == (long)strlen(file_data) && sc(8, 3, (u64)-1, 0, 0, 0) == -EINVAL);
      sc(8, 3, 0, 0, 0, 0); CHECK(sc(0, 3, rb, 8, 0, 0) == 8);
      u64 st = buf + 3000; CHECK(sc(5, 3, st, 0, 0, 0) == 0); u32 mode; u64 size; vm_copy_from_user(&P.space, &mode, st + 24, 4); vm_copy_from_user(&P.space, &size, st + 48, 8); CHECK(mode == 0100644 && size == strlen(file_data));
      CHECK(sc(5, 1, st, 0, 0, 0) == 0); vm_copy_from_user(&P.space, &mode, st + 24, 4); CHECK(mode == 0020620);                   // the console is a character device
      CHECK(sc(3, 3, 0, 0, 0, 0) == 0 && sc(0, 3, rb, 1, 0, 0) == -EBADF && sc(3, 3, 0, 0, 0, 0) == -EBADF);
      CHECK(sc(2, put("/nope"), 0, 0, 0, 0) == -ENOENT && sc(2, put("/etc/motd"), 1, 0, 0, 0) == -EACCES && sc(2, 0x10, 0, 0, 0, 0) == -EFAULT);   // missing, write mode, bad pointer
      CHECK(sc(257, (u64)-100, put("/etc/motd"), 0, 0, 0) == 3 && sc(257, 5, put("/etc/motd"), 0, 0, 0) == -EBADF);                 // openat(AT_FDCWD)
      sc(3, 3, 0, 0, 0, 0); }
    in_pos = 0; { u64 rb = buf + 2048; CHECK(sc(0, 0, rb, 100, 0, 0) == 11); char t[16] = ""; vm_copy_from_user(&P.space, t, rb, 11); CHECK(!strncmp(t, "typed line\n", 11)); CHECK(sc(0, 0, rb, 100, 0, 0) == 0); }   // stdin, then end of input
    CHECK(sc(16, 1, 0x5413, buf, 0, 0) == -ENOTTY);                                                     // not a terminal: output is buffered by the C library
    CHECK(sc(39, 0, 0, 0, 0, 0) == 1 && sc(102, 0, 0, 0, 0, 0) == 1000 && sc(104, 0, 0, 0, 0, 0) == 100 && sc(107, 0, 0, 0, 0, 0) == 1000);
    { u64 ts = buf + 3200; u64 v[2]; CHECK(sc(228, 1, ts, 0, 0, 0) == 0); vm_copy_from_user(&P.space, v, ts, 16); CHECK(v[0] == 123 && v[1] == 456000000);
      CHECK(sc(228, 0, ts, 0, 0, 0) == 0); vm_copy_from_user(&P.space, v, ts, 16); CHECK(v[0] == 1793000000ull); CHECK(sc(228, 99, ts, 0, 0, 0) == -EINVAL); }
    CHECK(sc(158, 0x1002, 0x7000, 0, 0, 0) == 0 && fs_set == 0x7000 && P.fs_base == 0x7000);               // arch_prctl(ARCH_SET_FS): what musl does first
    { u64 fsv = buf + 3300; CHECK(sc(158, 0x1003, fsv, 0, 0, 0) == 0); u64 v; vm_copy_from_user(&P.space, &v, fsv, 8); CHECK(v == 0x7000); CHECK(sc(158, 0x9999, 0, 0, 0, 0) == -EINVAL); }
    CHECK(sc(218, 0, 0, 0, 0, 0) == 1 && sc(13, 0, 0, 0, 0, 0) == 0 && sc(14, 0, 0, 0, 0, 0) == 0 && sc(10, 0, 0, 0, 0, 0) == 0);
    { u64 rb = buf + 3400; CHECK(sc(318, rb, 32, 0, 0, 0) == 32); u8 a[32], z[32] = { 0 }; vm_copy_from_user(&P.space, a, rb, 32); CHECK(memcmp(a, z, 32) != 0); }
    { u64 cw = buf + 3500; CHECK(sc(79, cw, 64, 0, 0, 0) == 2); char c[4]; vm_copy_from_user(&P.space, c, cw, 2); CHECK(!strcmp(c, "/")); CHECK(sc(79, cw, 1, 0, 0, 0) == -ERANGE); }
    P.last_unknown = 0;
    CHECK(sc(57, 0, 0, 0, 0, 0) == -ENOSYS && P.last_unknown == 57);                                      // fork: not yet, and the shell is told which call it was
    CHECK(sc(59, 0, 0, 0, 0, 0) == -ENOSYS && sc(9999, 0, 0, 0, 0, 0) == -ENOSYS);

    printf("[the loader refuses what it cannot run]\n");
    uexec_free(&P);
    CHECK(pmm_free_frames() == fresh);                                                                    // the whole process went back to the pool
    { u8 junk[200] = { 0 }; CHECK(uexec_load(&P, junk, sizeof junk, argv, envp, 0, 0, 1) == UE_NOEXEC && uexec_load(&P, hello, 30, argv, envp, 0, 0, 1) == UE_NOEXEC); }
    { u8 *c = malloc(hlen); memcpy(c, hello, hlen); c[18] = 3; CHECK(uexec_load(&P, c, hlen, argv, envp, 0, 0, 1) == UE_ARCH); memcpy(c, hello, hlen); c[4] = 1; CHECK(uexec_load(&P, c, hlen, argv, envp, 0, 0, 1) == UE_ARCH);          // 32-bit class, i386 machine
      memcpy(c, hello, hlen); c[16] = 1; CHECK(uexec_load(&P, c, hlen, argv, envp, 0, 0, 1) == UE_ARCH);                                       // a relocatable object
      memcpy(c, hello, hlen); *(u64 *)(c + 32) = hlen; CHECK(uexec_load(&P, c, hlen, argv, envp, 0, 0, 1) == UE_BAD);                          // program headers past the end
      memcpy(c, hello, hlen); { u8 *ph = c + *(u64 *)(c + 32); ph[0] = 3; } CHECK(uexec_load(&P, c, hlen, argv, envp, 0, 0, 1) == UE_DYNAMIC);   // PT_INTERP
      memcpy(c, hello, hlen); c[16] = 2; CHECK(uexec_load(&P, c, hlen, argv, envp, 0, 0, 1) == UE_RANGE);                                      // ET_EXEC linked at 0 (like a default static binary at 0x400000)
      memcpy(c, hello, hlen); { u8 *ph = c + *(u64 *)(c + 32); *(u64 *)(ph + 32) = hlen + 4096; } CHECK(uexec_load(&P, c, hlen, argv, envp, 0, 0, 1) == UE_BAD);   // file size beyond the file
      CHECK(pmm_free_frames() == fresh); free(c); }                                                                                              // none of the failures leaked a frame
    { pmm_range_t tiny[] = { { 0x1000000, 5 * 4096 } }; pmm_init(tiny, 1); CHECK(uexec_load(&P, hello, hlen, argv, envp, 0, 0, 1) == UE_MEM && pmm_free_frames() == 5); }   // out of memory halfway: everything is given back
    CHECK(strlen(uexec_strerror(UE_RANGE)) > 20 && strstr(uexec_strerror(UE_RANGE), "static-pie"));

    printf("\n%d checks passed, %d failed\n", n_pass, n_fail);
    free(ram); free(hello);
    return n_fail ? 1 : 0;
}
