// Proxima's own network stack, written for this kernel: Ethernet, ARP,
// IPv4, ICMP echo, UDP and a DHCP client, on top of the e1000 driver.
//
// Rabbit Hop: no thread, no queue between layers. A frame is parsed where
// it lands (in the receive buffer) and answered from there; a program that
// waits for a reply takes the frames itself instead of sleeping on a
// wakeup from a network thread. Core 0's timer looks at the receive ring
// for everyone else, which is one memory read when nothing came.
#include <stdint.h>
#include "px_cold.h"
#include <stddef.h>
#include "net.h"
#include "e1000.h"
#include "spinlock.h"
#include "kstring.h"
#include "mm.h"
#include "smp.h"
#include "sched.h"
#include "serial.h"
#include "terminal.h"
#include "idt.h"
#include "net_int.h"

uint16_t net_csum(const uint8_t* p, uint32_t len, uint32_t sum) {
    while (len > 1) { sum += be16(p); p += 2; len -= 2; }
    if (len) sum += (uint32_t)p[0] << 8;
    while (sum >> 16) sum = (sum & 0xFFFF) + (sum >> 16);
    return (uint16_t)~sum;
}

static uint64_t now_us(void) {
    uint64_t lo, hi;
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    uint64_t t = (hi << 32) | lo;
    return tsc_per_ms ? (t - tsc_boot) * 1000 / tsc_per_ms : sched_now_ms() * 1000;
}

// --- State ------------------------------------------------------------------

spinlock_t net_lock = SPINLOCK_INIT;
uint32_t my_ip;
static uint32_t my_mask, my_gw, my_dns;
static int dhcp_done;
static uint64_t st_rx, st_tx, st_arp_hits, st_arp_misses;
static const uint8_t bcast[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };

#define ARP_N 16
static struct { uint32_t ip; uint8_t mac[6]; uint8_t valid; } arp[ARP_N];
static uint32_t arp_next;

// Packets waiting for an ARP answer (whole frames, MAC filled in later)
#define PEND_N 4
static struct { uint32_t ip; uint32_t len; uint64_t at_ms; uint8_t frame[1514]; } pend[PEND_N];
static uint8_t pend_used[PEND_N];

// Echo requests in flight
#define PING_N 16
static struct {
    uint16_t id, seq;
    uint8_t active, done, shell;
    uint32_t ip;
    uint64_t sent_us, rtt_us, deadline_ms;
} pings[PING_N];
static uint16_t ping_seq;

// The shell's `ping`: what is left to send
static struct { uint32_t ip; int left, sent, back; uint64_t next_ms, sum_us; int active; } sp;

// UDP ports with someone listening
#define SOCK_N 8
#define SOCK_Q 8
static struct {
    uint16_t port;
    uint8_t head, tail;
    struct { uint32_t ip; uint16_t port; uint16_t len; uint8_t* data; } q[SOCK_Q];
} socks[SOCK_N];

// --- Sending ----------------------------------------------------------------

static int arp_lookup(uint32_t ip, uint8_t* mac) {
    for (int i = 0; i < ARP_N; i++) {
        if (arp[i].valid && arp[i].ip == ip) {
            memcpy(mac, arp[i].mac, 6);
            return 1;
        }
    }
    return 0;
}

static void eth_header(uint8_t* f, const uint8_t* dst, uint16_t type) {
    memcpy(f, dst, 6);
    memcpy(f + 6, e1000_mac, 6);
    put16(f + 12, type);
}

static void send_arp(uint16_t op, const uint8_t* tmac, uint32_t tip) {
    uint8_t f[60];
    memset(f, 0, sizeof f);
    eth_header(f, op == 1 ? bcast : tmac, 0x0806);
    uint8_t* a = f + 14;
    put16(a, 1); put16(a + 2, 0x0800); a[4] = 6; a[5] = 4; put16(a + 6, op);
    memcpy(a + 8, e1000_mac, 6); put32(a + 14, my_ip);
    if (op == 2) memcpy(a + 18, tmac, 6);
    put32(a + 24, tip);
    if (e1000_send(f, sizeof f)) st_tx++;
}

