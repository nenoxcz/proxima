// tcp.c - TCP for Proxima OS: connect, listen/accept, send, receive, close.
//
// What it does: the three-way handshake both ways, in-order delivery into a
// 16 KB receive ring per connection, a 16 KB send ring, the peer's window
// and MSS, retransmission on a timer (RFC 6298 RTT estimate, backoff, give
// up after TCP_TRIES), fast retransmit on three duplicate ACKs, a simple
// congestion window (slow start, halve on loss), zero-window probes, FIN in
// both directions, RST, and a short TIME_WAIT.
//
// Segments that arrive past a hole are kept (up to four pieces, stored in
// place in the receive ring) and joined when the hole fills.
//
// What it leaves out: no SACK, no window scaling or timestamps (window
// at most 64 KB), no urgent data, no half-close from the program side
// (close means done sending and receiving), no Nagle and no delayed ACK.
//
// Everything runs under net_lock: frames come in through net.c's deliver()
// (core 0's interrupt or any core polling), timers from net_tick on core 0,
// and the program's calls from its own core. Programs wait the same way as
// for UDP: they sleep and the card's interrupt wakes them.

#include <stdint.h>
#include <stddef.h>
#include "net.h"
#include "net_int.h"
#include "kstring.h"
#include "mm.h"
#include "sched.h"
#include "serial.h"
#include "e1000.h"
#include "smp.h"

#define TCP_N        16
#define RBUF         16384
#define SBUF         16384
#define TCP_MSS      1460
#define BACKLOG      4
#define TCP_TRIES    8          // retransmissions before giving up
#define RTO_INIT     1000       // ms
#define RTO_MIN      200
#define RTO_MAX      30000
#define TIME_WAIT_MS 2000       // short: nothing here reuses ports quickly

enum {
    T_FREE, T_LISTEN, T_SYN_SENT, T_SYN_RCVD, T_EST, T_FIN_WAIT1, T_FIN_WAIT2,
    T_CLOSE_WAIT, T_CLOSING, T_LAST_ACK, T_TIME_WAIT, T_DEAD
};
static const char* const tcp_state_name[] = {
    "free", "listen", "syn-sent", "syn-rcvd", "open", "fin-wait1", "fin-wait2",
    "close-wait", "closing", "last-ack", "time-wait", "dead"
};

enum { F_FIN = 1, F_SYN = 2, F_RST = 4, F_PSH = 8, F_ACK = 16 };

typedef struct {
    uint8_t state;
    uint8_t gen;            // handle = index | gen << 8: an old handle stops working
    uint8_t err;            // why it died: TCP_E*
    uint8_t closed;         // the program closed it (or died)
    uint8_t accepted;       // handed to a program (children of a listener wait until then)
    uint8_t fin_sent, fin_in;
    uint8_t dupacks, rtx_n, rtt_on, in_rec;
    int8_t parent;          // listener index while waiting to be accepted
    void* owner;            // process_t*
    uint32_t rip;
    uint16_t rport, lport;
    uint16_t mss;
    uint32_t iss, snd_una, snd_nxt, snd_wnd, cwnd, ssthresh;
    uint32_t rcv_nxt;
    uint32_t fin_seq, recover;     // where our FIN sits; end of the loss being repaired
    uint32_t rtt_seq, srtt_us, rttvar_us, rto_ms;
    uint64_t rtt_start_us, rtx_at_ms, tw_until_ms;
    uint8_t* rbuf; uint32_t r_head, r_len;              // received, not yet read
    struct { uint32_t start, end; } ooo[4];             // pieces past a hole, already in rbuf
    uint8_t n_ooo;
    uint8_t* sbuf; uint32_t s_head, s_len, s_sent;      // from snd_una: sent (s_sent), then unsent
} tcb_t;

static tcb_t tcb[TCP_N];
static uint16_t next_port = 49152;
uint64_t tcp_seg_in, tcp_seg_out, tcp_retrans, tcp_dropped_ooo;   // ooo: arrived past a hole
uint32_t tcp_drop_every;        // test knob: lose every Nth segment, each way
static uint32_t drop_count, drop_out_count;
static uint8_t frame[1514];

static uint64_t now_us(void) {
    uint64_t lo, hi;
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    uint64_t t = (hi << 32) | lo;
    return tsc_per_ms ? t * 1000 / tsc_per_ms : sched_now_ms() * 1000;
}

static inline int seq_lt(uint32_t a, uint32_t b) { return (int32_t)(a - b) < 0; }
static inline int seq_le(uint32_t a, uint32_t b) { return (int32_t)(a - b) <= 0; }

