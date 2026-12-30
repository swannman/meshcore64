#include <string.h>
#include <time.h>
#include <stdint.h>
#include "serial.h"
#include "charset.h"

/*
 * Direct ACIA 6551 register access at $DE00 (SwiftLink cartridge address).
 *
 * Phase 1 (AT commands): Direct ACIA polling, RX interrupts disabled.
 * Phase 2 (data mode):   NMI-driven receive into ring buffer.
 *
 * After serial_dial() succeeds, call serial_start_nmi() to switch to
 * interrupt-driven receive.  All subsequent serial_recv calls read from
 * the NMI ring buffer instead of ACIA directly.
 */

#define ACIA_DATA   (*(volatile uint8_t *)0xDE00)
#define ACIA_STATUS (*(volatile uint8_t *)0xDE01)
#define ACIA_CMD    (*(volatile uint8_t *)0xDE02)
#define ACIA_CTRL   (*(volatile uint8_t *)0xDE03)

#define ACIA_RDRF   0x08  /* Receive Data Register Full */
#define ACIA_TDRE   0x10  /* Transmit Data Register Empty */

/* Control register: 9600 baud, 8N1, internal clock */
#define CTRL_9600_8N1  0x1E

/* Command register: DTR active, RX IRQ disabled, TX no IRQ + RTS low */
#define CMD_POLL_MODE  0x0B

/* How long to wait for the modem after dialing */
#define DIAL_QUIET_TICKS    (3u * SERIAL_TICKS_PER_SEC)   /* modem says nothing at all */
#define DIAL_RESULT_TICKS   (15u * SERIAL_TICKS_PER_SEC)  /* modem is talking, no result yet */
#define DIAL_SETTLE_TICKS   (SERIAL_TICKS_PER_SEC / 3u)   /* quiet time after CONNECT */

/* NMI ring buffer (defined in nmi_acia.s) */
extern uint8_t          nmi_rx_buf[256];
extern volatile uint8_t nmi_rx_head;      /* Written by NMI handler */
extern uint8_t          nmi_rx_tail;      /* Read by main code */
extern volatile uint8_t nmi_rx_overflow;  /* Set by NMI handler when full */
extern void             nmi_rx_init(void);

/* Flag: are we using NMI-driven receive? */
static uint8_t nmi_active;

/* Read and discard the received byte (which clears RDRF).
   The byte has to be stored somewhere: cc65 optimizes away a bare
   `(void)ACIA_DATA;`, and then nothing is read at all. */
static volatile uint8_t rx_sink;
#define DISCARD_RX()  (rx_sink = ACIA_DATA)

/* Throw away whatever is pending. Bounded, in case RDRF is stuck. */
static void flush_rx(void) {
    uint8_t n = 0;
    while ((ACIA_STATUS & ACIA_RDRF) && ++n) {
        DISCARD_RX();
    }
}

/* ~20ms delay for AT command bytes */
static void at_delay(void) {
    volatile uint16_t i;
    for (i = 0; i < 1500u; ++i) { }
}

/* ~1.5ms delay for data bytes (one byte time at 9600 baud) */
static void byte_delay(void) {
    volatile uint16_t i;
    for (i = 0; i < 100u; ++i) { }
}

static void wait_ticks(uint16_t n) {
    uint16_t start = serial_ticks();
    while ((uint16_t)(serial_ticks() - start) < n) { }
}

uint16_t serial_ticks(void) {
    return (uint16_t)clock();
}

uint8_t serial_init(void) {
    uint8_t status;

    serial_stop_nmi();

    status = ACIA_STATUS;
    if (status == 0xFF) return 0;  /* No ACIA present */

    ACIA_CTRL = CTRL_9600_8N1;
    ACIA_CMD = CMD_POLL_MODE;

    flush_rx();

    /* Wait for ip232 DTR handshake (VICE/tcpser need this) */
    wait_ticks(SERIAL_TICKS_PER_SEC);

    return 1;
}