// Send an IPv4 packet whose payload is already at f + 34; called with
// net_lock held
int ip_send_locked(uint8_t* f, uint32_t dst, uint8_t proto, uint32_t plen) {
    static uint16_t ip_id;
    uint8_t* h = f + 14;
    h[0] = 0x45; h[1] = 0;
    put16(h + 2, (uint16_t)(20 + plen));
    put16(h + 4, ip_id++);
    put16(h + 6, 0x4000);           // don't fragment
    h[8] = 64; h[9] = proto;
    put16(h + 10, 0);
    put32(h + 12, my_ip);
    put32(h + 16, dst);
    put16(h + 10, net_csum(h, 20, 0));
    uint32_t len = 14 + 20 + plen;
    if (len < 60) { memset(f + len, 0, 60 - len); len = 60; }

    uint8_t mac[6];
    uint32_t hop = dst;
    if (dst != 0xFFFFFFFF && (dst & my_mask) != (my_ip & my_mask)) hop = my_gw;
    if (dst == 0xFFFFFFFF) {
        eth_header(f, bcast, 0x0800);
    } else if (arp_lookup(hop, mac)) {
        st_arp_hits++;
        eth_header(f, mac, 0x0800);
    } else {
        // Park it until the answer comes, ask, and send it then
        st_arp_misses++;
        eth_header(f, bcast, 0x0800);   // the real address goes in when ARP answers
        for (int i = 0; i < PEND_N; i++) {
            if (pend_used[i]) continue;
            pend_used[i] = 1;
            pend[i].ip = hop;
            pend[i].len = len;
            pend[i].at_ms = sched_now_ms();
            memcpy(pend[i].frame, f, len);
            break;
        }
        send_arp(1, bcast, hop);
        return 1;
    }
    if (!e1000_send(f, len)) return 0;
    st_tx++;
    return 1;
}

static uint16_t udp_csum(const uint8_t* u, uint32_t ulen, uint32_t src, uint32_t dst) {
    uint32_t sum = (src >> 16) + (src & 0xFFFF) + (dst >> 16) + (dst & 0xFFFF) + 17 + ulen;
    uint16_t c = net_csum(u, ulen, sum);
    return c ? c : 0xFFFF;
}

static int udp_send_locked(uint32_t ip, uint16_t dport, uint16_t sport, const void* data, uint32_t len) {
    if (len > 1472) return 0;
    static uint8_t f[1514];
    uint8_t* u = f + 34;
    put16(u, sport); put16(u + 2, dport); put16(u + 4, (uint16_t)(8 + len)); put16(u + 6, 0);
    memcpy(u + 8, data, len);
    put16(u + 6, udp_csum(u, 8 + len, my_ip, ip));
    return ip_send_locked(f, ip, 17, 8 + len);
}

static int send_echo_locked(uint32_t ip, uint16_t id, uint16_t seq) {
    static uint8_t f[128];
    uint8_t* c = f + 34;
    c[0] = 8; c[1] = 0;
    put16(c + 2, 0); put16(c + 4, id); put16(c + 6, seq);
    for (int i = 0; i < 32; i++) c[8 + i] = (uint8_t)('a' + i % 23);   // like other pings
    put16(c + 2, net_csum(c, 40, 0));
    return ip_send_locked(f, ip, 1, 40);
}

// --- DHCP -------------------------------------------------------------------

static uint32_t dhcp_xid, dhcp_offer, dhcp_server;
static int dhcp_state;          // 0 off, 1 discover sent, 2 request sent, 3 bound
static uint64_t dhcp_at_ms;
static int dhcp_tries;

