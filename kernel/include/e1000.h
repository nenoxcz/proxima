#ifndef PROXIMA_E1000_H
#define PROXIMA_E1000_H
#include <stdint.h>

// Intel e1000 network card (drivers/e1000.c): polled ring, plus an
// interrupt line that wakes programs waiting for frames
int e1000_init(void);
int e1000_link_up(void);
int e1000_send(const void* frame, uint32_t len);
int e1000_rx_ready(void);       // a frame waits (cheap: reads memory)
void e1000_tx_hold(void);       // hold the doorbell: frames queue up
void e1000_tx_release(void);    // ...and the card is told once here
int e1000_poll(void (*deliver)(const uint8_t* frame, uint32_t len));
extern uint8_t e1000_mac[6];
extern int e1000_ready;
extern uint64_t e1000_rx_count, e1000_tx_count, e1000_rx_drop;
uint64_t e1000_missed_frames(void);
extern int e1000_irq_line;          // PIC line, 0: none
extern uint64_t e1000_irqs;
void e1000_irq_enable(void);
uint32_t e1000_irq_ack(void);       // read and clear the cause register

#endif
