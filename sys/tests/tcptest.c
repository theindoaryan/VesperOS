// SPDX-License-Identifier: BSD-3-Clause
/* TCP stack tests: two stacks over a simulated wire (latency, loss, duplication, reordering) on a virtual clock.
 * Build/run: make test-tcp. (tests/tcp_tun_test.c + tcp_interop.py test the same code against the real Linux kernel.) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "../net/tcp.h"
#include "../net/netutil.h"

static int n_pass, n_fail;
static void check(int ok, const char *w, int line) { if (ok) n_pass++; else { n_fail++; printf("  FAIL (line %d): %s\n", line, w); } }
#define CHECK(c) check((c), #c, __LINE__)

#define IPA 0x0A000001u
#define IPB 0x0A000002u

/* ---------------------------------------------------------------- the world */
typedef struct { u32 at; int to; u8 data[1600]; u16 len; u32 src, dst; } pkt_t;
#define MAXQ 4096
static pkt_t q[MAXQ]; static int nq;
static u32 vt;                                  /* virtual time, ms */
static tcp_stack_t A, B;
static struct { int loss_pct, dup_pct, reorder_pct; u32 latency, jitter; int drop_syn_n; int drop_all; int drop_acks_from_b; } net;
static u32 rs = 0x12345;
static u32 rnd(void) { rs = rs * 1664525u + 1013904223u; return rs >> 8; }
static u32 pkts_a2b, pkts_b2a;
static FILE *synlog;

static void enqueue(int to, u32 src, u32 dst, const u8 *seg, u16 len) {
    if (net.drop_all) return;
    if (net.drop_syn_n > 0 && (seg[13] & 0x02) && !(seg[13] & 0x10)) { net.drop_syn_n--; return; }
    if (net.drop_acks_from_b && to == 0 && len == 20 && seg[13] == 0x10) return;
    if ((int)(rnd() % 100) < net.loss_pct) return;
    int copies = ((int)(rnd() % 100) < net.dup_pct) ? 2 : 1;
    for (int c = 0; c < copies && nq < MAXQ; c++) {
        pkt_t *p = &q[nq++];
        p->to = to; p->src = src; p->dst = dst; p->len = len; memcpy(p->data, seg, len);
        p->at = vt + net.latency + (net.jitter ? rnd() % net.jitter : 0) + (((int)(rnd() % 100) < net.reorder_pct) ? 5 + rnd() % 40 : 0);
    }
}
static int out_a(void *c, u32 dst, const u8 *seg, u16 len) { (void)c; pkts_a2b++; if (synlog && (seg[13] & 2) && !(seg[13] & 0x10)) { for (int i = 0; i < len; i++) fprintf(synlog, "%02x", seg[i]); fprintf(synlog, "\n"); } enqueue(1, IPA, dst, seg, len); return 0; }
static int out_b(void *c, u32 dst, const u8 *seg, u16 len) { (void)c; pkts_b2a++; enqueue(0, IPB, dst, seg, len); return 0; }
static u32 now_ms(void *c) { (void)c; return vt; }
static u32 lip_a(void *c, u32 d) { (void)c; (void)d; return IPA; }
static u32 lip_b(void *c, u32 d) { (void)c; (void)d; return IPB; }
static void step(void);
static void pump(void *c) { (void)c; step(); }
static void world_init(void) {
    memset(q, 0, sizeof q); nq = 0; vt = 100000; memset(&net, 0, sizeof net); pkts_a2b = pkts_b2a = 0;
    tcp_ops_t oa = { out_a, now_ms, lip_a, pump, 0 }, ob = { out_b, now_ms, lip_b, pump, 0 };
    tcp_init(&A, &oa); tcp_init(&B, &ob);
}
static void deliver_due(void) {
    for (;;) {                                  /* earliest due packet first; equal times keep their sending order (a real wire is FIFO) */
        int best = -1;
        for (int i = 0; i < nq; i++) if ((s32)(q[i].at - vt) <= 0 && (best < 0 || (s32)(q[i].at - q[best].at) < 0)) best = i;
        if (best < 0) return;
        pkt_t p = q[best]; memmove(&q[best], &q[best + 1], (size_t)(nq - best - 1) * sizeof(pkt_t)); nq--;
        if (p.to == 1) tcp_input(&B, p.src, p.dst, p.data, p.len); else tcp_input(&A, p.src, p.dst, p.data, p.len);
    }
}
static void (*world_hook)(void);
static void step(void) { vt++; deliver_due(); tcp_poll(&A); tcp_poll(&B); if (world_hook) world_hook(); }
static void run_ms(u32 ms) { while (ms--) step(); }
static int all_idle(void) { for (int i = 0; i < TCP_MAX_SOCKS; i++) { if (A.socks[i].used && A.socks[i].state != TCP_LISTEN) return 0; if (B.socks[i].used && B.socks[i].state != TCP_LISTEN) return 0; } return 1; }

