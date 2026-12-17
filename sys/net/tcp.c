// SPDX-License-Identifier: BSD-3-Clause
#include "tcp.h"
#include "netutil.h"
#include "../kernel/string.h"

#define F_FIN 0x01
#define F_SYN 0x02
#define F_RST 0x04
#define F_PSH 0x08
#define F_ACK 0x10

#define SEQ_LT(a, b)  ((s32)((a) - (b)) < 0)
#define SEQ_LE(a, b)  ((s32)((a) - (b)) <= 0)
#define SEQ_GT(a, b)  ((s32)((a) - (b)) > 0)
#define TIME_GE(a, b) ((s32)((a) - (b)) >= 0)

#define RTO_INIT 1000u
#define RTO_MIN   200u
#define RTO_MAX 30000u
#define MAX_RETRIES_SYN 6
#define MAX_RETRIES_DATA 9
#define TIME_WAIT_MS 2000u

static u32 now(tcp_stack_t *st) { return st->ops.now_ms(st->ops.ctx); }

void tcp_init(tcp_stack_t *st, const tcp_ops_t *ops) {
    k_memset(st, 0, sizeof *st);
    st->ops = *ops;
    st->next_port = 49152;
    st->isn_counter = 0x1000;
}

static u32 new_iss(tcp_stack_t *st) { st->isn_counter += 64000; return now(st) * 250u + st->isn_counter; }

static u32 rx_free(const tcp_sock_t *s) { return TCP_RXBUF - s->rx_count; }

// advertised window with silly window avoidance, never offer a sliver, wait for a full segment
static u16 adv_window(const tcp_sock_t *s) {
    u32 f = rx_free(s);
    u32 mss = s->mss ? s->mss : TCP_LOCAL_MSS;
    if (f < mss && f < TCP_RXBUF / 2) return 0;
    return (u16)(f > 65535 ? 65535 : f);
}

static tcp_sock_t *alloc_sock(tcp_stack_t *st, int *idx) {
    for (int i = 0; i < TCP_MAX_SOCKS; i++) if (!st->socks[i].used) {
        tcp_sock_t *s = &st->socks[i];
        k_memset(s, 0, sizeof *s);
        s->used = true; s->listener = -1; s->mss = 536; s->rto = RTO_INIT;
        s->cwnd = 2 * 1460; s->ssthresh = 65535;
        *idx = i;
        return s;
    }
    return NULL;
}

static tcp_sock_t *hsock(const tcp_stack_t *st, int h) {
    if (h < 0 || h >= TCP_MAX_SOCKS || !st->socks[h].used) return NULL;
    return (tcp_sock_t *)&st->socks[h];
}

// segment emission

static int emit_raw(tcp_stack_t *st, u32 src, u32 dst, u16 sport, u16 dport, u32 seq, u32 ack, u8 flags, u16 win,
                    bool with_mss, const u8 *d1, u32 n1, const u8 *d2, u32 n2) {
    u8 seg[24 + TCP_LOCAL_MSS];
    u32 hl = with_mss ? 24 : 20;
    wr16(seg, sport); wr16(seg + 2, dport); wr32(seg + 4, seq); wr32(seg + 8, ack);
    seg[12] = (u8)((hl / 4) << 4); seg[13] = flags; wr16(seg + 14, win); wr16(seg + 16, 0); wr16(seg + 18, 0);
    if (with_mss) { seg[20] = 2; seg[21] = 4; wr16(seg + 22, TCP_LOCAL_MSS); }
    if (n1) k_memcpy(seg + hl, d1, n1);
    if (n2) k_memcpy(seg + hl + n1, d2, n2);
    u16 len = (u16)(hl + n1 + n2);
    u8 pseudo[12];
    wr32(pseudo, src); wr32(pseudo + 4, dst); pseudo[8] = 0; pseudo[9] = 6; wr16(pseudo + 10, len);
    u32 sum = net_csum_add(0, pseudo, 12);
    sum = net_csum_add(sum, seg, len);
    wr16(seg + 16, net_csum_fold(sum));
    st->segs_out++;
    return st->ops.output(st->ops.ctx, dst, seg, len);
}

