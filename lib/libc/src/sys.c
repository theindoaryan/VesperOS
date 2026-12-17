// SPDX-License-Identifier: BSD-3-Clause
// POSIX wrappers: one syscall each, errno on failure
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <string.h>
#include <stdarg.h>
#include <stdlib.h>
#include <signal.h>
#include <time.h>
#include <termios.h>
#include <dirent.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <sys/ioctl.h>
#include <sys/utsname.h>
#include <sys/mman.h>
#include <agni.h>
#include <sys/sysinfo.h>

int errno;
char **environ;
long __syscall(long, long, long, long, long, long, long);
static long ret(long r) { if (r < 0 && r > -4096) { errno = (int)-r; return -1; } return r; }
#define SC(n, a, b, c, d, e, f) ret(__syscall(n, (long)(a), (long)(b), (long)(c), (long)(d), (long)(e), (long)(f)))

ssize_t read(int fd, void *b, size_t n) { return SC(0, fd, b, n, 0, 0, 0); }
ssize_t write(int fd, const void *b, size_t n) { return SC(1, fd, b, n, 0, 0, 0); }
int open(const char *p, int fl, ...) { va_list ap; va_start(ap, fl); unsigned m = (fl & O_CREAT) ? va_arg(ap, unsigned) : 0; va_end(ap); return (int)SC(2, p, fl, m, 0, 0, 0); }
int close(int fd) { return (int)SC(3, fd, 0, 0, 0, 0, 0); }
int stat(const char *p, struct stat *s) { return (int)SC(4, p, s, 0, 0, 0, 0); }
int fstat(int fd, struct stat *s) { return (int)SC(5, fd, s, 0, 0, 0, 0); }
int lstat(const char *p, struct stat *s) { return (int)SC(6, p, s, 0, 0, 0, 0); }
off_t lseek(int fd, off_t o, int w) { return SC(8, fd, o, w, 0, 0, 0); }
void *mmap(void *a, size_t l, int p, int f, int fd, long o) { long r = __syscall(9, (long)a, (long)l, p, f, fd, o); return (r < 0 && r > -4096) ? MAP_FAILED : (void *)r; }
int munmap(void *a, size_t l) { return (int)SC(11, a, l, 0, 0, 0, 0); }
void *__brk(void *a) { return (void *)__syscall(12, (long)a, 0, 0, 0, 0, 0); }
int ioctl(int fd, unsigned long rq, ...) { va_list ap; va_start(ap, rq); void *a = va_arg(ap, void *); va_end(ap); return (int)SC(16, fd, rq, a, 0, 0, 0); }
int access(const char *p, int m) { return (int)SC(21, p, m, 0, 0, 0, 0); }
int pipe(int f[2]) { return (int)SC(22, f, 0, 0, 0, 0, 0); }
int dup(int fd) { return (int)SC(32, fd, 0, 0, 0, 0, 0); }
int dup2(int a, int b) { return (int)SC(33, a, b, 0, 0, 0, 0); }
int nanosleep(const struct timespec *r, struct timespec *m) { return (int)SC(35, r, m, 0, 0, 0, 0); }
pid_t getpid(void) { return (pid_t)__syscall(39, 0, 0, 0, 0, 0, 0); }
pid_t fork(void) { return (pid_t)SC(57, 0, 0, 0, 0, 0, 0); }
int execve(const char *p, char *const a[], char *const e[]) { return (int)SC(59, p, a, e, 0, 0, 0); }
int execv(const char *p, char *const a[]) { return execve(p, a, environ); }
void _exit(int c) { for (;;) __syscall(231, c, 0, 0, 0, 0, 0); }
void _Exit(int c) { _exit(c); }
pid_t wait4(pid_t p, int *st, int o, void *ru) { return (pid_t)SC(61, p, st, o, ru, 0, 0); }
pid_t waitpid(pid_t p, int *st, int o) { return wait4(p, st, o, 0); }
pid_t wait(int *st) { return wait4(-1, st, 0, 0); }
int kill(int p, int s) { return (int)SC(62, p, s, 0, 0, 0, 0); }
int uname(struct utsname *u) { return (int)SC(63, u, 0, 0, 0, 0, 0); }
char *getcwd(char *b, size_t n) { long r = SC(79, b, n, 0, 0, 0, 0); return r < 0 ? 0 : b; }
int chdir(const char *p) { return (int)SC(80, p, 0, 0, 0, 0, 0); }
int rename(const char *a, const char *b) { return (int)SC(82, a, b, 0, 0, 0, 0); }
int mkdir(const char *p, mode_t m) { return (int)SC(83, p, m, 0, 0, 0, 0); }
int rmdir(const char *p) { return (int)SC(84, p, 0, 0, 0, 0, 0); }
int unlink(const char *p) { return (int)SC(87, p, 0, 0, 0, 0, 0); }
uid_t getuid(void) { return (uid_t)__syscall(102, 0, 0, 0, 0, 0, 0); }
pid_t getppid(void) { return (pid_t)__syscall(110, 0, 0, 0, 0, 0, 0); }
int sysinfo(struct sysinfo *i) { return (int)SC(99, i, 0, 0, 0, 0, 0); }
int clock_gettime(int c, struct timespec *t) { return (int)SC(228, c, t, 0, 0, 0, 0); }
time_t time(time_t *t) { struct timespec ts; if (clock_gettime(CLOCK_REALTIME, &ts)) return -1; if (t) *t = ts.tv_sec; return ts.tv_sec; }
unsigned sleep(unsigned s) { struct timespec t = { (long)s, 0 }; nanosleep(&t, 0); return 0; }
long agni(int op, ...) { va_list ap; va_start(ap, op); long a = va_arg(ap, long), b = va_arg(ap, long), c = va_arg(ap, long); va_end(ap); return SC(0x1000, op, a, b, c, 0, 0); }
int setuid(uid_t u) { return (int)SC(105, u, 0, 0, 0, 0, 0); }
int setgid(gid_t g) { return (int)SC(106, g, 0, 0, 0, 0, 0); }