static uint32_t new_iss(uint32_t rip, uint16_t rport, uint16_t lport) {
    uint64_t lo, hi;
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    uint64_t x = ((hi << 32) | lo) ^ ((uint64_t)rip << 16) ^ ((uint64_t)rport << 40) ^ lport;
    x ^= x >> 33; x *= 0xff51afd7ed558ccdULL; x ^= x >> 33;
    return (uint32_t)x;
}

// --- Sending ----------------------------------------------------------------

static uint16_t rcv_window(const tcb_t* t) {
    uint32_t free = t->rbuf ? RBUF - t->r_len : 0;
    return (uint16_t)(free > 65535 ? 65535 : free);
}

static void send_raw(uint32_t dst, uint16_t sport, uint16_t dport, uint32_t seq, uint32_t ack,
                     uint8_t flags, uint16_t win, const uint8_t* opt, uint32_t optlen,
                     const tcb_t* t, uint32_t off, uint32_t len) {
    uint8_t* s = frame + 34;
    uint32_t hl = 20 + optlen;
    put16(s, sport); put16(s + 2, dport);
    put32(s + 4, seq); put32(s + 8, ack);
    s[12] = (uint8_t)((hl / 4) << 4); s[13] = flags;
    put16(s + 14, win); put16(s + 16, 0); put16(s + 18, 0);
    if (optlen) memcpy(s + 20, opt, optlen);
    // Data straight out of the send ring (it may wrap)
    if (len) {
        uint32_t at = (t->s_head + off) % SBUF;
        uint32_t first = len < SBUF - at ? len : SBUF - at;
        memcpy(s + hl, t->sbuf + at, first);
        if (first < len) memcpy(s + hl + first, t->sbuf, len - first);
    }
    uint32_t tl = hl + len;
    uint32_t sum = (my_ip >> 16) + (my_ip & 0xFFFF) + (dst >> 16) + (dst & 0xFFFF) + 6 + tl;
    put16(s + 16, net_csum(s, tl, sum));
    tcp_seg_out++;
    if (tcp_drop_every && ++drop_out_count % tcp_drop_every == 0) return;   // loss test
    ip_send_locked(frame, dst, 6, tl);
}

static void send_ctl(tcb_t* t, uint8_t flags, uint32_t seq) {
    uint8_t opt[4] = { 2, 4, TCP_MSS >> 8, TCP_MSS & 0xFF };
    int syn = flags & F_SYN;
    send_raw(t->rip, t->lport, t->rport, seq, (flags & F_ACK) ? t->rcv_nxt : 0, flags,
             rcv_window(t), syn ? opt : NULL, syn ? 4 : 0, t, 0, 0);
}

static void send_ack(tcb_t* t) { send_ctl(t, F_ACK, t->snd_nxt); }

// Answer a segment that belongs to nothing
static void send_reset_for(uint32_t src, uint16_t sport, uint16_t dport, uint32_t seq,
                           uint32_t ack, uint8_t flags, uint32_t seglen) {
    if (flags & F_RST) return;
    if (flags & F_ACK)
        send_raw(src, dport, sport, ack, 0, F_RST, 0, NULL, 0, NULL, 0, 0);
    else
        send_raw(src, dport, sport, 0, seq + seglen, F_RST | F_ACK, 0, NULL, 0, NULL, 0, 0);
}

static void arm(tcb_t* t, uint64_t now) { t->rtx_at_ms = now + t->rto_ms; }


// Send what the windows allow, then the FIN once everything is out
static void output(tcb_t* t) {
    if (t->state != T_EST && t->state != T_CLOSE_WAIT &&
        t->state != T_FIN_WAIT1 && t->state != T_CLOSING && t->state != T_LAST_ACK) return;
    uint64_t now = sched_now_ms();
    uint32_t wnd = t->snd_wnd < t->cwnd ? t->snd_wnd : t->cwnd;
    while (!t->fin_sent && t->s_sent < t->s_len && t->s_sent < wnd) {
        uint32_t n = t->s_len - t->s_sent;
        if (n > t->mss) n = t->mss;
        if (n > wnd - t->s_sent) n = wnd - t->s_sent;
        if (!t->rtt_on) {
            t->rtt_on = 1;
            t->rtt_seq = t->snd_nxt;
            t->rtt_start_us = now_us();
        }
        send_raw(t->rip, t->lport, t->rport, t->snd_nxt, t->rcv_nxt, F_ACK | F_PSH,
                 rcv_window(t), NULL, 0, t, t->s_sent, n);
        if (t->snd_una == t->snd_nxt) arm(t, now);
        t->s_sent += n;
        t->snd_nxt += n;
    }
    // Peer's window shut with data waiting: the timer probes it
    if (t->s_sent < t->s_len && t->snd_una == t->snd_nxt && !t->rtx_at_ms) arm(t, now);
    if (t->closed && !t->fin_sent && t->s_sent == t->s_len &&
        (t->state == T_EST || t->state == T_CLOSE_WAIT)) {
        send_ctl(t, F_FIN | F_ACK, t->snd_nxt);
        if (t->snd_una == t->snd_nxt) arm(t, now);
        t->fin_sent = 1;
        t->fin_seq = t->snd_nxt;
        t->snd_nxt++;
        t->state = t->state == T_EST ? T_FIN_WAIT1 : T_LAST_ACK;
    }
}