static void dhcp_send(int type) {
    uint8_t m[300];
    memset(m, 0, sizeof m);
    m[0] = 1; m[1] = 1; m[2] = 6;
    put32(m + 4, dhcp_xid);
    put16(m + 10, 0x8000);          // answer by broadcast: we have no address yet
    memcpy(m + 28, e1000_mac, 6);
    put32(m + 236, 0x63825363);     // magic cookie
    uint8_t* o = m + 240;
    *o++ = 53; *o++ = 1; *o++ = (uint8_t)type;
    if (type == 3) {
        *o++ = 50; *o++ = 4; put32(o, dhcp_offer); o += 4;
        *o++ = 54; *o++ = 4; put32(o, dhcp_server); o += 4;
    }
    *o++ = 55; *o++ = 3; *o++ = 1; *o++ = 3; *o++ = 6;   // mask, router, DNS
    *o++ = 255;
    uint32_t saved = my_ip;
    my_ip = 0;
    udp_send_locked(0xFFFFFFFF, 67, 68, m, sizeof m);
    my_ip = saved;
}

static void dhcp_in(const uint8_t* m, uint32_t len) {
    if (len < 240 || m[0] != 2 || be32(m + 4) != dhcp_xid || be32(m + 236) != 0x63825363) return;
    int type = 0;
    uint32_t mask = 0, gw = 0, dns = 0, server = 0;
    for (uint32_t i = 240; i + 1 < len && m[i] != 255; ) {
        uint8_t t = m[i];
        if (t == 0) { i++; continue; }
        uint8_t l = m[i + 1];
        const uint8_t* v = m + i + 2;
        if (i + 2 + l > len) break;
        if (t == 53 && l >= 1) type = v[0];
        if (t == 1 && l >= 4) mask = be32(v);
        if (t == 3 && l >= 4) gw = be32(v);
        if (t == 6 && l >= 4) dns = be32(v);
        if (t == 54 && l >= 4) server = be32(v);
        i += 2 + l;
    }
    if (type == 2 && dhcp_state == 1) {          // offer: ask for it
        dhcp_offer = be32(m + 16);
        dhcp_server = server;
        dhcp_state = 2;
        dhcp_at_ms = sched_now_ms();
        dhcp_send(3);
    } else if (type == 5 && dhcp_state == 2) {   // acknowledged: it is ours
        my_ip = be32(m + 16);
        if (mask) my_mask = mask;
        if (gw) my_gw = gw;
        if (dns) my_dns = dns;
        dhcp_state = 3;
        dhcp_done = 1;
        char a[16], b[16];
        net_format_ip(my_ip, a);
        net_format_ip(my_gw, b);
        write_serial("[NET] DHCP: address "); write_serial(a);
        write_serial(", gateway "); write_serial(b); write_serial("\n");
    }
}

// --- Receiving --------------------------------------------------------------

static void udp_in(uint32_t src, const uint8_t* u, uint32_t len) {
    if (len < 8) return;
    uint16_t sport = be16(u), dport = be16(u + 2), ulen = be16(u + 4);
    if (ulen < 8 || ulen > len) return;
    if (dport == 68) { dhcp_in(u + 8, ulen - 8u); return; }
    for (int i = 0; i < SOCK_N; i++) {
        if (socks[i].port != dport) continue;
        uint8_t next = (uint8_t)((socks[i].tail + 1) % SOCK_Q);
        if (next == socks[i].head) return;         // full: drop it
        uint8_t* copy = (uint8_t*)kmalloc(ulen - 8u + 1);
        if (!copy) return;
        memcpy(copy, u + 8, ulen - 8u);
        socks[i].q[socks[i].tail].ip = src;
        socks[i].q[socks[i].tail].port = sport;
        socks[i].q[socks[i].tail].len = (uint16_t)(ulen - 8);
        socks[i].q[socks[i].tail].data = copy;
        socks[i].tail = next;
        return;
    }
}

