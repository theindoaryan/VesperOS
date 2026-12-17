// SPDX-License-Identifier: BSD-3-Clause
// "Hello from VesperOS": the first user program. No C library: it talks to the kernel with raw Linux x86_64 system calls, the
// same interface a musl or glibc program ends up using, so it also runs unchanged on a Linux PC.
// build (make userland): gcc -O2 -ffreestanding -fPIE -pie -nostdlib -Wl,--no-dynamic-linker -Wl,-e,_start hello.c

static long sys(long n, long a, long b, long c) {
    long r;
    __asm__ volatile ("syscall" : "=a"(r) : "a"(n), "D"(a), "S"(b), "d"(c) : "rcx", "r11", "memory");
    return r;
}
static long sys6(long n, long a, long b, long c, long d, long e, long f) {
    long r; register long r10 __asm__("r10") = d; register long r8 __asm__("r8") = e; register long r9 __asm__("r9") = f;
    __asm__ volatile ("syscall" : "=a"(r) : "a"(n), "D"(a), "S"(b), "d"(c), "r"(r10), "r"(r8), "r"(r9) : "rcx", "r11", "memory");
    return r;
}
static unsigned long slen(const char *s) { unsigned long n = 0; while (s[n]) n++; return n; }
static void out(const char *s) { sys(1, 1, (long)s, (long)slen(s)); }
static void num(long v) {
    char b[24]; int i = 23; b[i] = 0; int neg = v < 0; unsigned long u = neg ? -(unsigned long)v : (unsigned long)v;
    do { b[--i] = (char)('0' + u % 10); u /= 10; } while (u);
    if (neg) b[--i] = '-';
    out(b + i);
}

int main_c(long *sp) {
    long argc = sp[0]; char **argv = (char **)(sp + 1);
    int bad = 0;
    out("Hello from VesperOS!\n");
    out("argc = "); num(argc); out("\n");
    for (long i = 0; i < argc; i++) { out("  argv["); num(i); out("] = "); out(argv[i]); out("\n"); }

    char u[6][65];                                                   // struct utsname
    if (sys(63, (long)u, 0, 0) == 0) { out("kernel: "); out(u[0]); out(" "); out(u[2]); out(" "); out(u[4]); out(" on "); out(u[1]); out("\n"); } else bad = 1;

    long top = sys(12, 0, 0, 0);                                     // brk: grow the heap by two pages and use it
    long nb = sys(12, top + 8192, 0, 0);
    if (nb == top + 8192) { char *h = (char *)top; for (int i = 0; i < 8192; i++) h[i] = (char)i; int ok = 1; for (int i = 0; i < 8192; i++) if (h[i] != (char)i) ok = 0; out(ok ? "brk: ok\n" : "brk: BAD\n"); bad |= !ok; }
    else { out("brk: failed\n"); bad = 1; }

    long m = sys6(9, 0, 65536, 3, 0x22, -1, 0);                      // mmap: 64 KiB anonymous, private
    if (m > 0) { long *w = (long *)m; w[0] = 1234; w[8191] = 5678; out(w[0] == 1234 && w[8191] == 5678 && w[100] == 0 ? "mmap: ok\n" : "mmap: BAD\n"); if (!(w[0] == 1234 && w[8191] == 5678 && w[100] == 0)) bad = 1; }
    else { out("mmap: failed\n"); bad = 1; }

    out(bad ? "result: FAILED\n" : "result: all good\n");
    return bad;
}

__attribute__((naked, noreturn)) void _start(void) {
    __asm__ volatile (
        "xor %ebp, %ebp\n"
        "mov %rsp, %rdi\n"                  // the initial stack: argc, argv..., envp..., auxv
        "and $-16, %rsp\n"
        "call main_c\n"
        "mov %eax, %edi\n"
        "mov $231, %eax\n"                  // exit_group
        "syscall\n"
        "hlt\n");
}
