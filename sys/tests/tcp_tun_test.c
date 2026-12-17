// SPDX-License-Identifier: BSD-3-Clause
/* Runs net/tcp.c + net/http.c on a TUN device so the other end is the real Linux kernel's TCP. Driven by tests/tcp_interop.py.
 * usage: tcp_tun_test <get PATH | get-chunked | serve-echo | send-close | refused> [loss_pct]  (needs /dev/net/tun and root) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>
#include <fcntl.h>
#include <time.h>
#include <errno.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <net/if.h>
#include <arpa/inet.h>
#include <linux/if_tun.h>
#include "../net/tcp.h"
#include "../net/http.h"
#include "../net/netutil.h"
#include <stdarg.h>
#include "../drivers/blk.h"
#include "../kernel/mfsfs.h"
#include "../kernel/vpk.h"
#include "../kernel/sha256.h"

#define OURS  0x0A4D0002u      /* 10.77.0.2 */
#define LINUX 0x0A4D0001u      /* 10.77.0.1 */
static int tun_fd = -1, loss_pct = 0; static tcp_stack_t st; static u16 ip_id;
void dbg_puts(const char *x) { (void)x; }
unsigned df_test_entropy(void) { static unsigned c = 1; return c++ * 2654435761u; }   /* diskfmt.c in host-test mode asks for one */
u32 net_time_ms(void);
int k_snprintf(char *buf, size_t n, const char *fmt, ...) { va_list ap; va_start(ap, fmt); int r = vsnprintf(buf, n, fmt, ap); va_end(ap); return r; }
static u64 fnv(u64 h, const u8 *p, size_t n) { for (size_t i = 0; i < n; i++) { h ^= p[i]; h *= 1099511628211ull; } return h; }

static u32 now_ms(void *c) { (void)c; struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (u32)(t.tv_sec * 1000 + t.tv_nsec / 1000000); }
u32 net_time_ms(void) { return now_ms(0); }
static int output(void *c, u32 dst, const u8 *seg, u16 len) {
    (void)c;
    if (loss_pct && rand() % 100 < loss_pct) return 0;
    u8 pkt[1600]; memset(pkt, 0, 20);
    pkt[0] = 0x45; wr16(pkt + 2, 20 + len); wr16(pkt + 4, ip_id++); wr16(pkt + 6, 0x4000); pkt[8] = 64; pkt[9] = 6;
    wr32(pkt + 12, OURS); wr32(pkt + 16, dst); wr16(pkt + 10, net_csum_fold(net_csum_add(0, pkt, 20)));
    memcpy(pkt + 20, seg, len);
    return write(tun_fd, pkt, 20 + len) < 0 ? -1 : 0;
}
static u32 local_ip(void *c, u32 d) { (void)c; (void)d; return OURS; }
static void drain(void) {
    u8 pkt[2048]; ssize_t n;
    while ((n = read(tun_fd, pkt, sizeof pkt)) > 0) {
        if (n < 20 || (pkt[0] >> 4) != 4 || pkt[9] != 6) continue;
        if (loss_pct && rand() % 100 < loss_pct) continue;
        u32 ihl = (pkt[0] & 15) * 4; u16 tl = rd16(pkt + 2);
        if (tl > n || ihl > tl) continue;
        tcp_input(&st, rd32(pkt + 12), rd32(pkt + 16), pkt + ihl, (u16)(tl - ihl));
    }
}
static void pump(void *c) { (void)c; drain(); tcp_poll(&st); usleep(300); }

static void wait_go(void) { char b[16]; if (!fgets(b, sizeof b, stdin)) exit(2); }   /* the harness starts its Linux-side server, then says "go" */
static void tun_up(void) {
    tun_fd = open("/dev/net/tun", O_RDWR);
    struct ifreq ifr; memset(&ifr, 0, sizeof ifr); strcpy(ifr.ifr_name, "vtun0"); ifr.ifr_flags = IFF_TUN | IFF_NO_PI;
    if (tun_fd < 0 || ioctl(tun_fd, TUNSETIFF, &ifr) < 0) { perror("tun"); exit(2); }
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in *a = (struct sockaddr_in *)&ifr.ifr_addr; a->sin_family = AF_INET;
    inet_pton(AF_INET, "10.77.0.1", &a->sin_addr); ioctl(s, SIOCSIFADDR, &ifr);
    inet_pton(AF_INET, "255.255.255.0", &a->sin_addr); ioctl(s, SIOCSIFNETMASK, &ifr);
    ioctl(s, SIOCGIFFLAGS, &ifr); ifr.ifr_flags |= IFF_UP | IFF_RUNNING; ioctl(s, SIOCSIFFLAGS, &ifr);
    fcntl(tun_fd, F_SETFL, O_NONBLOCK);
}