static void icmp_in(uint32_t src, const uint8_t* c, uint32_t len) {
    if (len < 8 || net_csum(c, len, 0) != 0) return;
    if (c[0] == 8) {                                // someone pings us: answer
        static uint8_t f[1514];
        if (len > 1480) return;
        memcpy(f + 34, c, len);
        f[34] = 0;
        put16(f + 36, 0);
        put16(f + 36, net_csum(f + 34, len, 0));
        ip_send_locked(f, src, 1, len);
    } else if (c[0] == 0) {                         // an answer to ours
        uint16_t id = be16(c + 4), seq = be16(c + 6);
        uint64_t t = now_us();
        for (int i = 0; i < PING_N; i++) {
            if (!pings[i].active || pings[i].done || pings[i].id != id || pings[i].seq != seq) continue;
            pings[i].rtt_us = t - pings[i].sent_us;
            __atomic_store_n(&pings[i].done, 1, __ATOMIC_RELEASE);
        }
    }
}

static void deliver(const uint8_t* f, uint32_t len) {
    st_rx++;
    if (len < 14) return;
    uint16_t type = be16(f + 12);
    if (type == 0x0806 && len >= 42) {
        const uint8_t* a = f + 14;
        uint16_t op = be16(a + 6);
        uint32_t sip = be32(a + 14), tip = be32(a + 24);
        // Remember who said it, then answer if it was for us
        int slot = -1;
        for (int i = 0; i < ARP_N; i++) if (arp[i].valid && arp[i].ip == sip) slot = i;
        if (slot < 0 && sip) { slot = (int)(arp_next++ % ARP_N); }
        if (slot >= 0) { arp[slot].ip = sip; memcpy(arp[slot].mac, a + 8, 6); arp[slot].valid = 1; }
        if (op == 1 && my_ip && tip == my_ip) send_arp(2, a + 8, sip);
        // Send what was waiting for this address
        for (int i = 0; i < PEND_N; i++) {
            if (!pend_used[i] || pend[i].ip != sip) continue;
            memcpy(pend[i].frame, a + 8, 6);
            if (e1000_send(pend[i].frame, pend[i].len)) st_tx++;
            pend_used[i] = 0;
        }
        return;
    }
    if (type != 0x0800 || len < 34) return;
    const uint8_t* h = f + 14;
    uint32_t ihl = (uint32_t)(h[0] & 0x0F) * 4;
    if ((h[0] >> 4) != 4 || ihl < 20 || len < 14 + ihl) return;
    uint32_t total = be16(h + 2);
    if (total < ihl || 14 + total > len) return;
    if (be16(h + 6) & 0x3FFF) return;              // fragments: not taken
    uint32_t dst = be32(h + 16), src = be32(h + 12);
    if (my_ip && dst != my_ip && dst != 0xFFFFFFFF && dst != (my_ip | ~my_mask)) return;
    if (h[9] == 1) icmp_in(src, h + ihl, total - ihl);
    else if (h[9] == 17) udp_in(src, h + ihl, total - ihl);
    else if (h[9] == 6) tcp_in(src, h + ihl, total - ihl);
}

static void deliver_locked(const uint8_t* f, uint32_t len) {
    uint64_t fl = spin_lock_irqsave(&net_lock);
    deliver(f, len);
    spin_unlock_irqrestore(&net_lock, fl);
}

int net_poll(void) {
    if (!e1000_rx_ready() && !tcp_acks_waiting) return 0;   // the common case: nothing
    // What the frames cause (ACKs, more data) goes to the card in one go
    e1000_tx_hold();
    int n = e1000_poll(deliver_locked);
    if (tcp_acks_waiting) {                  // ACKs held for the end of the batch
        uint64_t fl = spin_lock_irqsave(&net_lock);
        tcp_flush_acks_locked();
        spin_unlock_irqrestore(&net_lock, fl);
    }
    e1000_tx_release();
    return n;
}

// --- Timer work (core 0) ------------------------------------------------------