// payload bytes start at ring offset `off` from tx_head
static int emit(tcp_stack_t *st, tcp_sock_t *s, u32 seq, u8 flags, u32 off, u32 n) {
    u32 src = st->ops.local_ip(st->ops.ctx, s->rip);
    const u8 *d1 = NULL, *d2 = NULL; u32 n1 = 0, n2 = 0;
    if (n) {
        u32 p = (s->tx_head + off) % TCP_TXBUF;
        n1 = TCP_TXBUF - p < n ? TCP_TXBUF - p : n;
        n2 = n - n1;
        d1 = s->tx + p; d2 = s->tx;
    }
    u8 f = flags;
    if (!(f & F_RST) && s->state != TCP_SYN_SENT) f |= F_ACK;
    bool syn = (flags & F_SYN) != 0;
    int r = emit_raw(st, src, s->rip, s->lport, s->rport, seq, (f & F_ACK) ? s->rcv_nxt : 0, f, adv_window(s), syn, d1, n1, d2, n2);
    s->last_adv = adv_window(s);
    s->need_ack = false;
    return r;
}

static void queue_rst(tcp_stack_t *st, u32 dst, u32 src, u16 sport, u16 dport, u32 seq, u32 ack, u8 flags) {
    if (st->nrst >= 4) return;
    tcp_rst_t *r = &st->rstq[st->nrst++];
    r->dst = dst; r->src = src; r->sport = sport; r->dport = dport; r->seq = seq; r->ack = ack; r->flags = flags;
}

// helpers

static u32 inflight_data(const tcp_sock_t *s) {
    u32 n = s->snd_nxt - s->snd_una;
    if (s->syn_sent && !(s->state != TCP_SYN_SENT && s->state != TCP_SYN_RCVD)) n -= 1;    // the SYN itself
    if (s->fin_sent) n -= 1;
    return n;
}

static void set_closed(tcp_sock_t *s, int err) {
    s->state = TCP_CLOSED; s->rtx_on = false;
    if (err && !s->err) s->err = err;
}

static void arm_timer(tcp_stack_t *st, tcp_sock_t *s) { s->rtx_on = true; s->rtx_deadline = now(st) + s->rto; }

static void rtt_sample(tcp_sock_t *s, u32 r) {
    if (r == 0) r = 1;
    if (s->srtt == 0) { s->srtt = r; s->rttvar = r / 2; }
    else {
        u32 d = s->srtt > r ? s->srtt - r : r - s->srtt;
        s->rttvar = (3 * s->rttvar + d) / 4;
        s->srtt = (7 * s->srtt + r) / 8;
    }
    u32 rto = s->srtt + (4 * s->rttvar > 10 ? 4 * s->rttvar : 10);
    if (rto < RTO_MIN) rto = RTO_MIN;
    if (rto > RTO_MAX) rto = RTO_MAX;
    s->rto = rto;
}

// input

static tcp_sock_t *find_conn(tcp_stack_t *st, u32 rip, u16 rport, u16 lport) {
    for (int i = 0; i < TCP_MAX_SOCKS; i++) {
        tcp_sock_t *s = &st->socks[i];
        if (s->used && s->state != TCP_LISTEN && s->state != TCP_CLOSED && s->rip == rip && s->rport == rport && s->lport == lport) return s;
    }
    return NULL;
}
static int find_listener(tcp_stack_t *st, u16 lport) {
    for (int i = 0; i < TCP_MAX_SOCKS; i++) if (st->socks[i].used && st->socks[i].state == TCP_LISTEN && st->socks[i].lport == lport) return i;
    return -1;
}