// --- Table ------------------------------------------------------------------

static void tcb_free(tcb_t* t) {
    if (t->rbuf) kfree(t->rbuf);
    if (t->sbuf) kfree(t->sbuf);
    uint8_t g = t->gen;
    memset(t, 0, sizeof *t);
    t->gen = g;
}

static tcb_t* tcb_new(void) {
    for (int i = 0; i < TCP_N; i++) {
        if (tcb[i].state != T_FREE) continue;
        tcb_t* t = &tcb[i];
        uint8_t g = (uint8_t)(t->gen + 1);
        memset(t, 0, sizeof *t);
        t->gen = g ? g : 1;
        t->parent = -1;
        t->mss = 536;
        t->rto_ms = RTO_INIT;
        t->cwnd = 10 * TCP_MSS;
        t->ssthresh = 65535;
        return t;
    }
    return NULL;
}

static int tcb_buffers(tcb_t* t) {
    t->rbuf = (uint8_t*)kmalloc(RBUF);
    t->sbuf = (uint8_t*)kmalloc(SBUF);
    return t->rbuf && t->sbuf;
}

// Done with on our side and the program has let go: free it now
static void maybe_free(tcb_t* t) {
    if (t->state == T_DEAD && (t->closed || (!t->accepted && t->parent >= 0))) tcb_free(t);
}

static void die(tcb_t* t, uint8_t err) {
    t->state = T_DEAD;
    if (!t->err) t->err = err;
    t->rtx_at_ms = 0;
    maybe_free(t);
}

static tcb_t* find(uint32_t rip, uint16_t rport, uint16_t lport) {
    for (int i = 0; i < TCP_N; i++) {
        tcb_t* t = &tcb[i];
        if (t->state > T_LISTEN && t->state != T_DEAD &&
            t->rip == rip && t->rport == rport && t->lport == lport) return t;
    }
    return NULL;
}

static int port_in_use(uint16_t p) {
    for (int i = 0; i < TCP_N; i++) if (tcb[i].state != T_FREE && tcb[i].lport == p) return 1;
    return 0;
}

// --- Receiving ----------------------------------------------------------------

static void rtt_sample(tcb_t* t, uint32_t r_us) {
    if (!t->srtt_us) {
        t->srtt_us = r_us;
        t->rttvar_us = r_us / 2;
    } else {
        uint32_t d = t->srtt_us > r_us ? t->srtt_us - r_us : r_us - t->srtt_us;
        t->rttvar_us = (3 * t->rttvar_us + d) / 4;
        t->srtt_us = (7 * t->srtt_us + r_us) / 8;
    }
    uint32_t rto = (t->srtt_us + 4 * t->rttvar_us) / 1000;
    t->rto_ms = rto < RTO_MIN ? RTO_MIN : rto > RTO_MAX ? RTO_MAX : rto;
}

// Send the oldest unacknowledged segment again (or the FIN). snd_nxt never
// moves back, so an ACK for data sent before the loss is still taken.
static void resend_first(tcb_t* t) {
    t->rtt_on = 0;      // Karn: no RTT sample across a segment sent twice
    tcp_retrans++;
    if (t->s_sent) {
        uint32_t n = t->s_sent < t->mss ? t->s_sent : t->mss;
        send_raw(t->rip, t->lport, t->rport, t->snd_una, t->rcv_nxt, F_ACK | F_PSH,
                 rcv_window(t), NULL, 0, t, 0, n);
    } else if (t->fin_sent && t->snd_una == t->fin_seq) {
        send_ctl(t, F_FIN | F_ACK, t->fin_seq);
    }
}

