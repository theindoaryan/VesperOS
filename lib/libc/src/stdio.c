// SPDX-License-Identifier: BSD-3-Clause
// buffered stdio and the printf family
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <stdarg.h>

struct __FILE { int fd, wr, pos, len, err, eof, lbuf, un; unsigned char buf[BUFSIZ]; };
static FILE f_in = { 0, 0, 0, 0, 0, 0, 1, -1, { 0 } }, f_out = { 1, 1, 0, 0, 0, 0, 1, -1, { 0 } }, f_err = { 2, 1, 0, 0, 0, 0, 1, -1, { 0 } };
FILE *stdin = &f_in, *stdout = &f_out, *stderr = &f_err;
#define MAXF 16
static FILE *open_files[MAXF];

static int wall(int fd, const char *p, size_t n) {
    while (n) { ssize_t w = write(fd, p, n); if (w < 0) { if (errno == EINTR) continue; return -1; } p += w; n -= (size_t)w; }
    return 0;
}
int fflush(FILE *f) {
    if (!f) { int r = 0; r |= fflush(stdout); r |= fflush(stderr); for (int i = 0; i < MAXF; i++) if (open_files[i]) r |= fflush(open_files[i]); return r; }
    if (f->wr && f->pos) { int r = wall(f->fd, (char *)f->buf, (size_t)f->pos); f->pos = 0; if (r) { f->err = 1; return EOF; } }
    return 0;
}
int fputc(int c, FILE *f) {
    if (!f->wr) { f->err = 1; return EOF; }
    f->buf[f->pos++] = (unsigned char)c;
    if (f->pos == BUFSIZ || (f->lbuf && (c == '\n' || f == stderr))) if (fflush(f)) return EOF;
    return (unsigned char)c;
}
int putchar(int c) { return fputc(c, stdout); }
size_t fwrite(const void *p, size_t sz, size_t n, FILE *f) { const unsigned char *s = p; size_t t = sz * n; for (size_t i = 0; i < t; i++) if (fputc(s[i], f) == EOF) return i / (sz ? sz : 1); return n; }
int fputs(const char *s, FILE *f) { while (*s) if (fputc(*s++, f) == EOF) return EOF; return 0; }
int puts(const char *s) { if (fputs(s, stdout) == EOF) return EOF; return fputc('\n', stdout) == EOF ? EOF : 0; }

int fgetc(FILE *f) {
    if (f->un >= 0) { int c = f->un; f->un = -1; return c; }
    if (f == stdin) fflush(stdout);                            // a prompt must be visible before we wait for the answer
    if (f->pos >= f->len) {
        ssize_t n = read(f->fd, f->buf, BUFSIZ);
        if (n < 0) { f->err = 1; return EOF; }
        if (n == 0) { f->eof = 1; return EOF; }
        f->pos = 0; f->len = (int)n;
    }
    return f->buf[f->pos++];
}
int getchar(void) { return fgetc(stdin); }
int ungetc(int c, FILE *f) { if (c == EOF) return EOF; f->un = c; f->eof = 0; return c; }
char *fgets(char *s, int n, FILE *f) {
    int i = 0;
    while (i < n - 1) { int c = fgetc(f); if (c == EOF) { if (!i) return 0; break; } s[i++] = (char)c; if (c == '\n') break; }
    s[i] = 0; return s;
}
size_t fread(void *p, size_t sz, size_t n, FILE *f) { unsigned char *d = p; size_t t = sz * n; for (size_t i = 0; i < t; i++) { int c = fgetc(f); if (c == EOF) return i / (sz ? sz : 1); d[i] = (unsigned char)c; } return n; }
int feof(FILE *f) { return f->eof; }
int ferror(FILE *f) { return f->err; }
int fileno(FILE *f) { return f->fd; }

FILE *fdopen(int fd, const char *mode) {
    for (int i = 0; i < MAXF; i++) if (!open_files[i]) {
        FILE *f = calloc(1, sizeof *f); if (!f) return 0;
        f->fd = fd; f->wr = mode[0] != 'r'; f->un = -1; open_files[i] = f; return f;
    }
    errno = EMFILE; return 0;
}
FILE *fopen(const char *path, const char *mode) {
    int fl = mode[0] == 'r' ? O_RDONLY : mode[0] == 'w' ? O_WRONLY | O_CREAT | O_TRUNC : O_WRONLY | O_CREAT | O_APPEND;
    int fd = open(path, fl, 0644); if (fd < 0) return 0;
    FILE *f = fdopen(fd, mode); if (!f) close(fd); return f;
}
int fclose(FILE *f) {
    int r = fflush(f);
    for (int i = 0; i < MAXF; i++) if (open_files[i] == f) open_files[i] = 0;
    if (close(f->fd)) r = EOF;
    if (f != &f_in && f != &f_out && f != &f_err) free(f);
    return r;
}