static void ack_stray(tcp_stack_t *st, u32 src, u32 dst, u16 sport, u16 dport, u32 seq, u32 ack, u8 flags, u32 seglen) {
    if (flags & F_RST) return;
    if (flags & F_ACK) queue_rst(st, src, dst, dport, sport, ack, 0, F_RST);
    else queue_rst(st, src, dst, dport, sport, 0, seq + seglen, F_RST | F_ACK);
}

void tcp_input(tcp_stack_t *st, u32 src, u32 dst, const u8 *seg, u16 len) {
    if (len < 20) return;
    u8 pseudo[12];
    wr32(pseudo, src); wr32(pseudo + 4, dst); pseudo[8] = 0; pseudo[9] = 6; wr16(pseudo + 10, len);
    u32 sum = net_csum_add(0, pseudo, 12);
    sum = net_csum_add(sum, seg, len);
    if (net_csum_fold(sum) != 0) { st->bad_csum++; return; }
    st->segs_in++;

    u16 sport = rd16(seg), dport = rd16(seg + 2);
    u32 seq = rd32(seg + 4), ack = rd32(seg + 8);
    u32 hl = (u32)(seg[12] >> 4) * 4;
    u8 flags = seg[13];
    u32 win = rd16(seg + 14);
    if (hl < 20 || hl > len) return;
    const u8 *data = seg + hl; u32 dlen = len - hl;
    u32 seglen = dlen + ((flags & F_SYN) ? 1 : 0) + ((flags & F_FIN) ? 1 : 0);
    u32 peer_mss = 536;
    if (flags & F_SYN) {                                          // options: only MSS matters
        for (u32 i = 20; i + 1 < hl;) {
            u8 k = seg[i];
            if (k == 0) break;
            if (k == 1) { i++; continue; }
            u8 l = seg[i + 1];
            if (l < 2 || i + l > hl) break;
            if (k == 2 && l == 4) peer_mss = rd16(seg + i + 2);
            i += l;
        }
        if (peer_mss < 64) peer_mss = 536;
    }

    tcp_sock_t *s = find_conn(st, src, sport, dport);
    if (!s) {
        int li = find_listener(st, dport);
        if (li >= 0 && (flags & F_SYN) && !(flags & (F_ACK | F_RST))) {
            int ci; tcp_sock_t *c = alloc_sock(st, &ci);
            if (!c) return;                                       // table full: the peer retries its SYN
            c->rip = src; c->rport = sport; c->lport = dport; c->listener = li; c->released = false;
            c->irs = seq; c->rcv_nxt = seq + 1; c->iss = new_iss(st); c->snd_una = c->snd_nxt = c->iss;
            c->snd_wnd = win; c->mss = peer_mss < TCP_LOCAL_MSS ? peer_mss : TCP_LOCAL_MSS;
            c->state = TCP_SYN_RCVD;
            return;                                               // tcp_poll sends the SYN|ACK
        }
        ack_stray(st, src, dst, sport, dport, seq, ack, flags, seglen);
        return;
    }

    if (s->state == TCP_SYN_SENT) {
        if (flags & F_ACK) {
            if (ack != s->iss + 1) { if (!(flags & F_RST)) queue_rst(st, src, dst, dport, sport, ack, 0, F_RST); return; }
            if (flags & F_RST) { set_closed(s, TCP_E_REFUSED); return; }
        } else if (flags & F_RST) return;
        if ((flags & F_SYN) && (flags & F_ACK)) {
            s->irs = seq; s->rcv_nxt = seq + 1; s->snd_una = ack; s->snd_wnd = win;
            s->mss = peer_mss < TCP_LOCAL_MSS ? peer_mss : TCP_LOCAL_MSS;
            if (s->rtt_valid && !s->rtx_count) rtt_sample(s, now(st) - s->rtt_sent);
            s->rtx_on = false; s->rtx_count = 0; s->state = TCP_ESTABLISHED; s->need_ack = true;
            s->cwnd = 2 * s->mss;
            if (dlen) { u32 n = dlen < rx_free(s) ? dlen : rx_free(s); for (u32 i = 0; i < n; i++) s->rx[(s->rx_head + s->rx_count + i) % TCP_RXBUF] = data[i]; s->rx_count += n; s->rcv_nxt += n; }
        }
        return;
    }

    // synchronized states
    if (flags & F_RST) {
        u32 wnd = rx_free(s) ? rx_free(s) : 1;
        if (SEQ_LE(s->rcv_nxt, seq) && SEQ_LT(seq, s->rcv_nxt + wnd)) set_closed(s, s->state == TCP_SYN_RCVD ? TCP_E_REFUSED : TCP_E_RESET);
        return;
    }
    if (flags & F_SYN) { if (s->state == TCP_SYN_RCVD && seq == s->irs) return; s->need_ack = true; return; }   // duplicate SYN: re-ack / ignore
    if (!(flags & F_ACK)) return;

    if (s->state == TCP_SYN_RCVD) {
        if (ack != s->iss + 1) { queue_rst(st, src, dst, dport, sport, ack, 0, F_RST); return; }
        s->snd_una = ack; s->state = TCP_ESTABLISHED; s->rtx_on = false; s->rtx_count = 0; s->cwnd = 2 * s->mss;
    }

    // ACK processing
    if (SEQ_GT(ack, s->snd_nxt)) { s->need_ack = true; return; }              // acks something we never sent
    if (SEQ_LT(s->snd_una, ack)) {
        u32 acked = ack - s->snd_una;
        bool fin_now = s->fin_sent && !s->fin_acked && ack == s->snd_nxt;
        u32 dacked = acked - (fin_now ? 1 : 0);
        if (dacked > s->tx_count) dacked = s->tx_count;
        s->tx_head = (s->tx_head + dacked) % TCP_TXBUF; s->tx_count -= dacked;
        s->snd_una = ack;
        if (s->rtt_valid && SEQ_LE(s->rtt_seq, ack)) { if (!s->rtx_count) rtt_sample(s, now(st) - s->rtt_sent); s->rtt_valid = false; }
        s->rtx_count = 0; s->dupacks = 0;
        if (s->in_recovery) {
            if (SEQ_LT(ack, s->recover)) s->fast_rtx = true;        // partial ACK: the next hole is lost too, resend it now
            else s->in_recovery = false;
        }
        if (s->cwnd < s->ssthresh) s->cwnd += dacked < s->mss ? dacked : s->mss;            // slow start
        else if (dacked) s->cwnd += (s->mss * s->mss) / (s->cwnd ? s->cwnd : 1) + 1;       // congestion avoidance
        if (s->snd_una == s->snd_nxt) s->rtx_on = false; else arm_timer(st, s);
        if (fin_now) {
            s->fin_acked = true;
            if (s->state == TCP_FIN_WAIT_1) s->state = TCP_FIN_WAIT_2;
            else if (s->state == TCP_CLOSING) { s->state = TCP_TIME_WAIT; s->tw_deadline = now(st) + TIME_WAIT_MS; }
            else if (s->state == TCP_LAST_ACK) { set_closed(s, 0); return; }
        }
    } else if (ack == s->snd_una && dlen == 0 && !(flags & F_FIN) && s->snd_una != s->snd_nxt && win == s->snd_wnd) {
        if (++s->dupacks == 3) {                                                            // fast retransmit
            u32 fl = s->snd_nxt - s->snd_una; if (fl > s->mss) fl = s->mss;
            s->ssthresh = fl > 2 * s->mss ? fl : 2 * s->mss; s->cwnd = s->ssthresh + 3 * s->mss; s->fast_rtx = true;
            s->in_recovery = true; s->recover = s->snd_nxt;
        } else if (s->dupacks > 3) s->cwnd += s->mss;
    }
    if (SEQ_LE(s->snd_una, ack)) s->snd_wnd = win;

    // data and FIN
    bool can_rx = s->state == TCP_ESTABLISHED || s->state == TCP_FIN_WAIT_1 || s->state == TCP_FIN_WAIT_2;
    if (!can_rx) {
        if (s->state == TCP_TIME_WAIT && (flags & F_FIN)) { s->need_ack = true; s->tw_deadline = now(st) + TIME_WAIT_MS; }
        else if (dlen || (flags & F_FIN)) s->need_ack = true;
        return;
    }
    if (!dlen && !(flags & F_FIN)) return;

    u32 s2 = seq;
    if (SEQ_LT(s2, s->rcv_nxt)) {                                  // retransmission overlapping data we already have
        u32 skip = s->rcv_nxt - s2;
        if (skip > dlen || (skip == dlen && !(flags & F_FIN))) { s->need_ack = true; return; }   // wholly old: re-ACK it, our earlier ACK may have been lost
        data += skip; dlen -= skip; s2 = s->rcv_nxt;
    }
    if (s2 != s->rcv_nxt) {                                        // a gap: buffer one block, ask again with a duplicate ACK
        u32 off = s2 - s->rcv_nxt;
        s->need_ack = true;
        if (!dlen || (s32)off < 0 || off + dlen > rx_free(s)) { st->dropped_ooo++; return; }
        u32 lo = off, hi = off + dlen;
        if (s->ooo_len == 0) { s->ooo_off = off; s->ooo_len = dlen; }
        else if (off <= s->ooo_off + s->ooo_len && hi >= s->ooo_off) {
            u32 nlo = lo < s->ooo_off ? lo : s->ooo_off, nhi = hi > s->ooo_off + s->ooo_len ? hi : s->ooo_off + s->ooo_len;
            s->ooo_off = nlo; s->ooo_len = nhi - nlo;
        } else { st->dropped_ooo++; return; }                       // a second, disjoint block: dropped, the peer resends
        for (u32 i = 0; i < dlen; i++) s->rx[(s->rx_head + s->rx_count + off + i) % TCP_RXBUF] = data[i];
        return;
    }
    u32 n = dlen < rx_free(s) ? dlen : rx_free(s);
    for (u32 i = 0; i < n; i++) s->rx[(s->rx_head + s->rx_count + i) % TCP_RXBUF] = data[i];
    s->rx_count += n; s->rcv_nxt += n;
    if (s->ooo_len) {                                              // did this fill the gap in front of the buffered block?
        if (s->ooo_off <= n) {
            u32 end = s->ooo_off + s->ooo_len;
            if (end > n) { u32 extra = end - n; s->rx_count += extra; s->rcv_nxt += extra; n += extra; }
            s->ooo_len = 0;
        } else s->ooo_off -= n;
    }
    if (dlen) s->need_ack = true;
    if ((flags & F_FIN) && n >= dlen && !s->ooo_len) {
        s->rcv_nxt++; s->peer_fin = true; s->need_ack = true;
        if (s->state == TCP_ESTABLISHED) s->state = TCP_CLOSE_WAIT;
        else if (s->state == TCP_FIN_WAIT_1) s->state = s->fin_acked ? TCP_TIME_WAIT : TCP_CLOSING;
        else if (s->state == TCP_FIN_WAIT_2) s->state = TCP_TIME_WAIT;
        if (s->state == TCP_TIME_WAIT) s->tw_deadline = now(st) + TIME_WAIT_MS;
    }
}