static void take_ack(tcb_t* t, uint32_t ack, uint16_t win, uint32_t datalen, uint8_t flags) {
    if (seq_lt(t->snd_una, ack) && seq_le(ack, t->snd_nxt)) {
        uint32_t acked = ack - t->snd_una;
        uint32_t d = acked < t->s_sent ? acked : t->s_sent;
        t->s_head = (t->s_head + d) % SBUF;
        t->s_len -= d;
        t->s_sent -= d;
        t->snd_una = ack;
        if (t->rtt_on && seq_lt(t->rtt_seq, ack)) {
            rtt_sample(t, (uint32_t)(now_us() - t->rtt_start_us));
            t->rtt_on = 0;
        }
        t->rtx_n = 0;
        t->dupacks = 0;
        if (t->in_rec) {
            // Repairing a loss: an ACK short of `recover` means the next
            // segment was lost too, so send it now instead of waiting
            if (seq_lt(ack, t->recover)) resend_first(t);
            else { t->in_rec = 0; t->cwnd = t->ssthresh; }
        } else if (t->cwnd < t->ssthresh) t->cwnd += t->mss;                 // slow start
        else t->cwnd += (uint32_t)t->mss * t->mss / (t->cwnd ? t->cwnd : 1); // then gently
        if (t->cwnd > 65535) t->cwnd = 65535;
        t->rtx_at_ms = t->snd_una == t->snd_nxt ? 0 : sched_now_ms() + t->rto_ms;
    } else if (ack == t->snd_una && t->snd_una != t->snd_nxt && !datalen &&
               !(flags & (F_SYN | F_FIN)) && win == t->snd_wnd && !t->in_rec) {
        if (++t->dupacks == 3) {                                            // fast retransmit
            uint32_t flight = t->snd_nxt - t->snd_una;
            t->ssthresh = flight / 2 > 2u * t->mss ? flight / 2 : 2u * t->mss;
            t->cwnd = t->ssthresh;
            t->in_rec = 1;
            t->recover = t->snd_nxt;
            resend_first(t);
        }
    }
    t->snd_wnd = win;
}

