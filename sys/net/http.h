// SPDX-License-Identifier: BSD-3-Clause
#ifndef HESPERNET_HTTP_H
#define HESPERNET_HTTP_H
#include "tcp.h"

// minimal HTTP/1.1 client over tcp.c: GET, content-length / chunked / until-close bodies
// body is streamed to a sink so a big package never sits in memory
// http:// only, https:// returns HTTP_E_TLS

#define HTTP_E_TLS      (-200)   // https URL: TLS is not implemented
#define HTTP_E_URL      (-201)
#define HTTP_E_CONNECT  (-202)
#define HTTP_E_SEND     (-203)
#define HTTP_E_PROTO    (-204)   // malformed response
#define HTTP_E_TIMEOUT  (-205)
#define HTTP_E_SHORT    (-206)   // connection closed before the whole body arrived
#define HTTP_E_SINK     (-207)   // the sink refused data (e.g. disk full)

typedef struct {
    int  status;                 // 200, 301, 404
    u32  content_length;         // 0xFFFFFFFF if unknown
    bool chunked;
    char location[256];          // location header (redirects)
    u32  body_bytes;             // bytes delivered to the sink
} http_resp_t;

typedef int (*http_sink_t)(void *ctx, const u8 *data, u32 len);          // return 0 to continue

// "http://host[:port]/path" -> host (max 127), port, path (max 255, starts with '/')
// 0 = ok, HTTP_E_TLS / HTTP_E_URL otherwise
int http_parse_url(const char *url, char *host, u16 *port, char *path);

// connects to ip:port (caller resolved the name), GETs path with a Host header, streams the body to sink
// 0 when complete (check resp->status), else a negative HTTP_E_* / TCP_E_*
int http_get(tcp_stack_t *st, u32 ip, u16 port, const char *host, const char *path,
             http_sink_t sink, void *sctx, http_resp_t *resp, u32 timeout_ms);
#endif
