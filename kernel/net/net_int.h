#ifndef PROXIMA_NET_INT_H
#define PROXIMA_NET_INT_H
// Inside the network stack only: what net.c shares with tcp.c
#include <stdint.h>
#include "spinlock.h"

struct process;

static inline uint16_t be16(const uint8_t* p) { return (uint16_t)(p[0] << 8 | p[1]); }
static inline uint32_t be32(const uint8_t* p) {
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}
static inline void put16(uint8_t* p, uint16_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static inline void put32(uint8_t* p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v;
}

extern spinlock_t net_lock;      // every table of the stack, TCP's included
extern uint32_t my_ip;

uint16_t net_csum(const uint8_t* p, uint32_t len, uint32_t sum);
// Send the IPv4 packet whose payload is at f + 34 (net_lock held)
int ip_send_locked(uint8_t* f, uint32_t dst, uint8_t proto, uint32_t plen);

// Waiting for frames: register, then net_wait_step until done, then del
int net_waiter_add(struct process* p);
void net_waiter_del(struct process* p);
void net_wait_step(int sleeper, uint64_t deadline_ms, int may_yield);

// tcp.c, called by net.c with net_lock held
void tcp_in(uint32_t src, const uint8_t* seg, uint32_t len);
void tcp_tick_locked(uint64_t now_ms);
void tcp_flush_acks_locked(void);  // end of a batch of frames: send held-back ACKs
extern volatile int tcp_acks_waiting;
void tcp_forget_locked(struct process* p);

#endif