void tcp_in(uint32_t src, const uint8_t* s, uint32_t len) {
    if (len < 20) return;
    uint32_t sum = (src >> 16) + (src & 0xFFFF) + (my_ip >> 16) + (my_ip & 0xFFFF) + 6 + len;
    if (net_csum(s, len, sum) != 0) return;
    uint32_t hl = (uint32_t)(s[12] >> 4) * 4;
    if (hl < 20 || hl > len) return;
    tcp_seg_in++;
    if (tcp_drop_every && ++drop_count % tcp_drop_every == 0) return;   // loss test

    uint16_t sport = be16(s), dport = be16(s + 2);
    uint32_t seq = be32(s + 4), ack = be32(s + 8);
    uint8_t flags = s[13];
    uint16_t win = be16(s + 14);
    const uint8_t* data = s + hl;
    uint32_t dlen = len - hl;
    uint16_t peer_mss = 536;
    for (uint32_t i = 20; i + 1 < hl;) {            // options: only MSS matters here
        uint8_t k = s[i];
        if (k == 0) break;
        if (k == 1) { i++; continue; }
        uint8_t l = s[i + 1];
        if (l < 2 || i + l > hl) break;
        if (k == 2 && l == 4) peer_mss = be16(s + i + 2);
        i += l;
    }
    if (peer_mss > TCP_MSS) peer_mss = TCP_MSS;
    uint32_t seglen = dlen + ((flags & F_SYN) ? 1 : 0) + ((flags & F_FIN) ? 1 : 0);

    tcb_t* t = find(src, sport, dport);
    if (!t) {
        // A listener?
        tcb_t* l = NULL;
        for (int i = 0; i < TCP_N; i++)
            if (tcb[i].state == T_LISTEN && tcb[i].lport == dport) l = &tcb[i];
        if (!l || (flags & (F_RST | F_ACK)) || !(flags & F_SYN)) {
            send_reset_for(src, sport, dport, seq, ack, flags, seglen);
            return;
        }
        int waiting = 0, li = (int)(l - tcb);
        for (int i = 0; i < TCP_N; i++)
            if (tcb[i].state != T_FREE && tcb[i].parent == li && !tcb[i].accepted) waiting++;
        if (waiting >= BACKLOG) return;              // full: the peer will try again
        tcb_t* c = tcb_new();
        if (!c) return;
        if (!tcb_buffers(c)) { tcb_free(c); return; }
        c->state = T_SYN_RCVD;
        c->parent = (int8_t)li;
        c->rip = src; c->rport = sport; c->lport = dport;
        c->rcv_nxt = seq + 1;
        c->iss = new_iss(src, sport, dport);
        c->snd_una = c->iss;
        c->snd_nxt = c->iss + 1;
        c->snd_wnd = win;
        c->mss = peer_mss;
        send_ctl(c, F_SYN | F_ACK, c->iss);
        arm(c, sched_now_ms());
        return;
    }

    if (t->state == T_SYN_SENT) {
        if ((flags & F_ACK) && ack != t->iss + 1) {
            send_reset_for(src, sport, dport, seq, ack, flags, seglen);
            return;
        }
        if (flags & F_RST) {
            if (flags & F_ACK) die(t, TCP_EREFUSED);
            return;
        }
        if (!(flags & F_SYN) || !(flags & F_ACK)) return;   // no simultaneous open
        t->rcv_nxt = seq + 1;
        t->snd_una = ack;
        t->snd_wnd = win;
        t->mss = peer_mss;
        t->rtx_n = 0;
        t->rtx_at_ms = 0;
        t->state = T_EST;
        send_ack(t);
        output(t);
        return;
    }

    // Synchronized states: is the segment in our window?
    uint32_t rwnd = rcv_window(t);
    int in_window = seglen == 0
        ? (rwnd == 0 ? seq == t->rcv_nxt : seq_le(t->rcv_nxt, seq) && seq_lt(seq, t->rcv_nxt + rwnd))
        : (rwnd > 0 && seq_lt(seq, t->rcv_nxt + rwnd) && seq_lt(t->rcv_nxt, seq + seglen));
    if (flags & F_RST) {
        if (seq == t->rcv_nxt) die(t, TCP_ERESET);
        else if (in_window) send_ack(t);            // challenge ACK (RFC 5961)
        return;
    }
    if (flags & F_SYN) {
        if (t->state == T_SYN_RCVD && seq + 1 == t->rcv_nxt) {   // our SYN-ACK was lost
            send_ctl(t, F_SYN | F_ACK, t->iss);
            return;
        }
        send_ack(t);
        return;
    }
    if (!in_window) {
        if (seglen) { send_ack(t); tcp_dropped_ooo++; }
        return;
    }
    if (!(flags & F_ACK)) return;

    if (t->state == T_SYN_RCVD) {
        if (ack != t->iss + 1) { send_reset_for(src, sport, dport, seq, ack, flags, seglen); return; }
        t->snd_una = ack;
        t->snd_wnd = win;
        t->rtx_n = 0;
        t->rtx_at_ms = 0;
        t->state = T_EST;                            // waits in the listener's queue
    } else {
        if (seq_lt(t->snd_nxt, ack)) { send_ack(t); return; }   // acks what we never sent
        take_ack(t, ack, win, dlen, flags);
    }

    // Our FIN acknowledged?
    if (t->fin_sent && seq_lt(t->fin_seq, t->snd_una)) {
        if (t->state == T_FIN_WAIT1) t->state = T_FIN_WAIT2;
        else if (t->state == T_CLOSING) { t->state = T_TIME_WAIT; t->tw_until_ms = sched_now_ms() + TIME_WAIT_MS; }
        else if (t->state == T_LAST_ACK) { die(t, 0); return; }
    }

    int need_ack = 0;
    if (dlen && (t->state == T_EST || t->state == T_FIN_WAIT1 || t->state == T_FIN_WAIT2)) {
        if (seq_le(seq + dlen, t->rcv_nxt)) {       // all of it we have already
            seq += dlen; dlen = 0;                  // keeps seq + dlen for the FIN test
            goto dup;
        }
        if (seq_lt(seq, t->rcv_nxt)) {              // starts with bytes we have: skip them
            uint32_t skip = t->rcv_nxt - seq;
            data += skip; dlen -= skip; seq = t->rcv_nxt;
        }
        uint32_t off = seq - t->rcv_nxt;
        uint32_t room = RBUF - t->r_len;
        uint32_t n = off >= room ? 0 : (dlen < room - off ? dlen : room - off);
        if (n) {
            uint32_t at = (t->r_head + t->r_len + off) % RBUF;
            uint32_t first = n < RBUF - at ? n : RBUF - at;
            memcpy(t->rbuf + at, data, first);
            if (first < n) memcpy(t->rbuf, data + first, n - first);
        }
        if (n && off == 0) {
            t->r_len += n;
            t->rcv_nxt += n;
            // Join the pieces that were waiting behind the hole
            for (int again = 1; again;) {
                again = 0;
                for (int i = 0; i < t->n_ooo; i++) {
                    if (seq_lt(t->rcv_nxt, t->ooo[i].start)) continue;
                    if (seq_lt(t->rcv_nxt, t->ooo[i].end)) {
                        t->r_len += t->ooo[i].end - t->rcv_nxt;
                        t->rcv_nxt = t->ooo[i].end;
                    }
                    t->ooo[i] = t->ooo[--t->n_ooo];
                    again = 1;
                    break;
                }
            }
        } else if (n) {
            // Past a hole: remember the piece (merged with one it touches)
            uint32_t a = seq, b = seq + n;
            int merged = 0;
            for (int i = 0; i < t->n_ooo && !merged; i++) {
                if (seq_lt(t->ooo[i].end, a) || seq_lt(b, t->ooo[i].start)) continue;
                if (seq_lt(a, t->ooo[i].start)) t->ooo[i].start = a;
                if (seq_lt(t->ooo[i].end, b)) t->ooo[i].end = b;
                merged = 1;
            }
            if (!merged && t->n_ooo < 4) { t->ooo[t->n_ooo].start = a; t->ooo[t->n_ooo].end = b; t->n_ooo++; }
            tcp_dropped_ooo++;                      // counted: arrived out of order
        }
        if (n < dlen || off) flags &= (uint8_t)~F_FIN;  // a FIN only counts in order
    dup:
        need_ack = 1;
    }
    if ((flags & F_FIN) && seq + dlen == t->rcv_nxt) {
        t->rcv_nxt++;
        t->fin_in = 1;
        need_ack = 1;
        if (t->state == T_EST) t->state = T_CLOSE_WAIT;
        else if (t->state == T_FIN_WAIT1) t->state = T_CLOSING;
        else if (t->state == T_FIN_WAIT2) { t->state = T_TIME_WAIT; t->tw_until_ms = sched_now_ms() + TIME_WAIT_MS; }
    }
    if (need_ack) send_ack(t);
    output(t);
}

