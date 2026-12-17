// SPDX-License-Identifier: BSD-3-Clause
#include "http.h"
#include "../kernel/string.h"

static bool ieq(const char *a, const char *b, size_t n) {
    for (size_t i = 0; i < n; i++) { char x = a[i], y = b[i]; if (x >= 'A' && x <= 'Z') x += 32; if (y >= 'A' && y <= 'Z') y += 32; if (x != y) return false; }
    return true;
}

int http_parse_url(const char *url, char *host, u16 *port, char *path) {
    const char *p = url;
    if (ieq(p, "https://", 8)) return HTTP_E_TLS;
    if (!ieq(p, "http://", 7)) return HTTP_E_URL;
    p += 7;
    size_t n = 0;
    while (p[n] && p[n] != ':' && p[n] != '/') n++;
    if (n == 0 || n > 127) return HTTP_E_URL;
    k_memcpy(host, p, n); host[n] = 0; p += n;
    *port = 80;
    if (*p == ':') {
        u32 v = 0; p++;
        if (*p < '0' || *p > '9') return HTTP_E_URL;
        while (*p >= '0' && *p <= '9') { v = v * 10 + (u32)(*p - '0'); if (v > 65535) return HTTP_E_URL; p++; }
        *port = (u16)v;
    }
    if (*p == 0) { path[0] = '/'; path[1] = 0; return 0; }
    if (*p != '/') return HTTP_E_URL;
    size_t l = k_strlen(p);
    if (l > 255) return HTTP_E_URL;
    k_memcpy(path, p, l + 1);
    return 0;
}

static u32 hexval(char c) { return c >= '0' && c <= '9' ? (u32)(c - '0') : c >= 'a' && c <= 'f' ? (u32)(c - 'a' + 10) : c >= 'A' && c <= 'F' ? (u32)(c - 'A' + 10) : 0xFFFFFFFFu; }

typedef struct { u8 buf[1024]; u32 len; } hdrbuf_t;

