// SPDX-License-Identifier: BSD-3-Clause
// malloc over brk (first fit, coalescing free list), exit/atexit, strtol, getenv, qsort
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <unistd.h>
#include <errno.h>
#include <ctype.h>
void *__brk(void *);

typedef struct blk { size_t size; struct blk *next; int free; int pad; } blk_t;       // 32 bytes: payload stays 16-byte aligned
static blk_t *head, *tail;
static void *cur_brk;

static blk_t *grow(size_t need) {
    if (!cur_brk) cur_brk = __brk(0);
    size_t total = (need + sizeof(blk_t) + 4095) & ~4095ul;
    void *old = cur_brk, *nw = __brk((char *)cur_brk + total);
    if (nw == old || nw != (char *)old + total) return 0;
    cur_brk = nw;
    blk_t *b = old; b->size = total - sizeof(blk_t); b->next = 0; b->free = 1;
    if (tail) tail->next = b; else head = b;
    tail = b; return b;
}
void *malloc(size_t n) {
    if (!n) n = 1;
    n = (n + 15) & ~15ul;
    for (blk_t *b = head; b; b = b->next) {
        if (!b->free || b->size < n) continue;
        if (b->size >= n + sizeof(blk_t) + 16) {             // split
            blk_t *r = (blk_t *)((char *)(b + 1) + n);
            r->size = b->size - n - sizeof(blk_t); r->next = b->next; r->free = 1;
            b->size = n; b->next = r; if (tail == b) tail = r;
        }
        b->free = 0; return b + 1;
    }
    if (!grow(n)) { errno = ENOMEM; return 0; }
    return malloc(n);
}
void free(void *p) {
    if (!p) return;
    blk_t *b = (blk_t *)p - 1; b->free = 1;
    for (blk_t *c = head; c; c = c->next)                      // merge neighbours that are physically adjacent and free
        while (c->free && c->next && c->next->free && (char *)(c + 1) + c->size == (char *)c->next) {
            if (tail == c->next) tail = c;
            c->size += sizeof(blk_t) + c->next->size; c->next = c->next->next;
        }
}
void *calloc(size_t a, size_t b) { size_t n = a * b; if (a && n / a != b) { errno = ENOMEM; return 0; } void *p = malloc(n); if (p) memset(p, 0, n); return p; }
void *realloc(void *p, size_t n) {
    if (!p) return malloc(n);
    blk_t *b = (blk_t *)p - 1;
    if (b->size >= n) return p;
    void *q = malloc(n); if (!q) return 0;
    memcpy(q, p, b->size); free(p); return q;
}

#define MAXEXIT 16
static void (*exitfn[MAXEXIT])(void);
static int nexit;
int atexit(void (*f)(void)) { if (nexit >= MAXEXIT) return -1; exitfn[nexit++] = f; return 0; }
void exit(int c) { while (nexit) exitfn[--nexit](); fflush(0); _exit(c); }
void abort(void) { _exit(134); }
int abs(int x) { return x < 0 ? -x : x; }

unsigned long strtoul(const char *s, char **end, int base) {
    while (isspace(*s)) s++;
    if (*s == '+') s++;
    if ((base == 0 || base == 16) && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) { s += 2; base = 16; }
    else if (base == 0) base = s[0] == '0' ? 8 : 10;
    unsigned long v = 0;
    for (;; s++) { int d = isdigit(*s) ? *s - '0' : isalpha(*s) ? tolower(*s) - 'a' + 10 : 99; if (d >= base) break; v = v * (unsigned long)base + (unsigned long)d; }
    if (end) *end = (char *)s;
    return v;
}
long strtol(const char *s, char **end, int base) {
    while (isspace(*s)) s++;
    int neg = 0; if (*s == '-') { neg = 1; s++; }
    long v = (long)strtoul(s, end, base); return neg ? -v : v;
}
int atoi(const char *s) { return (int)strtol(s, 0, 10); }
long atol(const char *s) { return strtol(s, 0, 10); }

char *getenv(const char *k) {
    size_t n = strlen(k);
    if (environ) for (char **e = environ; *e; e++) if (!strncmp(*e, k, n) && (*e)[n] == '=') return *e + n + 1;
    return 0;
}
int setenv(const char *k, const char *v, int ow) {
    size_t n = strlen(k), cnt = 0;
    if (environ) for (char **e = environ; *e; e++, cnt++) if (!strncmp(*e, k, n) && (*e)[n] == '=') { if (!ow) return 0; goto set; }
    { char **ne = malloc((cnt + 2) * sizeof *ne); if (!ne) return -1; for (size_t i = 0; i < cnt; i++) ne[i] = environ[i]; ne[cnt] = 0; ne[cnt + 1] = 0; environ = ne; }
set: ;
    char *kv = malloc(n + strlen(v) + 2); if (!kv) return -1;
    memcpy(kv, k, n); kv[n] = '='; strcpy(kv + n + 1, v);
    size_t i = 0; for (; environ[i]; i++) if (!strncmp(environ[i], k, n) && environ[i][n] == '=') { environ[i] = kv; return 0; }
    environ[i] = kv; environ[i + 1] = 0; return 0;
}
void qsort(void *base, size_t n, size_t sz, int (*cmp)(const void *, const void *)) {
    char *a = base, tmp[64];
    if (sz > sizeof tmp) return;
    for (size_t i = 1; i < n; i++) {                          // insertion sort: small inputs, no recursion, stable
        memcpy(tmp, a + i * sz, sz); size_t j = i;
        while (j > 0 && cmp(a + (j - 1) * sz, tmp) > 0) { memcpy(a + j * sz, a + (j - 1) * sz, sz); j--; }
        memcpy(a + j * sz, tmp, sz);
    }
}

extern int main(int, char **, char **);
void __libc_start(long *sp) {
    int argc = (int)sp[0]; char **argv = (char **)(sp + 1);
    environ = argv + argc + 1;
    exit(main(argc, argv, environ));
}
