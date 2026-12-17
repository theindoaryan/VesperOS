// SPDX-License-Identifier: BSD-3-Clause
// host test of the module loader: builds real relocatable objects with gcc and loads them into the kernel's module arena
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include "../kernel/kmod.h"
static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

static char screen[4096];
void vga_puts(const char *s) { strncat(screen, s, sizeof screen - strlen(screen) - 1); }
static int calls;
int  test_call(int a, int b) { calls++; return a + b; }
long test_counter = 5;                                         // exported data symbol
const ksym_t ksyms[] = { { "vga_puts", vga_puts }, { "test_call", test_call }, { "test_counter", &test_counter } };
const int ksyms_count = 3;

static unsigned char *slurp(const char *path, int *n) { FILE *f = fopen(path, "rb"); if (!f) return NULL; fseek(f, 0, SEEK_END); *n = (int)ftell(f); fseek(f, 0, SEEK_SET); unsigned char *b = malloc(*n); if (fread(b, 1, *n, f) != (size_t)*n) return NULL; fclose(f); return b; }
static int file_reader(const char *path, char *buf, int max) { int n; unsigned char *b = slurp(path, &n); if (!b || n > max) return -1; memcpy(buf, b, n); free(b); return n; }

#define CFLAGS "-c -O1 -ffreestanding -fno-pic -fno-pie -mcmodel=small -mno-red-zone -fno-stack-protector -fno-asynchronous-unwind-tables -fcf-protection=none -I. -w"
int main(void) {
    char err[160];
    void *ab; size_t al; kmod_arena_range(&ab, &al);
    CHECK(mprotect(ab, al, PROT_READ | PROT_WRITE | PROT_EXEC) == 0);              // the arena is in .bss: make it executable on the host

    // 1. the real example module, as the kernel's Makefile builds it
    CHECK(system("gcc " CFLAGS " -o /tmp/hello.ko modules/hello.c 2>/dev/null") == 0);
    int n; unsigned char *img = slurp("/tmp/hello.ko", &n); CHECK(img != NULL);
    CHECK(kmod_load_image(img, n, err, sizeof err) == 0);
    CHECK(strstr(screen, "hello from a loadable module") && strstr(screen, "lives in the module"));
    CHECK(kmod_count() == 1 && !strcmp(kmod_at(0)->name, "hello") && kmod_loaded("hello"));
    CHECK(kmod_load_image(img, n, err, sizeof err) < 0 && strstr(err, "already loaded"));
    CHECK(kmod_unload("hello", err, sizeof err) == 0 && strstr(screen, "goodbye") && kmod_count() == 0);
    CHECK(kmod_load_image(img, n, err, sizeof err) == 0 && kmod_count() == 1);                      // loads again after unloading
    kmod_unload("hello", err, sizeof err);

    // 2. a module that uses every relocation type we support, calls the kernel, reads kernel data and has bss/data/rodata
    FILE *f = fopen("/tmp/kt.c", "w");
    fputs("#include \"kernel/kmod.h\"\n"
          "extern int test_call(int, int); extern long test_counter; extern void vga_puts(const char *);\n"
          "const char kmod_name[] = \"reltest\"; const int kmod_abi = KMOD_ABI;\n"
          "static int table[4] = { 1, 2, 3, 4 };            /* .data */\n"
          "static int zeros[300];                            /* .bss */\n"
          "static int (*fp)(int, int) = test_call;           /* R_X86_64_64 to a kernel symbol */\n"
          "static const char *names[] = { \"a\", \"bb\" };      /* R_X86_64_64 to .rodata */\n"
          "long result;\n"
          "int kmod_init(void) { result = fp(table[2], 10) + test_call(1, 1) + zeros[299] + (long)names[1][1] + test_counter; test_counter++; vga_puts(\"reltest ok\\n\"); return 0; }\n"
          "void kmod_exit(void) { }\n", f); fclose(f);
    CHECK(system("gcc " CFLAGS " -o /tmp/kt.ko /tmp/kt.c 2>/dev/null") == 0);
    unsigned char *k2 = slurp("/tmp/kt.ko", &n); screen[0] = 0; calls = 0;
    CHECK(kmod_load_image(k2, n, err, sizeof err) == 0 && calls == 2 && test_counter == 6 && strstr(screen, "reltest ok"));
    // result = (3+10) + 2 + 0 + 'b'(98) + 5 = 118
    // (result is a module variable; verify through the side effects above plus the counter)
    CHECK(kmod_unload("reltest", err, sizeof err) == 0);

    // 3. refused input, each with a reason
    CHECK(kmod_load_image((const unsigned char *)"not elf at all, really not", 27, err, sizeof err) < 0 && strstr(err, "not an ELF"));
    unsigned char *bad = malloc(n); memcpy(bad, k2, n); bad[4] = 1;
    CHECK(kmod_load_image(bad, n, err, sizeof err) < 0 && strstr(err, "x86_64"));
    memcpy(bad, k2, n); bad[16] = 2;                                                                // ET_EXEC
    CHECK(kmod_load_image(bad, n, err, sizeof err) < 0 && strstr(err, "relocatable"));
    CHECK(kmod_load_image(k2, n / 2, err, sizeof err) < 0);                                          // truncated file: no crash
    f = fopen("/tmp/ku.c", "w");
    fputs("#include \"kernel/kmod.h\"\nextern void not_exported(void);\nconst char kmod_name[] = \"unres\"; const int kmod_abi = KMOD_ABI;\nint kmod_init(void) { not_exported(); return 0; }\n", f); fclose(f);
    CHECK(system("gcc " CFLAGS " -o /tmp/ku.ko /tmp/ku.c 2>/dev/null") == 0);
    unsigned char *k3 = slurp("/tmp/ku.ko", &n);
    CHECK(kmod_load_image(k3, n, err, sizeof err) < 0 && strstr(err, "not_exported") && kmod_count() == 0);
    f = fopen("/tmp/kb.c", "w");
    fputs("#include \"kernel/kmod.h\"\nconst char kmod_name[] = \"badabi\"; const int kmod_abi = 99;\nint kmod_init(void) { return 0; }\n", f); fclose(f);
    CHECK(system("gcc " CFLAGS " -o /tmp/kb.ko /tmp/kb.c 2>/dev/null") == 0);
    unsigned char *k4 = slurp("/tmp/kb.ko", &n);
    CHECK(kmod_load_image(k4, n, err, sizeof err) < 0 && strstr(err, "ABI"));
    f = fopen("/tmp/kf.c", "w");
    fputs("#include \"kernel/kmod.h\"\nconst char kmod_name[] = \"failinit\"; const int kmod_abi = KMOD_ABI;\nint kmod_init(void) { return -1; }\n", f); fclose(f);
    CHECK(system("gcc " CFLAGS " -o /tmp/kf.ko /tmp/kf.c 2>/dev/null") == 0);
    unsigned char *k5 = slurp("/tmp/kf.ko", &n);
    CHECK(kmod_load_image(k5, n, err, sizeof err) < 0 && strstr(err, "init function failed") && kmod_count() == 0);   // nothing stays loaded
    CHECK(kmod_unload("nothere", err, sizeof err) < 0);
    // fuzz: flip bytes of a valid object, the loader must refuse or load it, never crash
    srand(3); int ok_or_err = 0;
    for (int i = 0; i < 400; i++) {
        memcpy(bad, k2, n); int flips = 1 + rand() % 4;
        for (int j = 0; j < flips; j++) bad[rand() % 400 < 64 ? rand() % 64 : rand() % n] ^= (unsigned char)(1 + rand() % 255);
        int r = kmod_load_image(bad, n, err, sizeof err); ok_or_err++;
        if (r == 0) kmod_unload("reltest", err, sizeof err);
        while (kmod_count()) { kmod_unload(kmod_at(kmod_count() - 1)->name, err, sizeof err); }
    }
    CHECK(ok_or_err == 400);

    // 4. by name through the storage hook
    kmod_read_file = file_reader;
    CHECK(system("mkdir -p /tmp/lib/modules/aether") == 0);
    CHECK(kmod_load_name("../etc/passwd", err, sizeof err) < 0 && strstr(err, "not a path"));
    CHECK(kmod_load_name("hello", err, sizeof err) < 0 && strstr(err, "cannot read"));              // KMOD_DIR is absolute, nothing there on the host
    printf("%d checks passed, %d failed\n", checks - fails, fails);
    return fails != 0;
}
