// SPDX-License-Identifier: BSD-3-Clause
#include "netfetch.h"
#include "vfs.h"
#include "mfsfs.h"
#include "vga.h"
#include "string.h"
#include "athenalibc.h"
#include "../net/dns.h"
#include "../net/http.h"
#include "../net/tcpnet.h"

typedef struct { vfs_node_t *f; u64 off; int err; bool verbose; u32 next_dot; } sink_ctx_t;

static int file_sink(void *c, const u8 *d, u32 n) {
    sink_ctx_t *s = c;
    int r = vfs_write(s->f, s->off, d, n);
    if (r != (int)n) { s->err = r < 0 ? r : -28; return 1; }
    s->off += n;
    if (s->verbose && s->off >= s->next_dot) { vga_putc('.'); s->next_dot += 65536; }
    return 0;
}
static int screen_sink(void *c, const u8 *d, u32 n) {
    sink_ctx_t *s = c;
    for (u32 i = 0; i < n && s->off < 2048; i++, s->off++) { char ch = (char)d[i]; vga_putc((ch >= 32 || ch == '\n') ? ch : '.'); }
    return 0;
}

static const char *errname(int e) {
    switch (e) {
        case HTTP_E_TLS: return "https:// needs TLS, which is not implemented yet (use an http:// mirror)";
        case HTTP_E_URL: return "bad URL"; case HTTP_E_CONNECT: return "cannot connect"; case HTTP_E_SEND: return "send failed";
        case HTTP_E_PROTO: return "malformed HTTP response"; case HTTP_E_TIMEOUT: return "timed out"; case HTTP_E_SHORT: return "connection closed early";
        case HTTP_E_SINK: return "could not store the data (disk full?)"; default: return "failed";
    }
}

// resolve + GET (+ redirects) into `sink`
static int fetch(const char *url, http_sink_t sink, void *sctx, http_resp_t *last, bool verbose) {
    char cur[300]; k_strcpy(cur, url);
    for (int hop = 0; hop < 5; hop++) {
        char host[128], path[256]; u16 port;
        int r = http_parse_url(cur, host, &port, path);
        if (r) return r;
        u32 ip;
        if (dns_resolve(host, &ip) <= 0) { if (verbose) { vga_puts("cannot resolve "); vga_puts(host); vga_putc('\n'); } return HTTP_E_CONNECT; }
        if (verbose) { vga_puts("GET "); vga_puts(cur); vga_putc('\n'); }
        r = http_get(tcpnet(), ip, port, host, path, sink, sctx, last, 60000);
        if (r) return r;
        if (last->status >= 301 && last->status <= 308 && last->status != 304 && last->location[0] && last->body_bytes == 0) {
            if (last->location[0] == '/') { char nb[300]; k_snprintf(nb, sizeof nb, "http://%s:%d%s", host, (int)port, last->location); k_strcpy(cur, nb); }
            else { size_t l = k_strlen(last->location); if (l >= sizeof cur) l = sizeof cur - 1; k_memcpy(cur, last->location, l); cur[l] = 0; }
            continue;
        }
        return 0;
    }
    return HTTP_E_PROTO;
}

int netfetch_to_file(const char *url, const char *dest, u32 *bytes, bool verbose) {
    vfs_node_t *dir, *f;
    char path[200]; { size_t l = k_strlen(dest); if (l >= sizeof path) return -36; k_memcpy(path, dest, l + 1); }
    size_t sl = 0; for (size_t i = 0; path[i]; i++) if (path[i] == '/') sl = i;
    char name[MFS_NAME_MAX + 1]; k_strcpy(name, path + sl + 1);
    if (sl == 0) k_strcpy(path, "/"); else path[sl] = 0;
    dir = vfs_resolve(vfs_root(), path);
    if (!dir || dir->type != VFS_DIR) return -2;
    f = vfs_find_child(dir, name);
    if (!f) { int r = vfs_create(dir, name, &f); if (r) return r; }
    else if (vfs_truncate(f, 0)) return -30;
    sink_ctx_t sc = { f, 0, 0, verbose, 65536 };
    http_resp_t resp;
    int r = fetch(url, file_sink, &sc, &resp, verbose);
    if (bytes) *bytes = (u32)sc.off;
    if (r == HTTP_E_SINK && sc.err) return sc.err;
    if (r) return r;
    if (resp.status != 200) return -(1000 + resp.status);
    return 0;
}

void netfetch_command(int argc, char **argv) {
    if (argc < 2) { vga_puts("usage: wget <http://host[:port]/path> [file]\n"); return; }
    const char *url = argv[1];
    if (argc < 3) {                                                  // no file: show the start of it
        sink_ctx_t sc = { NULL, 0, 0, false, 0 }; http_resp_t resp;
        int r = fetch(url, screen_sink, &sc, &resp, true);
        vga_putc('\n');
        if (r) { vga_puts("wget: "); vga_puts(errname(r)); vga_putc('\n'); }
        else { vga_puts("-- HTTP "); vga_put_dec((u32)resp.status); vga_puts(", "); vga_put_dec(resp.body_bytes); vga_puts(" bytes\n"); }
        return;
    }
    char host[128], path[256]; u16 port; u32 n = 0;
    (void)host; (void)port; (void)path;
    int r = netfetch_to_file(url, argv[2], &n, true);
    vga_putc('\n');
    if (r == 0) { vga_puts("saved "); vga_put_dec(n); vga_puts(" bytes to "); vga_puts(argv[2]); vga_putc('\n'); vfs_sync(); }
    else if (r <= -1000) { vga_puts("wget: server answered HTTP "); vga_put_dec((u32)(-(r + 1000))); vga_putc('\n'); }
    else if (r > -200 || r < -207) { vga_puts("wget: could not write the file (error "); vga_put_dec((u32)(-r)); vga_puts(")\n"); }
    else { vga_puts("wget: "); vga_puts(errname(r)); vga_putc('\n'); }
}

void netfetch_tcpstat(void) {
    tcp_stack_t *st = tcpnet();
    static const char *names[] = { "CLOSED", "LISTEN", "SYN_SENT", "SYN_RCVD", "ESTABLISHED", "FIN_WAIT_1", "FIN_WAIT_2", "CLOSE_WAIT", "CLOSING", "LAST_ACK", "TIME_WAIT" };
    vga_puts("TCP: segments in "); vga_put_dec(st->segs_in); vga_puts(" out "); vga_put_dec(st->segs_out);
    vga_puts(" retransmits "); vga_put_dec(st->retransmits); vga_puts(" bad-checksum "); vga_put_dec(st->bad_csum);
    vga_puts(" out-of-order dropped "); vga_put_dec(st->dropped_ooo); vga_putc('\n');
    int n = 0;
    for (int i = 0; i < TCP_MAX_SOCKS; i++) {
        tcp_sock_t *s = &st->socks[i];
        if (!s->used) continue;
        n++;
        vga_puts("  #"); vga_put_dec((u32)i); vga_putc(' '); vga_puts(names[s->state]); vga_puts("  local :"); vga_put_dec(s->lport);
        vga_puts("  remote "); vga_put_dec(s->rip >> 24); vga_putc('.'); vga_put_dec((s->rip >> 16) & 255); vga_putc('.'); vga_put_dec((s->rip >> 8) & 255); vga_putc('.'); vga_put_dec(s->rip & 255);
        vga_putc(':'); vga_put_dec(s->rport); vga_puts("  tx "); vga_put_dec(s->tx_count); vga_puts(" rx "); vga_put_dec(s->rx_count); vga_putc('\n');
    }
    if (!n) vga_puts("  no sockets\n");
}