static void fill(u8 *b, u32 n, u32 seed) { u32 x = seed * 2654435761u + 1; for (u32 i = 0; i < n; i++) { x = x * 1103515245u + 12345u; b[i] = (u8)(x >> 16); } }

/* establish a connection A -> B:80, return handles */
static int connect_pair(int *ha, int *hb) {
    int l = tcp_listen(&B, 80);
    *ha = tcp_connect(&A, IPB, 80);
    for (int i = 0; i < 20000 && !(tcp_connected(&A, *ha) && (*hb = tcp_accept(&B, l)) >= 0); i++) step();
    return l;
}

/* move `n` bytes A->B and `m` bytes B->A simultaneously; verifies both streams */
static int transfer(int ha, int hb, u32 n, u32 m, u32 limit_ms) {
    u8 *sa = malloc(n ? n : 1), *sb = malloc(m ? m : 1), *ra = malloc(n ? n : 1), *rb = malloc(m ? m : 1);
    fill(sa, n, 1); fill(sb, m, 2);
    u32 wa = 0, wb = 0, ga = 0, gb = 0; u32 t0 = vt; u8 tmp[4096]; int ok = 1;
    while ((ga < n || gb < m) && vt - t0 < limit_ms) {
        if (wa < n) { int k = tcp_write(&A, ha, sa + wa, n - wa); if (k > 0) wa += k; }
        if (wb < m) { int k = tcp_write(&B, hb, sb + wb, m - wb); if (k > 0) wb += k; }
        int k; while ((k = tcp_read(&B, hb, tmp, sizeof tmp)) > 0) { if (ga + k <= n) memcpy(ra + ga, tmp, k); ga += k; }
        while ((k = tcp_read(&A, ha, tmp, sizeof tmp)) > 0) { if (gb + k <= m) memcpy(rb + gb, tmp, k); gb += k; }
        step();
    }
    if (ga != n || gb != m || memcmp(sa, ra, n) || memcmp(sb, rb, m)) ok = 0;
    free(sa); free(sb); free(ra); free(rb);
    return ok;
}

/* ================================================================== tests */
static void test_handshake(void) {
    printf("[handshake / MSS / header format]\n");
    world_init(); net.latency = 5; synlog = fopen("/tmp/tcp-syn.hex", "w");
    int ha, hb; connect_pair(&ha, &hb);
    fclose(synlog); synlog = NULL;
    CHECK(tcp_state(&A, ha) == TCP_ESTABLISHED && tcp_state(&B, hb) == TCP_ESTABLISHED);
    CHECK(A.socks[ha].mss == 1460 && B.socks[hb].mss == 1460);
    CHECK(A.socks[ha].snd_una == A.socks[ha].snd_nxt && A.socks[ha].snd_una == A.socks[ha].iss + 1);
    CHECK(B.socks[hb].rcv_nxt == A.socks[ha].snd_nxt && A.socks[ha].rcv_nxt == B.socks[hb].snd_nxt);
    CHECK(A.bad_csum == 0 && B.bad_csum == 0);
    tcp_flush_close(&A, ha, 3000); tcp_flush_close(&B, hb, 3000);
    run_ms(5000);
}