/* ---- the full chain: HTTP index + package over TCP -> SHA-256 gate -> .vpk installer -> MFS volume (the code the kernel runs) ---- */
typedef struct { u8 *p; u32 n, cap; } membuf_t;
static int mem_sink(void *c, const u8 *d, u32 n) { membuf_t *b = c; if (b->n + n > b->cap) return 1; memcpy(b->p + b->n, d, n); b->n += n; return 0; }
static u8 *ram; static int rd_ram(blk_dev_t *d, u64 l, u32 n, void *b) { (void)d; memcpy(b, ram + l * 512, (size_t)n * 512); return 0; }
static int wr_ram(blk_dev_t *d, u64 l, u32 n, const void *b) { (void)d; memcpy(ram + l * 512, b, (size_t)n * 512); return 0; }
static int rd_pkg(void *c, u64 off, void *buf, u32 len) { membuf_t *m = c; if (off + len > m->n) return -1; memcpy(buf, m->p + off, len); return (int)len; }
static mfs_t vol; static u8 volbm[MFS_BITMAP_BYTES];
static int scenario_vpkg(const char *name) {
    printf("READY\n"); wait_go();
    membuf_t idx = { malloc(65536), 0, 65535 }; http_resp_t r;
    int rc = http_get(&st, LINUX, 8000, "10.77.0.1", "/x86_64/index", mem_sink, &idx, &r, 30000);
    if (rc || r.status != 200) { printf("RESULT vpkg fail index rc=%d status=%d\n", rc, r.status); return 1; }
    idx.p[idx.n] = 0;
    vpk_ient_t ie;
    if (!vpk_index_find((char *)idx.p, name, &ie)) { printf("RESULT vpkg fail not-in-index\n"); return 1; }
    char path[200]; snprintf(path, sizeof path, "/x86_64/%s", ie.file);
    membuf_t pkg = { malloc(8 << 20), 0, 8 << 20 };
    rc = http_get(&st, LINUX, 8000, "10.77.0.1", path, mem_sink, &pkg, &r, 60000);
    if (rc || r.status != 200 || pkg.n != ie.size) { printf("RESULT vpkg fail download rc=%d status=%d got=%u want=%u\n", rc, r.status, pkg.n, ie.size); return 1; }
    ram = calloc(32768, 512); blk_dev_t d; memset(&d, 0, sizeof d); strcpy(d.name, "ram"); d.sectors = 32768; d.sector_size = 512; d.read = rd_ram; d.write = wr_ram;
    mfs_format(&vol, &d, 0, d.sectors, "t", volbm, NULL); mfs_make_skeleton(&vol);
    u8 want[32]; for (int i = 0; i < 32; i++) { unsigned v; sscanf(ie.sha + 2 * i, "%2x", &v); want[i] = (u8)v; }
    vpk_src_t src = { rd_pkg, &pkg, pkg.n }; vpk_sys_t sys = { "x86_64", "linux-static athena" }; vpk_info_t info; char err[200] = "";
    rc = vpk_install(&vol, &src, want, &sys, &info, err, sizeof err);
    char hx[65] = "-";
    u32 ino; if (mfs_resolve(&vol, 1, "/usr/bin/hello", true, &ino) == 0) {
        sha256_t c; u8 dg[32]; static u8 buf[4096]; int n; u64 off = 0; sha256_init(&c);
        while ((n = mfs_read(&vol, ino, off, buf, sizeof buf)) > 0) { sha256_update(&c, buf, (u32)n); off += (u64)n; }
        sha256_final(&c, dg); sha256_hex(dg, hx);
    }
    printf("RESULT vpkg rc=%d installed=%d pkgbytes=%u binsha=%s retrans=%u\n", rc, vpk_installed(&vol, name, NULL, 0), pkg.n, hx, st.retransmits);
    return rc == 0 ? 0 : 1;
}