// output / timers

static void retransmit(tcp_stack_t *st, tcp_sock_t *s) {
    st->retransmits++;
    if (s->state == TCP_SYN_SENT) { emit(st, s, s->iss, F_SYN, 0, 0); return; }
    if (s->state == TCP_SYN_RCVD) { emit(st, s, s->iss, F_SYN | F_ACK, 0, 0); return; }
    u32 infl = inflight_data(s);
    if (infl) { u32 n = infl < s->mss ? infl : s->mss; emit(st, s, s->snd_una, F_PSH, 0, n); }
    else if (s->fin_sent && !s->fin_acked) emit(st, s, s->snd_nxt - 1, F_FIN, 0, 0);
}

static void sock_output(tcp_stack_t *st, tcp_sock_t *s) {
    u32 t = now(st);
    if (s->state == TCP_SYN_SENT) {
        if (!s->syn_sent) { s->syn_sent = true; s->snd_nxt = s->iss + 1; s->rtt_valid = true; s->rtt_seq = s->snd_nxt; s->rtt_sent = t; emit(st, s, s->iss, F_SYN, 0, 0); arm_timer(st, s); }
        return;
    }
    if (s->state == TCP_SYN_RCVD) {
        if (!s->syn_sent) { s->syn_sent = true; s->snd_nxt = s->iss + 1; s->rtt_valid = true; s->rtt_seq = s->snd_nxt; s->rtt_sent = t; emit(st, s, s->iss, F_SYN | F_ACK, 0, 0); arm_timer(st, s); }
        return;
    }
    if (s->state == TCP_CLOSED || s->state == TCP_LISTEN) return;

    bool can_tx = s->state == TCP_ESTABLISHED || s->state == TCP_CLOSE_WAIT || s->state == TCP_FIN_WAIT_1 || s->state == TCP_CLOSING || s->state == TCP_LAST_ACK;
    bool sent = false;
    if (s->fast_rtx) { s->fast_rtx = false; retransmit(st, s); sent = true; }
    if (can_tx) {
        for (;;) {
            u32 infl = inflight_data(s);
            u32 unsent = s->tx_count - infl;
            u32 wnd = s->snd_wnd < s->cwnd ? s->snd_wnd : s->cwnd;
            u32 room = wnd > infl ? wnd - infl : 0;
            if (!unsent || !room) break;
            u32 n = unsent < s->mss ? unsent : s->mss;
            if (n > room) n = room;
            if (n < s->mss && n < unsent && infl) break;                      // hold back slivers while data is in flight
            if (!s->rtt_valid) { s->rtt_valid = true; s->rtt_seq = s->snd_nxt + n; s->rtt_sent = t; }
            emit(st, s, s->snd_nxt, (n == unsent) ? F_PSH : 0, infl, n);
            s->snd_nxt += n; sent = true;
            if (!s->rtx_on) arm_timer(st, s);
        }
        if (s->fin_pending && !s->fin_sent && s->tx_count == inflight_data(s)) {
            emit(st, s, s->snd_nxt, F_FIN, 0, 0);
            s->snd_nxt++; s->fin_sent = true; s->fin_pending = false; sent = true;
            if (s->state == TCP_ESTABLISHED) s->state = TCP_FIN_WAIT_1; else if (s->state == TCP_CLOSE_WAIT) s->state = TCP_LAST_ACK;
            if (!s->rtx_on) arm_timer(st, s);
        }
        // zero window with data waiting and nothing in flight: probe with one byte so a lost window update can't deadlock
        if (!sent && s->snd_wnd == 0 && s->tx_count > inflight_data(s) && inflight_data(s) == 0 && !s->rtx_on) arm_timer(st, s);
    }
    if (s->need_ack && !sent) emit(st, s, s->snd_nxt, 0, 0, 0);
}