static void shell_ping_report(int i) {
    char line[96], ip[16];
    int pos = 0;
    net_format_ip(pings[i].ip, ip);
    if (pings[i].done) {
        uint64_t us = pings[i].rtt_us;
        const char* a = "Reply from ";
        while (*a) line[pos++] = *a++;
        for (char* q = ip; *q; q++) line[pos++] = *q;
        a = ": seq=";
        while (*a) line[pos++] = *a++;
        char num[24]; int k = 0; uint64_t v = pings[i].seq;
        do { num[k++] = (char)('0' + v % 10); v /= 10; } while (v);
        while (k) line[pos++] = num[--k];
        a = " time=";
        while (*a) line[pos++] = *a++;
        v = us / 1000;
        do { num[k++] = (char)('0' + v % 10); v /= 10; } while (v);
        while (k) line[pos++] = num[--k];
        line[pos++] = '.';
        line[pos++] = (char)('0' + (us / 100) % 10);
        line[pos++] = (char)('0' + (us / 10) % 10);
        a = " ms\n";
        while (*a) line[pos++] = *a++;
        sp.back++;
        sp.sum_us += us;
    } else {
        const char* a = "No reply from ";
        while (*a) line[pos++] = *a++;
        for (char* q = ip; *q; q++) line[pos++] = *q;
        line[pos++] = '\n';
    }
    line[pos] = 0;
    terminal_post(line);
}

static void shell_ping_summary(void) {
    char line[96];
    int pos = 0;
    char num[24]; int k = 0;
    uint64_t v = (uint64_t)sp.sent;
    do { num[k++] = (char)('0' + v % 10); v /= 10; } while (v);
    while (k) line[pos++] = num[--k];
    const char* a = " sent, ";
    while (*a) line[pos++] = *a++;
    v = (uint64_t)sp.back;
    do { num[k++] = (char)('0' + v % 10); v /= 10; } while (v);
    while (k) line[pos++] = num[--k];
    a = " back";
    while (*a) line[pos++] = *a++;
    if (sp.back) {
        uint64_t us = sp.sum_us / (uint64_t)sp.back;
        a = ", average ";
        while (*a) line[pos++] = *a++;
        v = us / 1000;
        do { num[k++] = (char)('0' + v % 10); v /= 10; } while (v);
        while (k) line[pos++] = num[--k];
        line[pos++] = '.';
        line[pos++] = (char)('0' + (us / 100) % 10);
        line[pos++] = (char)('0' + (us / 10) % 10);
        a = " ms";
        while (*a) line[pos++] = *a++;
    }
    line[pos++] = '\n';
    line[pos] = 0;
    terminal_post(line);
}

static int ping_slot_locked(uint32_t ip, int shell, uint32_t timeout_ms) {
    for (int i = 0; i < PING_N; i++) {
        if (pings[i].active) continue;
        pings[i].active = 1;
        pings[i].done = 0;
        pings[i].shell = (uint8_t)shell;
        pings[i].ip = ip;
        pings[i].id = 0x5052;                   // "PR"
        pings[i].seq = ++ping_seq;
        pings[i].deadline_ms = sched_now_ms() + timeout_ms;
        pings[i].sent_us = now_us();
        send_echo_locked(ip, pings[i].id, pings[i].seq);
        return i;
    }
    return -1;
}