static void test_bulk(void) {
    printf("[bulk transfer, both directions]\n");
    world_init(); net.latency = 10;
    int ha, hb; connect_pair(&ha, &hb);
    u32 t0 = vt;
    CHECK(transfer(ha, hb, 1000000, 700000, 60000));
    u32 el = vt - t0;
    printf("  1.7 MB over a 20 ms RTT link in %u ms (virtual), %u/%u segments, %u retransmits\n", el, pkts_a2b, pkts_b2a, A.retransmits + B.retransmits);
    CHECK(el < 20000);
    CHECK(A.retransmits + B.retransmits == 0);                      /* clean link: nothing may be retransmitted */
    tcp_close(&A, ha); tcp_close(&B, hb);
    run_ms(10000);
    CHECK(all_idle());
}

static void test_sequence_wrap(void) {
    printf("[sequence number wrap-around]\n");
    world_init(); net.latency = 3;
    A.isn_counter = (u32)(0u - 64000u - vt * 250u - 3000u);       /* ISS lands 3000 bytes before 2^32 */
    B.isn_counter = (u32)(0u - 64000u - (vt + 10u) * 250u - 1000u);   /* B allocates its ISS a few ms later, when the SYN arrives */
    int ha, hb; connect_pair(&ha, &hb);
    CHECK(A.socks[ha].iss > 0xFFFF0000u && B.socks[hb].iss > 0xFFFF0000u);
    CHECK(transfer(ha, hb, 200000, 200000, 30000));
    CHECK(A.socks[ha].snd_nxt < 0x10000000u);                       /* it really wrapped */
    tcp_close(&A, ha); tcp_close(&B, hb); run_ms(6000); CHECK(all_idle());
}

static void test_lossy(void) {
    printf("[5%% loss, 3%% duplication, 15%% reordering, jitter]\n");
    for (int seed = 1; seed <= 3; seed++) {
        world_init(); rs = seed * 7919; net.latency = 15; net.jitter = 10; net.loss_pct = 5; net.dup_pct = 3; net.reorder_pct = 15;
        int ha, hb; connect_pair(&ha, &hb);
        CHECK(tcp_connected(&A, ha));
        u32 t0 = vt;
        CHECK(transfer(ha, hb, 300000, 200000, 600000));
        printf("  seed %d: 500 KB in %u ms virtual, %u retransmits, %u out-of-order dropped\n", seed, vt - t0, A.retransmits + B.retransmits, A.dropped_ooo + B.dropped_ooo);
        CHECK(A.retransmits + B.retransmits > 0);
        tcp_close(&A, ha); tcp_close(&B, hb); run_ms(120000); CHECK(all_idle());
    }
}

static void test_close_orders(void) {
    printf("[graceful close: client first, server first, simultaneous]\n");
    for (int mode = 0; mode < 3; mode++) {
        world_init(); net.latency = 8;
        int ha, hb; int l = connect_pair(&ha, &hb);
        char msg[] = "last words"; char buf[64];
        CHECK(tcp_write(&A, ha, msg, 10) == 10);
        CHECK(tcp_write(&B, hb, msg, 10) == 10);
        if (mode == 0) { tcp_close(&A, ha); run_ms(100); CHECK(tcp_state(&B, hb) == TCP_CLOSE_WAIT); CHECK(tcp_read(&B, hb, buf, 64) == 10 && !memcmp(buf, msg, 10)); CHECK(tcp_read(&B, hb, buf, 64) == -1); tcp_close(&B, hb); }
        if (mode == 1) { tcp_close(&B, hb); run_ms(100); CHECK(tcp_state(&A, ha) == TCP_CLOSE_WAIT); CHECK(tcp_read(&A, ha, buf, 64) == 10); CHECK(tcp_read(&A, ha, buf, 64) == -1); tcp_close(&A, ha); }
        if (mode == 2) { tcp_close(&A, ha); tcp_close(&B, hb); }
        run_ms(1);
        run_ms(8000);
        CHECK(tcp_state(&A, ha) == TCP_CLOSED && tcp_state(&B, hb) == TCP_CLOSED);
        tcp_close(&B, l);
        run_ms(3000); CHECK(all_idle());
    }
}