// --- Timers (net_tick, core 0) -------------------------------------------------

void tcp_tick_locked(uint64_t now) {
    for (int i = 0; i < TCP_N; i++) {
        tcb_t* t = &tcb[i];
        if (t->state == T_FREE || t->state == T_LISTEN || t->state == T_DEAD) continue;
        if (t->state == T_TIME_WAIT) {
            if (now >= t->tw_until_ms) { t->state = T_DEAD; maybe_free(t); }
            continue;
        }
        if (!t->rtx_at_ms || now < t->rtx_at_ms) continue;
        if (++t->rtx_n > TCP_TRIES) {
            send_ctl(t, F_RST | F_ACK, t->snd_nxt);
            die(t, TCP_ETIMEOUT);
            continue;
        }
        tcp_retrans++;
        t->rto_ms = t->rto_ms * 2 > RTO_MAX ? RTO_MAX : t->rto_ms * 2;
        if (t->state == T_SYN_SENT) {
            send_ctl(t, F_SYN, t->iss);
        } else if (t->state == T_SYN_RCVD) {
            send_ctl(t, F_SYN | F_ACK, t->iss);
        } else if (t->snd_una == t->snd_nxt && t->s_len && !t->snd_wnd) {
            // Zero-window probe: one byte past the window
            send_raw(t->rip, t->lport, t->rport, t->snd_nxt, t->rcv_nxt, F_ACK,
                     rcv_window(t), NULL, 0, t, t->s_sent, 1);
            t->rtx_n = 0;            // a shut window is not a dead peer
        } else {
            uint32_t flight = t->snd_nxt - t->snd_una;
            t->ssthresh = flight / 2 > 2u * t->mss ? flight / 2 : 2u * t->mss;
            t->cwnd = t->mss;
            t->in_rec = 1;
            t->recover = t->snd_nxt;
            tcp_retrans--;               // resend_first counts it
            resend_first(t);
        }
        arm(t, now);
    }
}

// --- Calls from programs ------------------------------------------------------

static tcb_t* by_handle(long h, void* owner) {
    if (h < 0) return NULL;
    int i = (int)(h & 0xFF);
    if (i >= TCP_N) return NULL;
    tcb_t* t = &tcb[i];
    if (t->state == T_FREE || t->gen != (uint8_t)(h >> 8) || t->owner != owner || t->closed) return NULL;
    return t;
}

static long handle_of(tcb_t* t) { return (long)(t - tcb) | (long)t->gen << 8; }

// Wait (sleeping between frames) until done(t) or the deadline. The lock is
// taken and dropped around each look.
typedef int (*done_fn)(tcb_t* t, void* arg);
static int wait_for(long h, uint32_t timeout_ms, done_fn done, void* arg) {
    process_t* me = current_process;
    uint64_t deadline = sched_now_ms() + timeout_ms;
    int sleeper = net_waiter_add(me);
    int r;
    for (;;) {
        if (sleeper) __atomic_store_n(&me->wake_flag, 0, __ATOMIC_RELEASE);
        net_poll();
        uint64_t fl = spin_lock_irqsave(&net_lock);
        tcb_t* t = by_handle(h, me);
        r = !t ? -1 : done(t, arg);
        spin_unlock_irqrestore(&net_lock, fl);
        if (r) break;
        if (sched_now_ms() > deadline) { r = 0; break; }
        net_wait_step(sleeper, deadline + 1, 1);
    }
    if (sleeper) net_waiter_del(me);
    return r;
}

static int connected(tcb_t* t, void* a) { (void)a; return t->state != T_SYN_SENT ? 1 : 0; }