typedef struct { u64 h; u32 n; } hs_t;
static int sink(void *c, const u8 *d, u32 n) { hs_t *s = c; s->h = fnv(s->h, d, n); s->n += n; return 0; }

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    if (argc < 2) return 2;
    if (argc > 3) loss_pct = atoi(argv[3]);
    srand(12345);
    tun_up();
    tcp_ops_t ops = { output, now_ms, local_ip, pump, 0 }; tcp_init(&st, &ops);
    const char *sc = argv[1];
    if (!strcmp(sc, "serve-echo")) {                                   /* we listen; Linux client sends, half-closes, expects the data echoed back */
        int l = tcp_listen(&st, 9000);
        printf("READY\n");
        int h = -1; u32 t0 = now_ms(0);
        while (h < 0 && now_ms(0) - t0 < 60000) { pump(0); h = tcp_accept(&st, l); }
        if (h < 0) { printf("RESULT fail accept\n"); return 1; }
        static u8 buf[4096], hold[3 << 20]; u32 got = 0, sent = 0; bool eof = false;
        while (now_ms(0) - t0 < 120000) {
            int n = tcp_read(&st, h, buf, sizeof buf);
            if (n > 0 && got + n <= sizeof hold) { memcpy(hold + got, buf, n); got += n; }
            else if (n == -1) eof = true;
            else if (n < -1) { printf("RESULT fail read %d\n", n); return 1; }
            if (sent < got) { int k = tcp_write(&st, h, hold + sent, got - sent); if (k > 0) sent += k; }
            if (eof && sent == got) break;
            pump(0);
        }
        tcp_flush_close(&st, h, 10000);
        printf("RESULT echo got=%u sent=%u eof=%d fnv=%llu retrans=%u\n", got, sent, eof, (unsigned long long)fnv(14695981039346656037ull, hold, got), st.retransmits);
        return eof && sent == got ? 0 : 1;
    }
    if (!strcmp(sc, "vpkg")) return scenario_vpkg(argc > 2 ? argv[2] : "hello");
    if (!strcmp(sc, "refused")) {
        printf("READY\n"); wait_go();
        int rc = tcp_connect_wait(&st, LINUX, 9999, 10000);
        printf("RESULT refused rc=%d\n", rc);
        return rc == TCP_E_REFUSED ? 0 : 1;
    }
    if (!strcmp(sc, "send-close")) {                                    /* we connect, send N bytes, close first; Linux must see all bytes and a clean EOF */
        printf("READY\n"); wait_go();
        int h = tcp_connect_wait(&st, LINUX, 8001, 10000);
        if (h < 0) { printf("RESULT fail connect %d\n", h); return 1; }
        u32 n = argc > 2 ? (u32)atoi(argv[2]) : 100000; u8 *b = malloc(n); for (u32 i = 0; i < n; i++) b[i] = (u8)(i * 31 + 7);
        int w = tcp_write_all(&st, h, b, n, 60000);
        tcp_flush_close(&st, h, 20000);
        printf("RESULT send-close wrote=%d retrans=%u fnv=%llu\n", w, st.retransmits, (unsigned long long)fnv(14695981039346656037ull, b, n));
        return w == (int)n ? 0 : 1;
    }
    /* get <path>: HTTP GET from the Python server on the Linux side */
    printf("READY\n"); wait_go();
    hs_t hs = { 14695981039346656037ull, 0 }; http_resp_t r;
    int rc = http_get(&st, LINUX, 8000, "10.77.0.1", argc > 2 && argv[2][0] == '/' ? argv[2] : "/big.bin", sink, &hs, &r, 120000);
    printf("RESULT get rc=%d status=%d bytes=%u fnv=%llu retrans=%u chunked=%d\n", rc, r.status, hs.n, (unsigned long long)hs.h, st.retransmits, r.chunked);
    return rc == 0 ? 0 : 1;
}