static void test_refused_and_timeout(void) {
    printf("[refused, SYN loss, dead peer]\n");
    world_init(); net.latency = 4;
    int h = tcp_connect(&A, IPB, 9999);                                 /* nobody listens: B answers with RST */
    run_ms(200);
    CHECK(tcp_error(&A, h) == TCP_E_REFUSED && tcp_state(&A, h) == TCP_CLOSED);
    CHECK(B.resets_sent == 1);
    tcp_close(&A, h);

    world_init(); net.latency = 4; net.drop_syn_n = 2;                  /* first two SYNs lost: connects after backoff (1 s + 2 s) */
    tcp_listen(&B, 80);
    u32 t0 = vt; h = tcp_connect_wait(&A, IPB, 80, 20000);
    CHECK(h >= 0 && vt - t0 > 2900 && vt - t0 < 3500);

    world_init(); net.drop_all = 1;                                     /* dead peer */
    t0 = vt; h = tcp_connect_wait(&A, IPB, 80, 200000);
    CHECK(h == TCP_E_TIMEDOUT);
    CHECK(vt - t0 > 30000 && vt - t0 < 100000);                         /* exponential backoff, about a minute: not instant, not forever */
    CHECK(all_idle());
}

static void test_zero_window(void) {
    printf("[zero window: receiver stalls, then resumes; lost window update]\n");
    for (int variant = 0; variant < 2; variant++) {
        world_init(); net.latency = 6;
        int ha, hb; connect_pair(&ha, &hb);
        u32 total = 150000; u8 *src = malloc(total), *dst = malloc(total); fill(src, total, 9);
        u32 wr = 0, rd = 0;
        for (int i = 0; i < 3000; i++) { int k = tcp_write(&A, ha, src + wr, total - wr); if (k > 0) wr += k; step(); }   /* B reads nothing */
        CHECK(wr <= TCP_TXBUF + TCP_RXBUF + 1460 && wr >= TCP_RXBUF);       /* buffers full on both ends, writer sees back-pressure */
        CHECK(B.socks[hb].rx_count >= TCP_RXBUF - 1460 && A.socks[ha].snd_wnd == 0);   /* receiver offers no sliver smaller than one segment */
        if (variant == 1) net.drop_acks_from_b = 1;                         /* the window update B sends once it reads is lost */
        u8 tmp[4096]; int k;
        for (int i = 0; i < 40; i++) { if ((k = tcp_read(&B, hb, tmp, sizeof tmp)) > 0) { memcpy(dst + rd, tmp, k); rd += k; } step(); }
        if (variant == 1) { run_ms(3000); net.drop_acks_from_b = 0; }       /* ... the sender must find out by probing */
        u32 t0 = vt;
        while (rd < total && vt - t0 < 120000) {
            if (wr < total) { k = tcp_write(&A, ha, src + wr, total - wr); if (k > 0) wr += k; }
            while ((k = tcp_read(&B, hb, tmp, sizeof tmp)) > 0) { memcpy(dst + rd, tmp, k); rd += k; }
            step();
        }
        CHECK(rd == total && !memcmp(src, dst, total));
        free(src); free(dst);
        tcp_close(&A, ha); tcp_close(&B, hb); run_ms(8000); CHECK(all_idle());
    }
}