int isatty(int fd) { struct termios t; return tcgetattr(fd, &t) == 0; }
int tcgetattr(int fd, struct termios *t) { return ioctl(fd, TCGETS, t); }
int tcsetattr(int fd, int how, const struct termios *t) { return ioctl(fd, TCSETS + how, t); }

int execvp(const char *file, char *const argv[]) {
    if (strchr(file, '/')) return execve(file, argv, environ);
    const char *path = getenv("PATH"); if (!path) path = "/bin:/usr/bin:/sbin:/usr/sbin";
    char buf[512]; int saved = ENOENT;
    while (*path) {
        size_t n = 0; while (path[n] && path[n] != ':') n++;
        if (n + strlen(file) + 2 < sizeof buf) { memcpy(buf, path, n); buf[n] = '/'; strcpy(buf + n + 1, file); execve(buf, argv, environ); if (errno != ENOENT) saved = errno; }
        path += n; if (*path == ':') path++;
    }
    errno = saved; return -1;
}

struct __DIR { int fd, pos, len; char buf[2048]; struct dirent ent; };
DIR *opendir(const char *p) {
    int fd = open(p, O_RDONLY | O_DIRECTORY); if (fd < 0) return 0;
    DIR *d = malloc(sizeof *d); if (!d) { close(fd); errno = ENOMEM; return 0; }
    d->fd = fd; d->pos = d->len = 0; return d;
}
struct dirent *readdir(DIR *d) {      // getdents64 records: ino(8) off(8) reclen(2) type(1) name
    if (d->pos >= d->len) { long n = SC(217, d->fd, d->buf, sizeof d->buf, 0, 0, 0); if (n <= 0) return 0; d->len = (int)n; d->pos = 0; }
    unsigned char *r = (unsigned char *)d->buf + d->pos;
    unsigned short reclen = (unsigned short)(r[16] | (r[17] << 8));
    d->ent.d_ino = *(unsigned long *)r; d->ent.d_reclen = reclen; d->ent.d_type = r[18];
    size_t i = 0; while (i < 255 && r[19 + i]) { d->ent.d_name[i] = (char)r[19 + i]; i++; }
    d->ent.d_name[i] = 0; d->pos += reclen; return &d->ent;
}
int closedir(DIR *d) { int r = close(d->fd); free(d); return r; }

/* ---- sockets (TCP over IPv4): Linux syscall numbers 41 socket, 42 connect, 44 sendto, 45 recvfrom, 48 shutdown; the DNS lookup is Agni op 9 */
#include <sys/socket.h>
int socket(int d, int t, int p) { return (int)SC(41, d, t, p, 0, 0, 0); }
int connect(int fd, const struct sockaddr *a, socklen_t l) { return (int)SC(42, fd, a, l, 0, 0, 0); }
ssize_t send(int fd, const void *b, size_t n, int fl) { return (ssize_t)SC(44, fd, b, n, fl, 0, 0); }
ssize_t recv(int fd, void *b, size_t n, int fl) { return (ssize_t)SC(45, fd, b, n, fl, 0, 0); }
int shutdown(int fd, int how) { return (int)SC(48, fd, how, 0, 0, 0, 0); }
int vesper_resolve(const char *name, uint32_t *ip) { return (int)SC(0x1000, 9, name, ip, 0, 0, 0) == 0 ? 0 : -1; }