/* Write one byte once the transmitter is ready. The wait is bounded: if
   the ACIA never reports ready (CTS held off, quirky emulation) we send
   anyway, which is what the fixed-delay pacing below always relied on. */
static void put_byte(uint8_t b) {
    uint8_t tries = 0;
    while (!(ACIA_STATUS & ACIA_TDRE) && ++tries) { }
    ACIA_DATA = b;
}

/* Send one byte with AT-speed delay */
static void send_at_byte(uint8_t b) {
    put_byte(b);
    at_delay();
}

/* Send AT command string (PETSCII -> ASCII conversion) */
static void send_at_str(const char *s) {
    while (*s) {
        send_at_byte(petscii_to_ascii((uint8_t)*s));
        ++s;
    }
}

/* ---- Modem result parsing (all ASCII, upper-cased) ---- */

#define RESULT_NONE     0
#define RESULT_CONNECT  1
#define RESULT_FAIL     2

static const uint8_t res_connect[] = { 0x43, 0x4F, 0x4E, 0x4E, 0x45, 0x43, 0x54, 0 };  /* CONNECT */
static const uint8_t res_no[]      = { 0x4E, 0x4F, 0x20, 0 };  /* NO CARRIER / NO ANSWER / NO DIALTONE */
static const uint8_t res_error[]   = { 0x45, 0x52, 0x52, 0x4F, 0x52, 0 };              /* ERROR */
static const uint8_t res_busy[]    = { 0x42, 0x55, 0x53, 0x59, 0 };                    /* BUSY */

#define RESULT_LINE_MAX 8     /* enough to tell the result words apart */
#define DIAL_BUF_SIZE   128

/* Raw bytes from the modem while dialing, and how far they are parsed */
static uint8_t dial_buf[DIAL_BUF_SIZE];
static uint8_t dial_count;
static uint8_t dial_parsed;

/* Result line being collected */
static uint8_t dial_line[RESULT_LINE_MAX];
static uint8_t dial_llen;
static uint8_t dial_result;

/* Only whole lines are classified, and only by how they start, so the
   echoed "ATDT<host>" can never be mistaken for a result even if the
   host name contains one. */
static uint8_t classify_line(void) {
    const uint8_t *word;
    uint8_t result = RESULT_FAIL;
    uint8_t i;

    if (dial_llen == 0) return RESULT_NONE;
    switch (dial_line[0]) {
        case 0x43: word = res_connect; result = RESULT_CONNECT; break;
        case 0x4E: word = res_no;    break;
        case 0x45: word = res_error; break;
        case 0x42: word = res_busy;  break;
        default:   return RESULT_NONE;
    }
    for (i = 1; word[i]; ++i) {
        if (i >= dial_llen || dial_line[i] != word[i]) return RESULT_NONE;
    }
    return result;
}

/* Service the modem while dialing: grab a pending byte if there is one,
   otherwise parse one already-received byte.

   The ACIA holds a single received byte and the modem sends its echo and
   result back-to-back, so reads must never be more than one byte time
   (~1000 CPU cycles) apart. Hence: reading takes priority, bytes are
   only stored here, and parsing happens a byte at a time when idle. */
static void dial_poll(void) {
    uint8_t c;

    if (ACIA_STATUS & ACIA_RDRF) {
        c = ACIA_DATA;
        if (dial_count < DIAL_BUF_SIZE) dial_buf[dial_count++] = c;
        return;
    }
    if (dial_parsed == dial_count) return;

    c = dial_buf[dial_parsed++];
    if (c == 0x0D || c == 0x0A) {
        if (dial_result == RESULT_NONE) dial_result = classify_line();
        dial_llen = 0;
    } else if (dial_llen < RESULT_LINE_MAX) {
        if (c >= 0x61 && c <= 0x7A) c -= 0x20;
        dial_line[dial_llen++] = c;
    }
}

/* Send one dial-command byte, then keep reading for ~20-30ms. The modem
   echoes each byte and, on a fast network, answers CONNECT within
   milliseconds of the final CR. The ACIA holds only one received byte,
   so anything not read promptly is lost: a plain delay here would miss
   the result. */
