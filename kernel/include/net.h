#ifndef PROXIMA_NET_H
#define PROXIMA_NET_H
#include <stdint.h>

// Network stack (net/net.c, net/tcp.c): Ethernet, ARP, IPv4, ICMP echo, UDP, TCP, DHCP.
// Addresses are in host byte order: 10.0.2.2 is 0x0A000202.
#define IP4(a, b, c, d) (((uint32_t)(a) << 24) | ((uint32_t)(b) << 16) | ((uint32_t)(c) << 8) | (uint32_t)(d))

typedef struct {
    uint32_t ip, mask, gw, dns;
    int dhcp_done;          // 1 after the DHCP server answered
    uint64_t rx, tx, arp_hits, arp_misses;
} net_info_t;

void net_init(void);                    // after e1000_init
void net_tick(void);                    // core 0's timer: take packets, retries
int net_poll(void);                     // take packets now
void net_get_info(net_info_t* out);
void net_info_late(net_info_t* out);     // stage 68: the same, for the desktop
struct process;
void net_forget(struct process* p);     // the reaper: p is gone, stop waking it
extern uint64_t net_wakeups, net_sleeps;

// One echo request; the round trip in microseconds, or -1 after timeout_ms.
// Waits by taking packets itself (yielding the core in between when
// may_yield and a program is calling).
long net_ping(uint32_t ip, uint32_t timeout_ms, int may_yield);
// count echo requests one second apart, answered on the terminal as they
// come back (the shell's `ping` does not wait)
int net_ping_async(uint32_t ip, int count);

int net_udp_send(uint32_t ip, uint16_t dport, uint16_t sport, const void* data, uint32_t len);
// One datagram that came to port, or -1 after timeout_ms. from may be NULL.
long net_udp_recv(uint16_t port, void* buf, uint32_t max, uint32_t timeout_ms,
                  uint32_t* from_ip, uint16_t* from_port, int may_yield);

// TCP (net/tcp.c). Handles are small numbers owned by the calling program;
// errors are negative TCP_E*. Calls wait by sleeping between frames.
#define TCP_EINVAL    22
#define TCP_EFULL     24      // no free connection
#define TCP_EINUSE    98      // port taken
#define TCP_ETIMEOUT 110
#define TCP_EREFUSED 111      // the other side answered with a reset
#define TCP_ERESET   104      // reset while open
#define TCP_ECLOSED   32      // writing after the connection closed
long tcp_connect(uint32_t ip, uint16_t port, uint32_t timeout_ms);
long tcp_listen(uint16_t port);
long tcp_accept(long listener, uint32_t timeout_ms, uint32_t* ip, uint16_t* port);
long tcp_send(long h, const void* buf, uint32_t len, uint32_t timeout_ms);
long tcp_recv(long h, void* buf, uint32_t max, uint32_t timeout_ms);  // 0: the peer closed
long tcp_close(long h);
// Stage 47: hand a connection to another process (sched/handle.c)
long tcp_detach(long h, const void* token);     // h now belongs to token
long tcp_attach(long h, const void* token);     // token's h now belongs to the caller
void tcp_close_token(long h, const void* token);
typedef struct {
    const char* state;
    uint16_t lport, rport;
    uint32_t rip, srtt_us, unacked, queued;
} tcp_info_t;
int tcp_list(tcp_info_t* out, int max);
extern uint64_t tcp_seg_in, tcp_seg_out, tcp_retrans, tcp_dropped_ooo;
extern uint32_t tcp_drop_every;

int net_parse_ip(const char* s, uint32_t* ip);
void net_format_ip(uint32_t ip, char* out);   // out: 16 bytes

#endif