void tcp_poll(tcp_stack_t *st) {
    u32 t = now(st);
    for (int i = 0; i < st->nrst; i++) {
        tcp_rst_t *r = &st->rstq[i];
        emit_raw(st, r->src, r->dst, r->sport, r->dport, r->seq, r->ack, r->flags, 0, false, NULL, 0, NULL, 0);
        st->resets_sent++;
    }
    st->nrst = 0;
    for (int i = 0; i < TCP_MAX_SOCKS; i++) {
        tcp_sock_t *s = &st->socks[i];
        if (!s->used) continue;
        if (s->state == TCP_TIME_WAIT && TIME_GE(t, s->tw_deadline)) set_closed(s, 0);
        if (s->rtx_on && TIME_GE(t, s->rtx_deadline)) {
            bool probe = s->snd_wnd == 0 && s->state != TCP_SYN_SENT && s->state != TCP_SYN_RCVD;
            u32 maxr = (s->state == TCP_SYN_SENT || s->state == TCP_SYN_RCVD) ? MAX_RETRIES_SYN : MAX_RETRIES_DATA;
            if (!probe && ++s->rtx_count > maxr) { set_closed(s, TCP_E_TIMEDOUT); }
            else {
                s->rto = s->rto * 2 > RTO_MAX ? RTO_MAX : s->rto * 2;
                u32 fl = s->snd_nxt - s->snd_una; if (fl > s->mss) fl = s->mss;
                s->ssthresh = fl > 2 * s->mss ? fl : 2 * s->mss; s->cwnd = s->mss; s->rtt_valid = false; s->dupacks = 0;
                s->in_recovery = true; s->recover = s->snd_nxt;
                if (probe && inflight_data(s) == 0 && s->tx_count > 0) {          // window probe: one byte of new data
                    emit(st, s, s->snd_nxt, 0, 0, 1); s->snd_nxt++; st->retransmits++;
                } else retransmit(st, s);
                arm_timer(st, s);
            }
        }
        if (s->state != TCP_CLOSED) sock_output(st, s);
        if (s->state == TCP_CLOSED && s->released) s->used = false;
    }
}