void net_tick(void) {
    if (!e1000_ready) return;
    net_poll();
    uint64_t now = sched_now_ms();
    uint64_t fl = spin_lock_irqsave(&net_lock);
    // DHCP: try again every 2 s, give up after 5 tries and keep 10.0.2.15
    if (dhcp_state == 1 || dhcp_state == 2) {
        if (now - dhcp_at_ms > 2000) {
            if (++dhcp_tries >= 5) {
                dhcp_state = 0;
                write_serial("[NET] DHCP: no answer, staying on 10.0.2.15\n");
            } else {
                dhcp_state = 1;
                dhcp_at_ms = now;
                dhcp_send(1);
            }
        }
    }
    tcp_tick_locked(now);
    // Packets nobody answered ARP for: drop after 2 s
    for (int i = 0; i < PEND_N; i++)
        if (pend_used[i] && now - pend[i].at_ms > 2000) pend_used[i] = 0;
    // The shell's pings: send the next one, report the ones that are over
    int sent_now = -1;
    if (sp.active && sp.left > 0 && now >= sp.next_ms) {
        sent_now = ping_slot_locked(sp.ip, 1, 2000);
        sp.left--;
        sp.sent++;
        sp.next_ms = now + 1000;
    }
    spin_unlock_irqrestore(&net_lock, fl);
    // A fast answer is caught here at once (up to 2 ms), so its time is the
    // real round trip and not the timer's
    if (sent_now >= 0) {
        uint64_t until = now_us() + 2000;
        while (!__atomic_load_n(&pings[sent_now].done, __ATOMIC_ACQUIRE) && now_us() < until) {
            net_poll();
            __asm__ volatile("pause");
        }
    }
    fl = spin_lock_irqsave(&net_lock);
    for (int i = 0; i < PING_N; i++) {
        if (!pings[i].active || !pings[i].shell) continue;
        if (pings[i].done || now > pings[i].deadline_ms) {
            shell_ping_report(i);
            pings[i].active = 0;
        }
    }
    if (sp.active && sp.left == 0) {
        int busy = 0;
        for (int i = 0; i < PING_N; i++) if (pings[i].active && pings[i].shell) busy = 1;
        if (!busy) { shell_ping_summary(); sp.active = 0; }
    }
    spin_unlock_irqrestore(&net_lock, fl);
}

// --- Calls ----------------------------------------------------------------

static int net_irq(void);

PX_SIDE void net_init(void) {
    if (!e1000_ready) return;
    // The card's interrupt line, if the firmware gave it one. Waiters only
    // start sleeping once an interrupt has actually delivered frames.
    if (e1000_irq_line && idt_route_pic(e1000_irq_line, net_irq)) {
        e1000_irq_enable();
        write_serial("[NET] e1000 interrupt on PIC line ");
        write_serial_hex((uint64_t)e1000_irq_line);
        write_serial("\n");
    }
    // QEMU's user network: what DHCP will hand out anyway
    my_ip = IP4(10, 0, 2, 15);
    my_mask = IP4(255, 255, 255, 0);
    my_gw = IP4(10, 0, 2, 2);
    my_dns = IP4(10, 0, 2, 3);
    uint64_t fl = spin_lock_irqsave(&net_lock);
    dhcp_xid = 0x50580000u ^ (uint32_t)now_us();
    dhcp_state = 1;
    dhcp_at_ms = sched_now_ms();
    dhcp_send(1);
    spin_unlock_irqrestore(&net_lock, fl);
}

void net_get_info(net_info_t* o) {
    o->ip = my_ip; o->mask = my_mask; o->gw = my_gw; o->dns = my_dns;
    o->dhcp_done = dhcp_done;
    o->rx = st_rx; o->tx = st_tx; o->arp_hits = st_arp_hits; o->arp_misses = st_arp_misses;
}

int net_ping_async(uint32_t ip, int count) {
    if (!e1000_ready) return 0;
    uint64_t fl = spin_lock_irqsave(&net_lock);
    int ok = !sp.active;
    if (ok) {
        sp.active = 1; sp.ip = ip; sp.left = count; sp.sent = 0; sp.back = 0; sp.sum_us = 0;
        sp.next_ms = 0;
    }
    spin_unlock_irqrestore(&net_lock, fl);
    return ok;
}

// Wait for something, taking packets in the meantime; a program gives its
// core to others between looks
static void wait_a_bit(int may_yield) {
    if (may_yield && current_process) sched_yield();
    else __asm__ volatile("pause");
}

