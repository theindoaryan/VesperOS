// SPDX-License-Identifier: BSD-3-Clause
/* HTTP client tests: net/http.c against a small HTTP server running on stack B of the simulated wire. */
#define main tcptest_main
#include "tcptest.c"
#undef main
#include "../net/http.h"

typedef struct {
    int h; char req[512]; u32 rl; int state;
    u8 out[1100]; u32 olen, opos;      /* bytes queued for the socket: header, then chunks or body slices */
    u32 body_sent; int mode; bool done_body, closed; char head[200];
} conn_t;
static conn_t C; static int lsn = -1;
static u8 *body; static u32 blen;
static int route;      /* which response the server gives */

static void queue(const void *d, u32 n) { memcpy(C.out + C.olen, d, n); C.olen += n; }
static void server_tick(void) {
    if (lsn < 0) return;
    if (C.h < 0 || !B.socks[C.h].used) { int h = tcp_accept(&B, lsn); if (h < 0) return; memset(&C, 0, sizeof C); C.h = h; }
    if (C.state == 0) {                                                          /* read the request */
        char t[256]; int n = tcp_read(&B, C.h, t, sizeof t);
        if (n > 0 && C.rl + n < sizeof C.req) { memcpy(C.req + C.rl, t, n); C.rl += n; C.req[C.rl] = 0; }
        if (!strstr(C.req, "\r\n\r\n")) return;
        u32 total = blen;
        switch (route) {
            case 0: snprintf(C.head, sizeof C.head, "HTTP/1.1 200 OK\r\nContent-Length: %u\r\nContent-Type: x/y\r\n\r\n", blen); break;
            case 1: snprintf(C.head, sizeof C.head, "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n"); C.mode = 1; break;
            case 2: snprintf(C.head, sizeof C.head, "HTTP/1.1 302 Found\r\nLocation: http://files.example/real/path.vpk\r\nContent-Length: 0\r\n\r\n"); total = 0; break;
            case 3: snprintf(C.head, sizeof C.head, "HTTP/1.0 200 OK\r\n\r\n"); break;
            case 4: snprintf(C.head, sizeof C.head, "HTTP/1.1 404 Not Found\r\nContent-Length: 9\r\n\r\nnot found"); total = 0; break;
            case 5: snprintf(C.head, sizeof C.head, "HTTP/1.1 200 OK\r\nContent-Length: %u\r\n\r\n", blen + 1000); break;   /* promises more than it sends */
        }
        queue(C.head, (u32)strlen(C.head));
        C.state = 1; (void)total; if (total == 0) C.done_body = true;
    }
    if (C.state == 1) {
        if (C.opos < C.olen) { int k = tcp_write(&B, C.h, C.out + C.opos, C.olen - C.opos); if (k > 0) C.opos += k; if (C.opos < C.olen) return; }
        C.olen = C.opos = 0;
        if (!C.done_body) {
            if (C.body_sent < blen) {
                if (C.mode == 0) { u32 n = blen - C.body_sent > 1000 ? 1000 : blen - C.body_sent; queue(body + C.body_sent, n); C.body_sent += n; }
                else {                                                           /* chunked: 777-byte chunks, one carries a chunk extension */
                    u32 n = blen - C.body_sent > 777 ? 777 : blen - C.body_sent; char hh[32];
                    int hl = snprintf(hh, sizeof hh, "%x%s\r\n", n, (C.body_sent == 777) ? ";ext=1" : ""); queue(hh, hl);
                    queue(body + C.body_sent, n); queue("\r\n", 2); C.body_sent += n;
                }
                return;
            }
            if (C.mode == 1) queue("0\r\nX-Trailer: yes\r\n\r\n", 21);
            C.done_body = true; return;
        }
        tcp_close(&B, C.h); C.state = 2; C.closed = true;
    }
}

typedef struct { u8 *buf; u32 n, cap; } sink_t;
static int sink(void *c, const u8 *d, u32 n) { sink_t *s = c; if (s->n + n > s->cap) return 1; memcpy(s->buf + s->n, d, n); s->n += n; return 0; }

static int fetch(sink_t *s, http_resp_t *r, u32 timeout) { s->n = 0; return http_get(&A, IPB, 80, "files.example", "/x/y.vpk", sink, s, r, timeout); }

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    printf("[http]\n");
    struct { char u[160]; char h[128]; u16 p; char pa[256]; } t;
    CHECK(http_parse_url("http://example.org/a/b?c=d", t.h, &t.p, t.pa) == 0 && !strcmp(t.h, "example.org") && t.p == 80 && !strcmp(t.pa, "/a/b?c=d"));
    CHECK(http_parse_url("http://10.0.0.2:8080", t.h, &t.p, t.pa) == 0 && t.p == 8080 && !strcmp(t.pa, "/") && !strcmp(t.h, "10.0.0.2"));
    CHECK(http_parse_url("HTTPS://github.com/x", t.h, &t.p, t.pa) == HTTP_E_TLS);
    CHECK(http_parse_url("ftp://x/y", t.h, &t.p, t.pa) == HTTP_E_URL && http_parse_url("http://:80/", t.h, &t.p, t.pa) == HTTP_E_URL && http_parse_url("http://h:99999/", t.h, &t.p, t.pa) == HTTP_E_URL);

    blen = 400000; body = malloc(blen); fill(body, blen, 5);
    u8 *out = malloc(blen + 4096); sink_t s = { out, 0, blen + 4096 }; http_resp_t r;
    static const char *names[] = { "Content-Length", "chunked", "redirect", "until close", "404", "truncated" };
    for (int clean = 0; clean < 2; clean++) {
        for (route = 0; route <= 5; route++) {
            world_init(); world_hook = server_tick; net.latency = 8;
            if (!clean) { rs = 77 + route; net.loss_pct = 4; net.dup_pct = 2; net.reorder_pct = 10; net.jitter = 6; }
            lsn = tcp_listen(&B, 80); C.h = -1;
            int rc = fetch(&s, &r, 120000);
            printf("  %-14s %s: rc=%d status=%d bytes=%u\n", names[route], clean ? "clean" : "lossy", rc, r.status, s.n);
            if (route == 0 || route == 1 || route == 3) CHECK(rc == 0 && r.status == 200 && s.n == blen && !memcmp(out, body, blen));
            if (route == 0) CHECK(r.content_length == blen && !r.chunked);
            if (route == 1) CHECK(r.chunked);
            if (route == 2) CHECK(rc == 0 && r.status == 302 && !strcmp(r.location, "http://files.example/real/path.vpk") && s.n == 0);
            if (route == 4) CHECK(rc == 0 && r.status == 404 && s.n == 9 && !memcmp(out, "not found", 9));
            if (route == 5) CHECK(rc == HTTP_E_SHORT);                                  /* the connection closed before Content-Length bytes arrived */
            world_hook = NULL; tcp_close(&B, lsn); run_ms(10000);
        }
    }
    /* nobody listening: refused; and a sink that refuses data aborts cleanly */
    world_init(); net.latency = 4; r.status = 0;
    CHECK(http_get(&A, IPB, 80, "h", "/", sink, &s, &r, 5000) == HTTP_E_CONNECT);
    world_init(); world_hook = server_tick; net.latency = 4; route = 0; lsn = tcp_listen(&B, 80); C.h = -1;
    sink_t tiny = { out, 0, 1000 }; CHECK(http_get(&A, IPB, 80, "h", "/", sink, &tiny, &r, 20000) == HTTP_E_SINK);
    free(body); free(out);
    printf("\n%d checks passed, %d failed\n", n_pass, n_fail);
    return n_fail ? 1 : 0;
}