// socket API

int tcp_connect(tcp_stack_t *st, u32 ip, u16 port) {
    int h; tcp_sock_t *s = alloc_sock(st, &h);
    if (!s) return TCP_E_NOSOCK;
    for (;;) {                                                     // unused ephemeral port
        u16 p = st->next_port++; if (st->next_port < 49152) st->next_port = 49152;
        bool busy = false;
        for (int i = 0; i < TCP_MAX_SOCKS; i++) if (&st->socks[i] != s && st->socks[i].used && st->socks[i].lport == p) busy = true;
        if (!busy) { s->lport = p; break; }
    }
    s->rip = ip; s->rport = port; s->iss = new_iss(st); s->snd_una = s->snd_nxt = s->iss; s->state = TCP_SYN_SENT;
    return h;
}

int tcp_listen(tcp_stack_t *st, u16 port) {
    if (find_listener(st, port) >= 0) return TCP_E_INVAL;
    int h; tcp_sock_t *s = alloc_sock(st, &h);
    if (!s) return TCP_E_NOSOCK;
    s->lport = port; s->state = TCP_LISTEN;
    return h;
}

int tcp_accept(tcp_stack_t *st, int l) {
    for (int i = 0; i < TCP_MAX_SOCKS; i++) {
        tcp_sock_t *s = &st->socks[i];
        if (s->used && s->listener == l && !s->accepted && (s->state == TCP_ESTABLISHED || s->state == TCP_CLOSE_WAIT)) { s->accepted = true; return i; }
    }
    return -1;
}

