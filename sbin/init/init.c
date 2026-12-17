// SPDX-License-Identifier: BSD-3-Clause
// Agni init: PID 1. The settings are the ones /sbin/init always read from /etc/agni/rc.conf:
//   name="value"   # comment      <service>_enable_init="TRUE"  starts a kernel service (a '_' in the name is a '-')   hostname=   verbose_boot_enable_init=
// Then it keeps one login shell alive on every virtual terminal (/dev/tty1 ..), the way getty/init do, and reaps orphans.
#include <stdio.h>
#include <time.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <sys/wait.h>
#include <agni.h>

#define MAXKV 64
static struct { char k[48], v[96]; } kv[MAXKV];
static int nkv;
static int verbose = 1;

static int truthy(const char *s) { return !strcmp(s, "TRUE") || !strcmp(s, "YES") || !strcmp(s, "ON") || !strcmp(s, "1") || !strcmp(s, "true") || !strcmp(s, "yes") || !strcmp(s, "on"); }
static const char *get(const char *k) { for (int i = 0; i < nkv; i++) if (!strcmp(kv[i].k, k)) return kv[i].v; return 0; }

static int load_conf(const char *path) {
    FILE *f = fopen(path, "r"); if (!f) return -1;
    char line[256];
    while (fgets(line, sizeof line, f) && nkv < MAXKV) {
        char *p = line; while (*p == ' ' || *p == '\t') p++;
        if (*p == '#' || *p == '\n' || !*p) continue;
        char *eq = strchr(p, '='); if (!eq) continue;
        *eq = 0; char *v = eq + 1;
        size_t kl = strlen(p); while (kl && (p[kl - 1] == ' ' || p[kl - 1] == '\t')) p[--kl] = 0;
        if (*v == '"') { v++; char *q = strchr(v, '"'); if (q) *q = 0; }
        else { char *h = strchr(v, '#'); if (h) *h = 0; size_t n = strlen(v); while (n && (v[n - 1] == ' ' || v[n - 1] == '\n' || v[n - 1] == '\t')) v[--n] = 0; }
        if (strlen(p) < sizeof kv[0].k && strlen(v) < sizeof kv[0].v) { strcpy(kv[nkv].k, p); strcpy(kv[nkv].v, v); nkv++; }
    }
    fclose(f); return 0;
}
// Boot output, FreeBSD rc style. White is plain information, green is something that worked, red is something that failed.
#define WHITE "\033[0;97m"
#define GREEN "\033[0;92m"
#define RED   "\033[0;91m"
#define RESET "\033[0m"
static void worked(const char *msg) { if (verbose) printf(GREEN "%s" RESET "\n", msg); }
static void failed(const char *msg) { printf(RED "%s" RESET "\n", msg); }           // never hidden, not even when verbose_boot is off
// "Starting hespernetd: done" or "Starting hespernetd: FAILED"; a service step is always shown
static void step(const char *what, int ok) { printf(WHITE "%s: " RESET "%s%s" RESET "\n", what, ok ? GREEN : RED, ok ? "done" : "FAILED"); }

static void start_services(void) {
    for (int i = 0; i < nkv; i++) {
        size_t kl = strlen(kv[i].k);
        if (kl <= 12 || strcmp(kv[i].k + kl - 12, "_enable_init")) continue;
        char name[48]; memcpy(name, kv[i].k, kl - 12); name[kl - 12] = 0;
        if (!strcmp(name, "verbose_boot") || !strcmp(name, "welcome_art")) continue;     // console settings, not services
        for (char *c = name; *c; c++) if (*c == '_') *c = '-';
        char msg[96];
        if (!truthy(kv[i].v)) { continue; }
        long r = agni(AGNI_SVC_START, (long)name);
        snprintf(msg, sizeof msg, "Starting %s", name);
        step(msg, r >= 0);
    }
}

static pid_t spawn_login(int vt) {
    pid_t p = fork();
    if (p) return p;
    char tty[24]; snprintf(tty, sizeof tty, "/dev/tty%d", vt);
    setenv("PATH", "/bin:/sbin:/usr/bin:/usr/sbin", 1); setenv("TERM", "vesper", 1);
    close(0); close(1); close(2);
    int fd = open(tty, O_RDWR); if (fd < 0) _exit(127);
    dup2(fd, 0); dup2(fd, 1); if (fd > 1) close(fd); dup2(0, 2);
    char *av[] = { "login", 0 };
    execve("/usr/bin/login", av, environ);
    _exit(127);
}

// /etc/ttys, FreeBSD style: one terminal per line, "<name> on|off". Terminals marked on get a login shell that init restarts when it exits.
#define MAXTTY 8
static struct { int vt; int on; pid_t pid; time_t started; int fast; } tt[MAXTTY];
static int ntt;
static void load_ttys(void) {
    FILE *f = fopen("/etc/ttys", "r"); char l[80];
    if (f) {
        while (fgets(l, sizeof l, f) && ntt < MAXTTY) {
            char *p = l; while (*p == ' ' || *p == '\t') p++;
            if (strncmp(p, "tty", 3) || p[3] < '1' || p[3] > '4') continue;                // only /dev/tty1..tty4 exist
            char *st = p + 4; while (*st == ' ' || *st == '\t') st++;
            tt[ntt].vt = p[3] - '0'; tt[ntt].on = !strncmp(st, "on", 2); ntt++;
        }
        fclose(f);
    }
    if (!ntt) for (int v = 1; v <= 4; v++) { tt[ntt].vt = v; tt[ntt].on = 1; ntt++; }        // no file: the four terminals, all on
}
static void respawn(int i, int status) {
    time_t now = time(0);
    if (now - tt[i].started < 10) { if (++tt[i].fast >= 5) {
        printf(RED "init: login on tty%d is exiting too fast (exit status %d%s), waiting 30 seconds\n" RESET, tt[i].vt, (status >> 8) & 0xff,
               ((status >> 8) & 0xff) == 127 ? ": cannot open the terminal or start /usr/bin/login" : "");
        sleep(30); tt[i].fast = 0; } }
    else tt[i].fast = 0;
    tt[i].started = time(0); tt[i].pid = spawn_login(tt[i].vt);
}

int main(void) {
    if (getpid() != 1) { fprintf(stderr, "init: must run as PID 1\n"); return 1; }
    int have = load_conf("/etc/agni/rc.conf") == 0;
    const char *vb = get("verbose_boot_enable_init"); if (vb && !truthy(vb)) verbose = 0;
    printf(WHITE "\nAgni: multi-user startup, VesperOS 1 \"Aether\" (kernel 0.1)\n" RESET);
    if (have) worked("/etc/agni/rc.conf loaded"); else failed("no /etc/agni/rc.conf: using the built-in defaults");
    const char *hn = get("hostname"); char host[48];
    if (hn) { snprintf(host, sizeof host, "%s", hn); agni(AGNI_HOSTNAME, (long)host, 1); }
    start_services();
    agni(AGNI_BOOTDONE, 0, 0);
    const char *art = get("welcome_art_enable_init");
    if (!art || truthy(art)) printf(WHITE "\n   *  VesperOS 1 \"Aether\"  *\n" RESET);

    load_ttys();
    for (int i = 0; i < ntt; i++) if (tt[i].on) { tt[i].started = time(0); tt[i].pid = spawn_login(tt[i].vt); }
    for (;;) {                                              // PID 1 never exits: restart a login that ended, reap anything that was re-parented to us
        int st; pid_t p = wait(&st);
        if (p < 0) { sleep(1); continue; }
        for (int i = 0; i < ntt; i++) if (tt[i].on && tt[i].pid == p) respawn(i, st);
    }
}
