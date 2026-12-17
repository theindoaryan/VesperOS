// SPDX-License-Identifier: BSD-3-Clause
#ifndef HESPERNET_TCP_H
#define HESPERNET_TCP_H
#include "../include/types.h"

// TCP subset (RFC 793 / 5681 / 6298), IPv4, polled
// has: handshake (active + passive), MSS, in-order rx with cumulative acks, one buffered out-of-order block,
// sliding window, RFC 6298 RTO, slow start / congestion avoidance / fast retransmit, window updates,
// zero-window probes, full close, RST handling
// missing: window scaling (64 KiB max window), SACK, timestamps, urgent, delayed ACK, Nagle, keepalives,
// ip options/fragments, multi-block out-of-order, simultaneous open
// tcp_input() runs in rx context so it never transmits, it records what to send and tcp_poll() sends it
// tcp_ops_t lets the same code run in the kernel, the host tests (lossy wire) and over a TUN device

#define TCP_MAX_SOCKS 8
#define TCP_TXBUF 16384
#define TCP_RXBUF 16384
#define TCP_LOCAL_MSS 1460

typedef enum {
    TCP_CLOSED = 0, TCP_LISTEN, TCP_SYN_SENT, TCP_SYN_RCVD, TCP_ESTABLISHED, TCP_FIN_WAIT_1, TCP_FIN_WAIT_2,
    TCP_CLOSE_WAIT, TCP_CLOSING, TCP_LAST_ACK, TCP_TIME_WAIT
} tcp_state_t;

#define TCP_E_REFUSED  (-111)   // ECONNREFUSED
#define TCP_E_RESET    (-104)   // ECONNRESET
#define TCP_E_TIMEDOUT (-110)   // ETIMEDOUT
#define TCP_E_NOSOCK   (-24)    // out of sockets
#define TCP_E_INVAL    (-22)
#define TCP_E_PIPE     (-32)    // write after close
#define TCP_E_AGAIN    (-11)

typedef struct {
    int  (*output)(void *ctx, u32 dst_ip, const u8 *segment, u16 len);     // IP payload; 0 = sent
    u32  (*now_ms)(void *ctx);
    u32  (*local_ip)(void *ctx, u32 dst_ip);                               // source address that would be used for dst
    void (*pump)(void *ctx);                                               // let the network run (blocking helpers)
    void *ctx;
} tcp_ops_t;

typedef struct {
    bool used, released;                 // released: the application has called tcp_close and no longer holds the handle
    tcp_state_t state;
    u32 rip; u16 lport, rport;
    int listener;                        // for children of a listening socket: its index, else -1
    bool accepted;
    u32 iss, snd_una, snd_nxt, snd_wnd, irs, rcv_nxt;
    u32 cwnd, ssthresh, mss;
    u32 srtt, rttvar, rto, rtx_deadline; bool rtx_on; u8 rtx_count;
    u32 rtt_seq, rtt_sent; bool rtt_valid;
    u8  dupacks; bool fast_rtx;
    bool need_ack, fin_pending, fin_sent, fin_acked, peer_fin, syn_sent;
    u32 tw_deadline, last_adv;
    int err;
    u32 tx_head, tx_count, rx_head, rx_count;
    u32 ooo_off, ooo_len;                // one buffered out-of-order block
    u32 recover; bool in_recovery;       // NewReno: highest sequence outstanding when loss recovery started
    u8  tx[TCP_TXBUF], rx[TCP_RXBUF];
} tcp_sock_t;

typedef struct { u32 dst, src; u16 sport, dport; u32 seq, ack; u8 flags; } tcp_rst_t;

typedef struct tcp_stack {
    tcp_ops_t ops;
    tcp_sock_t socks[TCP_MAX_SOCKS];
    tcp_rst_t rstq[4]; int nrst;
    u32 isn_counter; u16 next_port;
    // statistics
    u32 segs_in, segs_out, retransmits, bad_csum, dropped_ooo, resets_sent;
} tcp_stack_t;

void tcp_init(tcp_stack_t *st, const tcp_ops_t *ops);

// RX hook: `seg` is the IP payload
void tcp_input(tcp_stack_t *st, u32 src_ip, u32 dst_ip, const u8 *seg, u16 len);
// main-loop hook: timers, retransmission, ACKs, pending data/FINs, RSTs
void tcp_poll(tcp_stack_t *st);

// socket api, handles are small ints valid until tcp_close(), non-blocking unless named _wait
int  tcp_connect(tcp_stack_t *st, u32 ip, u16 port);           // handle, or TCP_E_NOSOCK
int  tcp_listen(tcp_stack_t *st, u16 port);                    // handle of the listener, or error
int  tcp_accept(tcp_stack_t *st, int listener);                // handle of an established connection, or -1 if none yet
int  tcp_write(tcp_stack_t *st, int h, const void *data, u32 len);   // bytes accepted into the send buffer (may be < len), or error
int  tcp_read(tcp_stack_t *st, int h, void *buf, u32 max);     // bytes; 0 = nothing yet; -1 = clean EOF; other negative = error
int  tcp_close(tcp_stack_t *st, int h);                        // graceful: queued data is delivered, then FIN
tcp_state_t tcp_state(const tcp_stack_t *st, int h);
int  tcp_error(const tcp_stack_t *st, int h);                  // 0 or a TCP_E_* code
u32  tcp_writable(const tcp_stack_t *st, int h);               // free bytes in the send buffer
u32  tcp_readable(const tcp_stack_t *st, int h);
bool tcp_connected(const tcp_stack_t *st, int h);              // ESTABLISHED (or later, readable)

// blocking helpers: they call ops.pump + tcp_poll until done or the timeout expires
int  tcp_connect_wait(tcp_stack_t *st, u32 ip, u16 port, u32 timeout_ms);       // handle or negative error
int  tcp_write_all(tcp_stack_t *st, int h, const void *data, u32 len, u32 timeout_ms);   // len, or negative error / TCP_E_TIMEDOUT
int  tcp_read_wait(tcp_stack_t *st, int h, void *buf, u32 max, u32 timeout_ms); // >0 bytes, -1 EOF, 0 timeout, <-1 error
void tcp_flush_close(tcp_stack_t *st, int h, u32 timeout_ms);   // close and wait until the connection is fully down

#endif