// --- Event Hop: sleeping until a frame comes --------------------------------
// Once the card's interrupt has been seen working, a program that waits for
// a reply sleeps (sched_wait) instead of yielding in a loop, and the
// interrupt handler wakes every waiter after it has taken the frames. Each
// sleep is capped at WAIT_CAP_MS, so a lost interrupt costs a short delay,
// never a hang.
#define NET_WAITERS 16
#define WAIT_CAP_MS 50
static process_t* net_waiters[NET_WAITERS];
static volatile int net_irq_ok;          // an interrupt came with frames
uint64_t net_wakeups, net_sleeps;        // for `net`

int net_waiter_add(process_t* p) {
#ifdef NET_NO_SLEEP
    (void)p; return 0;
#endif
    if (!net_irq_ok || !p) return 0;
    uint64_t fl = spin_lock_irqsave(&net_lock);
    int ok = 0;
    for (int i = 0; i < NET_WAITERS && !ok; i++)
        if (!net_waiters[i]) { net_waiters[i] = p; ok = 1; }
    spin_unlock_irqrestore(&net_lock, fl);
    return ok;
}

void net_waiter_del(process_t* p) {
    uint64_t fl = spin_lock_irqsave(&net_lock);
    for (int i = 0; i < NET_WAITERS; i++) if (net_waiters[i] == p) net_waiters[i] = NULL;
    spin_unlock_irqrestore(&net_lock, fl);
}

// The reaper: p is gone. Stop waking it and close what it left open.
void net_forget(process_t* p) {
    uint64_t fl = spin_lock_irqsave(&net_lock);
    for (int i = 0; i < NET_WAITERS; i++) if (net_waiters[i] == p) net_waiters[i] = NULL;
    tcp_forget_locked(p);
    spin_unlock_irqrestore(&net_lock, fl);
}

// One wait step: sleep until woken or the deadline (registered waiters),
// otherwise the old look-again
void net_wait_step(int sleeper, uint64_t deadline_ms, int may_yield) {
    if (!sleeper) { wait_a_bit(may_yield); return; }
    uint64_t now = sched_now_ms();
    uint32_t ms = deadline_ms > now ? (uint32_t)(deadline_ms - now) : 1;
    if (ms > WAIT_CAP_MS) ms = WAIT_CAP_MS;
    __atomic_add_fetch(&net_sleeps, 1, __ATOMIC_RELAXED);
    sched_wait(ms);
}

// The card's interrupt (core 0): take the frames, wake whoever waits
static int net_irq(void) {
    uint32_t cause = e1000_irq_ack();
    if (!(cause & ((1u << 7) | (1u << 6) | (1u << 4)))) return 0;
    if (net_poll() > 0) net_irq_ok = 1;
    int woke = 0;
    spin_lock(&net_lock);
    for (int i = 0; i < NET_WAITERS; i++) {
        if (!net_waiters[i]) continue;
        sched_wake(net_waiters[i]);
        woke = 1;
        net_wakeups++;
    }
    spin_unlock(&net_lock);
    return woke;
}

long net_ping(uint32_t ip, uint32_t timeout_ms, int may_yield) {
    if (!e1000_ready) return -1;
    uint64_t fl = spin_lock_irqsave(&net_lock);
    int i = ping_slot_locked(ip, 0, timeout_ms);
    spin_unlock_irqrestore(&net_lock, fl);
    if (i < 0) return -1;
    long ret = -1;
    process_t* me = may_yield ? current_process : NULL;
    int sleeper = net_waiter_add(me);
    for (;;) {
        if (sleeper) __atomic_store_n(&me->wake_flag, 0, __ATOMIC_RELEASE);
        net_poll();
        if (__atomic_load_n(&pings[i].done, __ATOMIC_ACQUIRE)) { ret = (long)pings[i].rtt_us; break; }
        if (sched_now_ms() > pings[i].deadline_ms) break;
        net_wait_step(sleeper, pings[i].deadline_ms + 1, may_yield);
    }
    if (sleeper) net_waiter_del(me);
    pings[i].active = 0;
    return ret;
}