long tcp_connect(uint32_t ip, uint16_t port, uint32_t timeout_ms) {
    if (!e1000_ready || !port || !my_ip) return -TCP_EINVAL;
    uint64_t fl = spin_lock_irqsave(&net_lock);
    tcb_t* t = tcb_new();
    if (!t) { spin_unlock_irqrestore(&net_lock, fl); return -TCP_EFULL; }
    if (!tcb_buffers(t)) { tcb_free(t); spin_unlock_irqrestore(&net_lock, fl); return -TCP_EFULL; }
    uint16_t lp;
    do { lp = next_port++; if (next_port < 49152) next_port = 49152; } while (port_in_use(lp));
    t->owner = current_process;
    t->accepted = 1;
    t->rip = ip; t->rport = port; t->lport = lp;
    t->iss = new_iss(ip, port, lp);
    t->snd_una = t->iss;
    t->snd_nxt = t->iss + 1;
    t->state = T_SYN_SENT;
    send_ctl(t, F_SYN, t->iss);
    arm(t, sched_now_ms());
    long h = handle_of(t);
    spin_unlock_irqrestore(&net_lock, fl);

    int r = wait_for(h, timeout_ms, connected, NULL);
    fl = spin_lock_irqsave(&net_lock);
    t = by_handle(h, current_process);
    long ret = h;
    if (!t) ret = -TCP_EINVAL;
    else if (t->state != T_EST) {
        ret = r ? -(long)(t->err ? t->err : TCP_ERESET) : -TCP_ETIMEOUT;
        if (t->state == T_SYN_SENT) send_ctl(t, F_RST, t->snd_nxt);
        t->closed = 1;
        t->state = T_DEAD;
        maybe_free(t);
    }
    spin_unlock_irqrestore(&net_lock, fl);
    return ret;
}

long tcp_listen(uint16_t port) {
    if (!e1000_ready || !port) return -TCP_EINVAL;
    uint64_t fl = spin_lock_irqsave(&net_lock);
    long ret;
    tcb_t* t;
    if (port_in_use(port)) ret = -TCP_EINUSE;
    else if (!(t = tcb_new())) ret = -TCP_EFULL;
    else {
        t->state = T_LISTEN;
        t->lport = port;
        t->owner = current_process;
        t->accepted = 1;
        ret = handle_of(t);
    }
    spin_unlock_irqrestore(&net_lock, fl);
    return ret;
}

static int has_child(tcb_t* l, void* a) {
    int li = (int)(l - tcb);
    for (int i = 0; i < TCP_N; i++) {
        tcb_t* c = &tcb[i];
        if (c->parent == li && !c->accepted && c->state != T_FREE && c->state != T_SYN_RCVD) {
            *(int*)a = i;
            return 1;
        }
    }
    return 0;
}

long tcp_accept(long lh, uint32_t timeout_ms, uint32_t* ip, uint16_t* port) {
    int ci = -1;
    uint64_t fl = spin_lock_irqsave(&net_lock);
    tcb_t* l = by_handle(lh, current_process);
    int ok = l && l->state == T_LISTEN;
    spin_unlock_irqrestore(&net_lock, fl);
    if (!ok) return -TCP_EINVAL;
    int r = wait_for(lh, timeout_ms, has_child, &ci);
    if (r <= 0) return r < 0 ? -TCP_EINVAL : -TCP_ETIMEOUT;
    fl = spin_lock_irqsave(&net_lock);
    tcb_t* c = &tcb[ci];
    c->accepted = 1;
    c->parent = -1;
    c->owner = current_process;
    *ip = c->rip;
    *port = c->rport;
    long h = handle_of(c);
    spin_unlock_irqrestore(&net_lock, fl);
    return h;
}

static int send_room(tcb_t* t, void* a) {
    (void)a;
    if (t->state != T_EST && t->state != T_CLOSE_WAIT) return -1;
    return t->s_len < SBUF ? 1 : 0;
}

// Queue all of buf (waiting for room as the peer acknowledges); the bytes
// queued, or a negative error if nothing could be
long tcp_send(long h, const void* buf, uint32_t len, uint32_t timeout_ms) {
    uint32_t done = 0;
    while (done < len) {
        int r = wait_for(h, timeout_ms, send_room, NULL);
        if (r <= 0) {
            if (done) return (long)done;
            if (r == 0) return -TCP_ETIMEOUT;
            uint64_t fl = spin_lock_irqsave(&net_lock);
            tcb_t* t = by_handle(h, current_process);
            long e = t && t->err ? t->err : t && t->state != T_DEAD ? TCP_ECLOSED : TCP_ERESET;
            if (!t) e = TCP_EINVAL;
            spin_unlock_irqrestore(&net_lock, fl);
            return -e;
        }
        uint64_t fl = spin_lock_irqsave(&net_lock);
        tcb_t* t = by_handle(h, current_process);
        if (t && (t->state == T_EST || t->state == T_CLOSE_WAIT)) {
            uint32_t n = len - done;
            if (n > SBUF - t->s_len) n = SBUF - t->s_len;
            uint32_t at = (t->s_head + t->s_len) % SBUF;
            uint32_t first = n < SBUF - at ? n : SBUF - at;
            memcpy(t->sbuf + at, (const uint8_t*)buf + done, first);
            if (first < n) memcpy(t->sbuf, (const uint8_t*)buf + done + first, n - first);
            t->s_len += n;
            done += n;
            output(t);
        }
        spin_unlock_irqrestore(&net_lock, fl);
    }
    return (long)done;
}