static void dial_send_byte(uint8_t b) {
    uint16_t start;

    put_byte(b);
    start = serial_ticks();
    while ((uint16_t)(serial_ticks() - start) < 2u) {
        dial_poll();
    }
}

static void dial_send_str(const char *s) {
    while (*s) {
        dial_send_byte(petscii_to_ascii((uint8_t)*s));
        ++s;
    }
}

/* Discard input until the line has been quiet for a moment */
static void settle(void) {
    uint16_t quiet_since = serial_ticks();
    uint16_t start = quiet_since;

    while ((uint16_t)(serial_ticks() - quiet_since) < DIAL_SETTLE_TICKS &&
           (uint16_t)(serial_ticks() - start) < 2u * SERIAL_TICKS_PER_SEC) {
        if (ACIA_STATUS & ACIA_RDRF) {
            DISCARD_RX();
            quiet_since = serial_ticks();
        }
    }
}

uint8_t serial_dial(const char *hostport) {
    uint16_t start;

    /* The modem's replies are read by polling, so the NMI receiver must
       not be stealing them (it is still running on a reconnect). */
    serial_stop_nmi();
    flush_rx();

    dial_count = 0;
    dial_parsed = 0;
    dial_llen = 0;
    dial_result = RESULT_NONE;

    dial_send_str("ATDT");
    dial_send_str(hostport);
    dial_send_byte(0x0D);  /* CR */

    start = serial_ticks();
    while (dial_result == RESULT_NONE) {
        dial_poll();
        /* A modem that is talking gets time for the TCP connect; one that
           stays silent (no echo, result codes off) only a short wait.
           Either way, no verdict means carry on and let the protocol
           handshake find out. */
        if ((uint16_t)(serial_ticks() - start) >=
            (dial_count ? DIAL_RESULT_TICKS : DIAL_QUIET_TICKS)) {
            return 1;
        }
    }

    if (dial_result == RESULT_FAIL) return 0;
    settle();
    return 1;
}

void serial_start_nmi(void) {
    nmi_rx_init();
    nmi_active = 1;
}

void serial_stop_nmi(void) {
    ACIA_CMD = CMD_POLL_MODE;   /* RX interrupt off; the NMI hook stays installed */
    nmi_active = 0;
}

uint8_t serial_rx_overflow(void) {
    if (nmi_rx_overflow) {
        nmi_rx_overflow = 0;
        return 1;
    }
    return 0;
}

void serial_send(const uint8_t *buf, uint16_t len) {
    uint16_t i;
    for (i = 0; i < len; ++i) {
        put_byte(buf[i]);
        byte_delay();
    }
}

uint16_t serial_recv(uint8_t *buf, uint16_t maxlen, uint16_t silence_limit) {
    uint16_t count = 0;
    uint16_t silence = 0;

    if (nmi_active) {
        /* Read from NMI ring buffer — bytes arrive via interrupt,
           no risk of loss during processing */
        while (count < maxlen && silence < silence_limit) {
            if (nmi_rx_head != nmi_rx_tail) {
                buf[count++] = nmi_rx_buf[nmi_rx_tail++];
                /* nmi_rx_tail wraps at 256 naturally (uint8_t) */
                silence = 0;
            } else {
                ++silence;
            }
        }
    } else {
        /* Direct ACIA polling (used during AT command phase) */
        while (count < maxlen && silence < silence_limit) {
            if (ACIA_STATUS & ACIA_RDRF) {
                buf[count++] = ACIA_DATA;
                silence = 0;
            } else {
                ++silence;
            }
        }
    }
    return count;
}

void serial_hangup(void) {
    /* Guard time: 1 second silence either side of the escape */
    wait_ticks(SERIAL_TICKS_PER_SEC);
    send_at_str("+++");
    wait_ticks(SERIAL_TICKS_PER_SEC);

    send_at_str("ATH");
    send_at_byte(0x0D);
}