static u16 csum(u32 s, u32 d, const u8 *seg, u16 len) { u8 p[12]; wr32(p, s); wr32(p + 4, d); p[8] = 0; p[9] = 6; wr16(p + 10, len); return net_csum_fold(net_csum_add(net_csum_add(0, p, 12), seg, len)); }
static void inject(tcp_stack_t *to, u32 src, u32 dst, u16 sp, u16 dp, u32 seq, u32 ack, u8 flags, const u8 *data, u16 dl, int badsum) {
    u8 seg[100]; memset(seg, 0, sizeof seg);
    wr16(seg, sp); wr16(seg + 2, dp); wr32(seg + 4, seq); wr32(seg + 8, ack); seg[12] = 0x50; seg[13] = flags; wr16(seg + 14, 8000);
    if (dl) memcpy(seg + 20, data, dl);
    u16 len = 20 + dl; wr16(seg + 16, 0); wr16(seg + 16, csum(src, dst, seg, len)); if (badsum) seg[16] ^= 0x55;
    tcp_input(to, src, dst, seg, len);
}
static void test_hostile(void) {
    printf("[bad checksum, wrong port, out-of-window RST, valid RST]\n");
    world_init(); net.latency = 3;
    int ha, hb; connect_pair(&ha, &hb);
    tcp_sock_t *sb = &B.socks[hb];
    u32 rn = sb->rcv_nxt, in = A.segs_in;
    inject(&B, IPA, IPB, sb->rport, sb->lport, rn, sb->snd_nxt, 0x10 | 0x08, (const u8 *)"evil", 4, 1);      /* bad checksum */
    CHECK(B.bad_csum == 1 && sb->rcv_nxt == rn && sb->rx_count == 0);
    inject(&B, IPA, IPB, sb->rport, sb->lport, rn + 0x40000000u, sb->snd_nxt, 0x04, NULL, 0, 0);             /* RST far outside the window */
    CHECK(sb->state == TCP_ESTABLISHED);
    inject(&B, IPA, IPB, sb->rport, 4444, 5, 5, 0x10, NULL, 0, 0);                                           /* nobody on that port: gets an RST back */
    tcp_poll(&B); run_ms(20); CHECK(B.resets_sent == 1);
    inject(&B, IPA, IPB, sb->rport, sb->lport, rn, sb->snd_nxt, 0x04, NULL, 0, 0);                           /* a valid RST tears the connection down */
    CHECK(tcp_state(&B, hb) == TCP_CLOSED && tcp_error(&B, hb) == TCP_E_RESET);
    CHECK(tcp_read(&B, hb, (char[4]){0}, 4) == TCP_E_RESET);
    (void)in;
}

static void test_many(void) {
    printf("[several simultaneous connections]\n");
    world_init(); net.latency = 5;
    int l = tcp_listen(&B, 8080); int ha[3], hb[3];
    for (int i = 0; i < 3; i++) ha[i] = tcp_connect(&A, IPB, 8080);
    for (int i = 0; i < 3; i++) { hb[i] = -1; for (int t = 0; t < 5000 && hb[i] < 0; t++) { step(); hb[i] = tcp_accept(&B, l); } }
    CHECK(hb[0] >= 0 && hb[1] >= 0 && hb[2] >= 0 && hb[0] != hb[1] && hb[1] != hb[2]);
    CHECK(A.socks[ha[0]].lport != A.socks[ha[1]].lport);
    for (int i = 0; i < 3; i++) { char m[24]; snprintf(m, sizeof m, "conn-%d", i); tcp_write(&A, ha[i], m, 6); }
    run_ms(200);
    for (int j = 0; j < 3; j++) {                                      /* accept order is completion order: match each server socket to its client by port */
        int i = -1; for (int k = 0; k < 3; k++) if (A.socks[ha[k]].lport == B.socks[hb[j]].rport) i = k;
        char b[16] = {0}; int n = tcp_read(&B, hb[j], b, 15); CHECK(n == 6 && i >= 0);
        char m[24]; snprintf(m, sizeof m, "conn-%d", i); CHECK(!memcmp(b, m, 6));
    }
    for (int i = 0; i < 3; i++) { tcp_close(&A, ha[i]); tcp_close(&B, hb[i]); }
    tcp_close(&B, l); run_ms(8000); CHECK(all_idle());
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    test_handshake(); test_bulk(); test_sequence_wrap(); test_lossy(); test_close_orders();
    test_refused_and_timeout(); test_zero_window(); test_hostile(); test_many();
    printf("\n%d checks passed, %d failed\n", n_pass, n_fail);
    return n_fail ? 1 : 0;
}