static int readable(tcb_t* t, void* a) {
    (void)a;
    return t->r_len || t->fin_in || t->state == T_DEAD ? 1 : 0;
}

// Up to max bytes; 0 once the peer has closed and everything was read
long tcp_recv(long h, void* buf, uint32_t max, uint32_t timeout_ms) {
    int r = wait_for(h, timeout_ms, readable, NULL);
    if (r < 0) return -TCP_EINVAL;
    if (r == 0) return -TCP_ETIMEOUT;
    uint64_t fl = spin_lock_irqsave(&net_lock);
    tcb_t* t = by_handle(h, current_process);
    long ret;
    if (!t) ret = -TCP_EINVAL;
    else if (t->r_len) {
        uint32_t before = rcv_window(t);
        uint32_t n = max < t->r_len ? max : t->r_len;
        uint32_t first = n < RBUF - t->r_head ? n : RBUF - t->r_head;
        memcpy(buf, t->rbuf + t->r_head, first);
        if (first < n) memcpy((uint8_t*)buf + first, t->rbuf, n - first);
        t->r_head = (t->r_head + n) % RBUF;
        t->r_len -= n;
        // Tell the peer when the window opens up from (nearly) shut
        if (before < t->mss && rcv_window(t) >= t->mss && t->state != T_DEAD) send_ack(t);
        ret = (long)n;
    } else if (t->state == T_DEAD && t->err) ret = -(long)t->err;
    else ret = 0;                                    // peer closed
    spin_unlock_irqrestore(&net_lock, fl);
    return ret;
}

static void close_locked(tcb_t* t) {
    t->closed = 1;
    t->owner = NULL;
    switch (t->state) {
    case T_LISTEN: {
        int li = (int)(t - tcb);
        for (int i = 0; i < TCP_N; i++) {
            tcb_t* c = &tcb[i];
            if (c->state == T_FREE || c->parent != li || c->accepted) continue;
            send_ctl(c, F_RST | F_ACK, c->snd_nxt);
            tcb_free(c);
        }
        tcb_free(t);
        return;
    }
    case T_SYN_SENT:
    case T_SYN_RCVD:
        send_ctl(t, F_RST, t->snd_nxt);
        tcb_free(t);
        return;
    case T_EST:
    case T_CLOSE_WAIT:
        if (t->r_len) {                  // unread data: abort, as RFC 9293 asks
            send_ctl(t, F_RST | F_ACK, t->snd_nxt);
            tcb_free(t);
            return;
        }
        output(t);                       // sends the FIN once the data is out
        return;
    case T_DEAD:
        tcb_free(t);
        return;
    default:                             // already closing: let it finish
        return;
    }
}

long tcp_close(long h) {
    uint64_t fl = spin_lock_irqsave(&net_lock);
    tcb_t* t = by_handle(h, current_process);
    if (t) close_locked(t);
    spin_unlock_irqrestore(&net_lock, fl);
    return t ? 0 : -TCP_EINVAL;
}

void tcp_forget_locked(struct process* p) {
    for (int i = 0; i < TCP_N; i++) {
        tcb_t* t = &tcb[i];
        if (t->state != T_FREE && t->owner == p && !t->closed) close_locked(t);
    }
}

// For the terminal's `tcp`
int tcp_list(tcp_info_t* out, int max) {
    int n = 0;
    uint64_t fl = spin_lock_irqsave(&net_lock);
    for (int i = 0; i < TCP_N && n < max; i++) {
        tcb_t* t = &tcb[i];
        if (t->state == T_FREE) continue;
        out[n].state = tcp_state_name[t->state];
        out[n].lport = t->lport;
        out[n].rip = t->rip;
        out[n].rport = t->rport;
        out[n].srtt_us = t->srtt_us;
        out[n].unacked = t->s_sent;
        out[n].queued = t->r_len;
        n++;
    }
    spin_unlock_irqrestore(&net_lock, fl);
    return n;
}
