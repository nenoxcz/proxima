#ifndef PROXIMA_E1000_H
#define PROXIMA_E1000_H
#include <stdint.h>

// Intel e1000 network card (drivers/e1000.c), polled
int e1000_init(void);
int e1000_link_up(void);
int e1000_send(const void* frame, uint32_t len);
int e1000_poll(void (*deliver)(const uint8_t* frame, uint32_t len));
extern uint8_t e1000_mac[6];
extern int e1000_ready;
extern uint64_t e1000_rx_count, e1000_tx_count, e1000_rx_drop;

#endif