// ---- printf ----
typedef struct { char *buf; size_t cap, n; FILE *f; } out_t;
static void put(out_t *o, char c) {
    if (o->f) { fputc(c, o->f); o->n++; return; }
    if (o->n + 1 < o->cap) o->buf[o->n] = c;
    o->n++;
}
static void pad(out_t *o, int n, char c) { while (n-- > 0) put(o, c); }
static void number(out_t *o, unsigned long v, int base, int neg, int width, int left, char zero, int upper, int prec) {
    char t[24]; int n = 0; const char *dig = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    do { t[n++] = dig[v % (unsigned)base]; v /= (unsigned)base; } while (v);
    int digits = n > prec ? n : prec, total = digits + (neg ? 1 : 0);
    if (!left && !zero) pad(o, width - total, ' ');
    if (neg) put(o, '-');
    if (!left && zero) pad(o, width - total, '0');
    pad(o, digits - n, '0');
    while (n) put(o, t[--n]);
    if (left) pad(o, width - total, ' ');
}
static int vfmt(out_t *o, const char *fmt, va_list ap) {
    for (; *fmt; fmt++) {
        if (*fmt != '%') { put(o, *fmt); continue; }
        fmt++;
        int left = 0, zero = 0, width = 0, prec = -1, lng = 0;
        for (;; fmt++) { if (*fmt == '-') left = 1; else if (*fmt == '0') zero = 1; else if (*fmt == '+' || *fmt == ' ' || *fmt == '#') { continue; } else break; }
        if (*fmt == '*') { width = va_arg(ap, int); if (width < 0) { left = 1; width = -width; } fmt++; }
        else { while (*fmt >= '0' && *fmt <= '9') width = width * 10 + (*fmt++ - '0'); }
        if (*fmt == '.') { fmt++; prec = 0; if (*fmt == '*') { prec = va_arg(ap, int); fmt++; } else { while (*fmt >= '0' && *fmt <= '9') prec = prec * 10 + (*fmt++ - '0'); } }
        while (*fmt == 'l' || *fmt == 'z' || *fmt == 'j' || *fmt == 't') { lng = 1; fmt++; }
        if (*fmt == 'h') { fmt++; if (*fmt == 'h') fmt++; }
        switch (*fmt) {
        case '%': put(o, '%'); break;
        case 'c': { char c = (char)va_arg(ap, int); if (!left) pad(o, width - 1, ' '); put(o, c); if (left) pad(o, width - 1, ' '); break; }
        case 's': { const char *s = va_arg(ap, const char *); if (!s) s = "(null)"; int l = 0; while (s[l] && (prec < 0 || l < prec)) l++;
                    if (!left) pad(o, width - l, ' '); for (int i = 0; i < l; i++) put(o, s[i]); if (left) pad(o, width - l, ' '); break; }
        case 'd': case 'i': { long v = lng ? va_arg(ap, long) : va_arg(ap, int); number(o, v < 0 ? 0ul - (unsigned long)v : (unsigned long)v, 10, v < 0, width, left, (char)(zero && prec < 0), 0, prec < 0 ? 0 : prec); break; }
        case 'u': { unsigned long v = lng ? va_arg(ap, unsigned long) : va_arg(ap, unsigned); number(o, v, 10, 0, width, left, (char)(zero && prec < 0), 0, prec < 0 ? 0 : prec); break; }
        case 'x': case 'X': { unsigned long v = lng ? va_arg(ap, unsigned long) : va_arg(ap, unsigned); number(o, v, 16, 0, width, left, (char)(zero && prec < 0), *fmt == 'X', prec < 0 ? 0 : prec); break; }
        case 'o': { unsigned long v = lng ? va_arg(ap, unsigned long) : va_arg(ap, unsigned); number(o, v, 8, 0, width, left, (char)zero, 0, 0); break; }
        case 'p': { unsigned long v = (unsigned long)va_arg(ap, void *); put(o, '0'); put(o, 'x'); number(o, v, 16, 0, 0, 0, 0, 0, 0); break; }
        default: put(o, '%'); if (*fmt) put(o, *fmt); else fmt--; break;
        }
    }
    return (int)o->n;
}
int vsnprintf(char *b, size_t n, const char *f, va_list ap) { out_t o = { b, n, 0, 0 }; int r = vfmt(&o, f, ap); if (n) b[o.n < n ? o.n : n - 1] = 0; return r; }
int vfprintf(FILE *f, const char *fmt, va_list ap) { out_t o = { 0, 0, 0, f }; return vfmt(&o, fmt, ap); }
int vprintf(const char *fmt, va_list ap) { return vfprintf(stdout, fmt, ap); }
int printf(const char *fmt, ...) { va_list ap; va_start(ap, fmt); int r = vfprintf(stdout, fmt, ap); va_end(ap); return r; }
int fprintf(FILE *f, const char *fmt, ...) { va_list ap; va_start(ap, fmt); int r = vfprintf(f, fmt, ap); va_end(ap); return r; }
int snprintf(char *b, size_t n, const char *fmt, ...) { va_list ap; va_start(ap, fmt); int r = vsnprintf(b, n, fmt, ap); va_end(ap); return r; }
int sprintf(char *b, const char *fmt, ...) { va_list ap; va_start(ap, fmt); int r = vsnprintf(b, (size_t)-1 >> 1, fmt, ap); va_end(ap); return r; }
void perror(const char *s) { if (s && *s) fprintf(stderr, "%s: ", s); fprintf(stderr, "%s\n", strerror(errno)); }
