#ifndef SERIAL_H
#define SERIAL_H

#include <stdint.h>

/* Jiffy-clock ticks per second (60 on both PAL and NTSC machines) */
#define SERIAL_TICKS_PER_SEC 60u

/* Initialize ACIA for 9600 8N1 polling mode.
   Includes DTR handshake wait. Returns 1 on success, 0 if no ACIA. */
uint8_t serial_init(void);

/* Dial host:port via the AT modem and wait for the result.
   Returns 0 if the modem reports a failure (NO CARRIER, BUSY, ERROR,
   NO ANSWER), 1 on CONNECT. Also returns 1 if the modem never says
   either way, so the protocol handshake can decide. */
uint8_t serial_dial(const char *hostport);

/* Switch to NMI-driven receive (call after serial_dial succeeds).
   After this, serial_recv reads from an interrupt-driven ring buffer
   so no bytes are lost during CPU-intensive processing. */
void serial_start_nmi(void);

/* Stop NMI-driven receive (back to polling, RX interrupt off).
   Call before disk I/O: NMIs disturb the IEC bus timing. */
void serial_stop_nmi(void);

/* Returns 1 (once) if the NMI ring buffer overflowed and bytes were lost. */
uint8_t serial_rx_overflow(void);

/* Send raw bytes, paced for 9600 baud. */
void serial_send(const uint8_t *buf, uint16_t len);

/* Receive into buffer using tight silence-based polling.
   silence_limit: idle iterations before returning (1000 ~ 15ms).
   Returns number of bytes read. */
uint16_t serial_recv(uint8_t *buf, uint16_t maxlen, uint16_t silence_limit);

/* Hangup modem (+++ATH) */
void serial_hangup(void);

/* Free-running tick counter (wraps every ~18 minutes; compare by
   unsigned subtraction). */
uint16_t serial_ticks(void);

#endif