int tcp_write(tcp_stack_t *st, int h, const void *data, u32 len) {
    tcp_sock_t *s = hsock(st, h);
    if (!s) return TCP_E_INVAL;
    if (s->err) return s->err;
    if (s->fin_pending || s->fin_sent || s->state == TCP_CLOSED || s->state == TCP_LISTEN || s->state == TCP_FIN_WAIT_1 ||
        s->state == TCP_FIN_WAIT_2 || s->state == TCP_CLOSING || s->state == TCP_LAST_ACK || s->state == TCP_TIME_WAIT) return TCP_E_PIPE;
    u32 room = TCP_TXBUF - s->tx_count;
    u32 n = len < room ? len : room;
    const u8 *d = (const u8 *)data;
    for (u32 i = 0; i < n; i++) s->tx[(s->tx_head + s->tx_count + i) % TCP_TXBUF] = d[i];
    s->tx_count += n;
    return (int)n;
}

int tcp_read(tcp_stack_t *st, int h, void *buf, u32 max) {
    tcp_sock_t *s = hsock(st, h);
    if (!s) return TCP_E_INVAL;
    if (s->rx_count == 0) {
        if (s->err) return s->err;
        if (s->peer_fin || s->state == TCP_CLOSED) return -1;       // clean EOF
        return 0;
    }
    u32 n = max < s->rx_count ? max : s->rx_count;
    u8 *o = (u8 *)buf;
    for (u32 i = 0; i < n; i++) o[i] = s->rx[(s->rx_head + i) % TCP_RXBUF];
    s->rx_head = (s->rx_head + n) % TCP_RXBUF; s->rx_count -= n;
    if (s->last_adv == 0 && adv_window(s) > 0) s->need_ack = true;  // window update: the peer may be stalled on a zero window
    return (int)n;
}