static int sock_find_locked(uint16_t port, int make) {
    for (int i = 0; i < SOCK_N; i++) if (socks[i].port == port) return i;
    if (!make) return -1;
    for (int i = 0; i < SOCK_N; i++) {
        if (socks[i].port) continue;
        socks[i].port = port;
        socks[i].head = socks[i].tail = 0;
        return i;
    }
    return -1;
}

int net_udp_send(uint32_t ip, uint16_t dport, uint16_t sport, const void* data, uint32_t len) {
    if (!e1000_ready || !dport || !sport || sport == 68) return 0;
    uint64_t fl = spin_lock_irqsave(&net_lock);
    sock_find_locked(sport, 1);      // so the answer has somewhere to go
    int ok = udp_send_locked(ip, dport, sport, data, len);
    spin_unlock_irqrestore(&net_lock, fl);
    return ok;
}

long net_udp_recv(uint16_t port, void* buf, uint32_t max, uint32_t timeout_ms,
                  uint32_t* from_ip, uint16_t* from_port, int may_yield) {
    if (!e1000_ready || !port || port == 68) return -1;
    uint64_t deadline = sched_now_ms() + timeout_ms;
    process_t* me = may_yield ? current_process : NULL;
    int sleeper = net_waiter_add(me);
    long got = -1;
    for (;;) {
        if (sleeper) __atomic_store_n(&me->wake_flag, 0, __ATOMIC_RELEASE);
        net_poll();
        uint64_t fl = spin_lock_irqsave(&net_lock);
        int s = sock_find_locked(port, 1);
        if (s < 0) { spin_unlock_irqrestore(&net_lock, fl); break; }
        if (socks[s].head != socks[s].tail) {
            uint8_t h = socks[s].head;
            uint32_t n = socks[s].q[h].len < max ? socks[s].q[h].len : max;
            memcpy(buf, socks[s].q[h].data, n);
            if (from_ip) *from_ip = socks[s].q[h].ip;
            if (from_port) *from_port = socks[s].q[h].port;
            kfree(socks[s].q[h].data);
            socks[s].head = (uint8_t)((h + 1) % SOCK_Q);
            spin_unlock_irqrestore(&net_lock, fl);
            got = (long)n;
            break;
        }
        spin_unlock_irqrestore(&net_lock, fl);
        if (sched_now_ms() > deadline) break;
        net_wait_step(sleeper, deadline + 1, may_yield);
    }
    if (sleeper) net_waiter_del(me);
    return got;
}

int net_parse_ip(const char* s, uint32_t* ip) {
    uint32_t v = 0;
    for (int part = 0; part < 4; part++) {
        if (*s < '0' || *s > '9') return 0;
        uint32_t n = 0;
        while (*s >= '0' && *s <= '9') { n = n * 10 + (uint32_t)(*s - '0'); s++; if (n > 255) return 0; }
        v = v << 8 | n;
        if (part < 3) { if (*s != '.') return 0; s++; }
    }
    if (*s && *s != ' ') return 0;
    *ip = v;
    return 1;
}

void net_format_ip(uint32_t ip, char* out) {
    int pos = 0;
    for (int part = 3; part >= 0; part--) {
        uint32_t n = (ip >> (part * 8)) & 0xFF;
        if (n >= 100) out[pos++] = (char)('0' + n / 100);
        if (n >= 10) out[pos++] = (char)('0' + n / 10 % 10);
        out[pos++] = (char)('0' + n % 10);
        if (part) out[pos++] = '.';
    }
    out[pos] = 0;
}

// Stage 68: the desktop's network line (gui/desk.c); net_get_info's copy
PX_LATE5 void net_info_late(net_info_t* o) {
    o->ip = my_ip; o->mask = my_mask; o->gw = my_gw; o->dns = my_dns;
    o->dhcp_done = dhcp_done;
    o->rx = st_rx; o->tx = st_tx; o->arp_hits = st_arp_hits; o->arp_misses = st_arp_misses;
}