int http_get(tcp_stack_t *st, u32 ip, u16 port, const char *host, const char *path,
             http_sink_t sink, void *sctx, http_resp_t *resp, u32 timeout_ms) {
    k_memset(resp, 0, sizeof *resp);
    resp->content_length = 0xFFFFFFFFu;
    int h = tcp_connect_wait(st, ip, port, timeout_ms < 15000 ? timeout_ms : 15000);
    if (h < 0) return h == TCP_E_TIMEDOUT ? HTTP_E_TIMEOUT : HTTP_E_CONNECT;

    char req[640]; size_t o = 0;
    const char *parts[] = { "GET ", path, " HTTP/1.1\r\nHost: ", host, "\r\nUser-Agent: VesperOS-vpkg/1\r\nAccept: */*\r\nConnection: close\r\n\r\n" };
    for (int i = 0; i < 5; i++) { size_t l = k_strlen(parts[i]); if (o + l >= sizeof req) { tcp_close(st, h); return HTTP_E_URL; } k_memcpy(req + o, parts[i], l); o += l; }
    if (tcp_write_all(st, h, req, (u32)o, timeout_ms) < 0) { tcp_close(st, h); return HTTP_E_SEND; }

    hdrbuf_t hb; hb.len = 0;
    enum { HEAD, BODY_LEN, BODY_CHUNK_SIZE, BODY_CHUNK_DATA, BODY_CHUNK_CRLF, BODY_TRAILER, BODY_EOF, DONE } mode = HEAD;
    u32 remaining = 0, csize = 0; bool csize_any = false, past_ext = false; int rc = 0;
    u8 tmp[1024];
    u32 idle_start = 0, tl = 0;                                      // tl: length of the current trailer line

    while (mode != DONE) {
        int n = tcp_read_wait(st, h, tmp, sizeof tmp, timeout_ms);
        if (n == 0) { rc = HTTP_E_TIMEOUT; break; }
        if (n < -1) { rc = (n == TCP_E_RESET || n == TCP_E_TIMEDOUT) ? HTTP_E_SHORT : n; break; }
        if (n == -1) {                                              // peer closed
            if (mode == BODY_EOF) mode = DONE;
            else if (mode == BODY_LEN && remaining == 0) mode = DONE;
            else rc = (mode == HEAD) ? HTTP_E_PROTO : HTTP_E_SHORT;
            break;
        }
        (void)idle_start;
        u8 *d = tmp; u32 len = (u32)n;
        while (len && mode != DONE) {
            if (mode == HEAD) {
                u32 room = sizeof hb.buf - hb.len, take = len < room ? len : room;
                k_memcpy(hb.buf + hb.len, d, take); u32 old = hb.len; hb.len += take;
                u32 end = 0;                                          // find the blank line
                for (u32 i = old > 3 ? old - 3 : 0; i + 3 < hb.len; i++)
                    if (hb.buf[i] == '\r' && hb.buf[i + 1] == '\n' && hb.buf[i + 2] == '\r' && hb.buf[i + 3] == '\n') { end = i + 4; break; }
                if (!end) { if (hb.len == sizeof hb.buf) { rc = HTTP_E_PROTO; mode = DONE; } d += take; len -= take; continue; }
                u32 consumed_from_this = end - old;                   // bytes of d that belonged to the header
                d += consumed_from_this; len -= consumed_from_this;
                // parse status line + headers
                char *s = (char *)hb.buf; u32 i = 0;
                if (hb.len < 12 || !ieq(s, "HTTP/1.", 7)) { rc = HTTP_E_PROTO; break; }
                resp->status = (s[9] - '0') * 100 + (s[10] - '0') * 10 + (s[11] - '0');
                while (i < end && !(s[i] == '\r' && s[i + 1] == '\n')) i++;
                i += 2;
                while (i + 2 < end) {
                    u32 ls = i; while (i < end && !(s[i] == '\r' && s[i + 1] == '\n')) i++;
                    u32 ll = i - ls; i += 2;
                    if (ll > 15 && ieq(s + ls, "content-length:", 15)) { u32 v = 0; u32 j = ls + 15; while (s[j] == ' ') j++; while (j < ls + ll && s[j] >= '0' && s[j] <= '9') v = v * 10 + (u32)(s[j++] - '0'); resp->content_length = v; }
                    else if (ll > 18 && ieq(s + ls, "transfer-encoding:", 18)) { for (u32 j = ls + 18; j + 7 <= ls + ll; j++) if (ieq(s + j, "chunked", 7)) resp->chunked = true; }
                    else if (ll > 9 && ieq(s + ls, "location:", 9)) { u32 j = ls + 9; while (s[j] == ' ') j++; u32 m = ls + ll - j; if (m > 255) m = 255; k_memcpy(resp->location, s + j, m); resp->location[m] = 0; }
                }
                if (resp->status == 204 || resp->status == 304 || (resp->status >= 100 && resp->status < 200)) { mode = DONE; break; }
                if (resp->chunked) { mode = BODY_CHUNK_SIZE; csize = 0; csize_any = false; past_ext = false; }
                else if (resp->content_length != 0xFFFFFFFFu) { remaining = resp->content_length; mode = remaining ? BODY_LEN : DONE; }
                else mode = BODY_EOF;
                continue;
            }
            if (mode == BODY_LEN || mode == BODY_EOF || mode == BODY_CHUNK_DATA) {
                u32 take = len;
                if (mode == BODY_LEN || mode == BODY_CHUNK_DATA) { if (take > remaining) take = remaining; }
                if (take && sink(sctx, d, take)) { rc = HTTP_E_SINK; mode = DONE; break; }
                resp->body_bytes += take; d += take; len -= take;
                if (mode == BODY_LEN || mode == BODY_CHUNK_DATA) {
                    remaining -= take;
                    if (!remaining) mode = (mode == BODY_LEN) ? DONE : BODY_CHUNK_CRLF;
                }
                continue;
            }
            if (mode == BODY_CHUNK_SIZE) {                           // hex size, optional ;extensions, CRLF
                u8 c = *d++; len--;
                if (c == '\n') {
                    if (!csize_any) { rc = HTTP_E_PROTO; mode = DONE; break; }
                    if (csize == 0) mode = BODY_TRAILER; else { remaining = csize; mode = BODY_CHUNK_DATA; }
                    csize = 0; csize_any = false; past_ext = false;
                } else if (c == ';') past_ext = true;
                else if (!past_ext && c != '\r') { u32 v = hexval((char)c); if (v == 0xFFFFFFFFu || csize > 0x0FFFFFFFu) { rc = HTTP_E_PROTO; mode = DONE; break; } csize = csize * 16 + v; csize_any = true; }
                continue;
            }
            if (mode == BODY_CHUNK_CRLF) { u8 c = *d++; len--; if (c == '\n') mode = BODY_CHUNK_SIZE; continue; }
            if (mode == BODY_TRAILER) {                              // skip trailers up to the empty line
                u8 c = *d++; len--;
                if (c == '\n') { if (tl <= 1) { tl = 0; mode = DONE; } else tl = 0; } else tl++;
                continue;
            }
        }
        if (rc) break;
    }
    tcp_close(st, h);
    if (rc == 0 && mode != DONE) rc = HTTP_E_SHORT;
    return rc;
}