int tcp_close(tcp_stack_t *st, int h) {
    tcp_sock_t *s = hsock(st, h);
    if (!s) return TCP_E_INVAL;
    s->released = true;
    switch (s->state) {
        case TCP_CLOSED: case TCP_LISTEN: case TCP_SYN_SENT: s->state = TCP_CLOSED; s->rtx_on = false; s->used = false; break;
        case TCP_SYN_RCVD: case TCP_ESTABLISHED: case TCP_CLOSE_WAIT: s->fin_pending = true; break;
        default: break;
    }
    return 0;
}

tcp_state_t tcp_state(const tcp_stack_t *st, int h) { tcp_sock_t *s = hsock(st, h); return s ? s->state : TCP_CLOSED; }
int  tcp_error(const tcp_stack_t *st, int h) { tcp_sock_t *s = hsock(st, h); return s ? s->err : TCP_E_INVAL; }
u32  tcp_writable(const tcp_stack_t *st, int h) { tcp_sock_t *s = hsock(st, h); return s ? TCP_TXBUF - s->tx_count : 0; }
u32  tcp_readable(const tcp_stack_t *st, int h) { tcp_sock_t *s = hsock(st, h); return s ? s->rx_count : 0; }
bool tcp_connected(const tcp_stack_t *st, int h) {
    tcp_sock_t *s = hsock(st, h);
    return s && s->state != TCP_SYN_SENT && s->state != TCP_SYN_RCVD && s->state != TCP_CLOSED && s->state != TCP_LISTEN;
}

// blocking helpers

static void spin(tcp_stack_t *st) { if (st->ops.pump) st->ops.pump(st->ops.ctx); tcp_poll(st); }

int tcp_connect_wait(tcp_stack_t *st, u32 ip, u16 port, u32 timeout_ms) {
    int h = tcp_connect(st, ip, port);
    if (h < 0) return h;
    u32 t0 = now(st);
    for (;;) {
        spin(st);
        if (tcp_connected(st, h)) return h;
        int e = tcp_error(st, h);
        if (e) { tcp_close(st, h); return e; }
        if ((u32)(now(st) - t0) >= timeout_ms) { tcp_close(st, h); return TCP_E_TIMEDOUT; }
    }
}

int tcp_write_all(tcp_stack_t *st, int h, const void *data, u32 len, u32 timeout_ms) {
    const u8 *d = (const u8 *)data; u32 done = 0, t0 = now(st);
    while (done < len) {
        int n = tcp_write(st, h, d + done, len - done);
        if (n < 0) return n;
        done += (u32)n;
        if (done >= len) break;
        spin(st);
        if ((u32)(now(st) - t0) >= timeout_ms) return TCP_E_TIMEDOUT;
    }
    return (int)done;
}

int tcp_read_wait(tcp_stack_t *st, int h, void *buf, u32 max, u32 timeout_ms) {
    u32 t0 = now(st);
    for (;;) {
        int n = tcp_read(st, h, buf, max);
        if (n != 0) return n;
        spin(st);
        if ((u32)(now(st) - t0) >= timeout_ms) return 0;
    }
}

void tcp_flush_close(tcp_stack_t *st, int h, u32 timeout_ms) {
    tcp_close(st, h);
    u32 t0 = now(st);
    while (hsock(st, h) && st->socks[h].used && (u32)(now(st) - t0) < timeout_ms) spin(st);
}
