/*
 * Host-side tests for the protocol layer (src/meshcore.c).
 *
 * The serial port is replaced by a scripted fake: tests queue the bytes
 * the "radio" will send and inspect the frames the client wrote.  Time
 * is a counter that advances whenever the code under test looks at it,
 * so timeouts elapse instantly.
 *
 * Build and run with `make test`.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "meshcore.h"
#include "serial.h"
#include "charset.h"

/* ---- Fake serial port ---- */

static uint8_t  rx_data[65536];
static size_t   rx_size, rx_pos;
static uint8_t  tx_data[65536];
static size_t   tx_size;
static uint16_t ticks;
static int      dial_ok = 1;
static int      overflow_flag;

/* Replies released one per command written, like a real radio answering */
#define MAX_REPLIES 512
static struct { size_t start, len; } replies[MAX_REPLIES];
static uint8_t  reply_data[65536];
static size_t   reply_size;
static int      reply_count, reply_next;

uint8_t serial_init(void) { return 1; }
uint8_t serial_dial(const char *hostport) { (void)hostport; return (uint8_t)dial_ok; }
void serial_start_nmi(void) { }
void serial_stop_nmi(void) { }
void serial_hangup(void) { }
uint16_t serial_ticks(void) { return ticks++; }

uint8_t serial_rx_overflow(void) {
    int f = overflow_flag;
    overflow_flag = 0;
    return (uint8_t)f;
}

static void rx_append(const uint8_t *p, size_t n) {
    memcpy(rx_data + rx_size, p, n);
    rx_size += n;
}

void serial_send(const uint8_t *buf, uint16_t len) {
    memcpy(tx_data + tx_size, buf, len);
    tx_size += len;
    /* A complete command is header (3 bytes) then payload: release the
       next scripted reply when the payload part has been written. */
    if (len != 3 || buf[0] != FRAME_TO_DEVICE) {
        if (reply_next < reply_count) {
            rx_append(reply_data + replies[reply_next].start,
                      replies[reply_next].len);
            ++reply_next;
        }
    }
}

uint16_t serial_recv(uint8_t *buf, uint16_t maxlen, uint16_t silence_limit) {
    uint16_t n = 0;
    (void)silence_limit;
    while (n < maxlen && rx_pos < rx_size) buf[n++] = rx_data[rx_pos++];
    return n;
}

/* ---- Script helpers ---- */

static uint8_t  fr[400];
static size_t   fr_len;

static void frame_begin(uint8_t code) { fr_len = 0; fr[fr_len++] = code; }
static void frame_u8(uint8_t v) { fr[fr_len++] = v; }
static void frame_le32(uint32_t v) {
    fr[fr_len++] = (uint8_t)v; fr[fr_len++] = (uint8_t)(v >> 8);
    fr[fr_len++] = (uint8_t)(v >> 16); fr[fr_len++] = (uint8_t)(v >> 24);
}
static void frame_bytes(const void *p, size_t n) { memcpy(fr + fr_len, p, n); fr_len += n; }
static void frame_fill(uint8_t v, size_t n) { memset(fr + fr_len, v, n); fr_len += n; }
static void frame_str(const char *s) { frame_bytes(s, strlen(s)); }

static size_t wrap_frame(uint8_t *out) {
    out[0] = FRAME_FROM_DEVICE;
    out[1] = (uint8_t)fr_len;
    out[2] = (uint8_t)(fr_len >> 8);
    memcpy(out + 3, fr, fr_len);
    return fr_len + 3;
}

/* Queue the current frame as immediately available input (a push) */
static void push_now(void) {
    uint8_t tmp[420];
    rx_append(tmp, wrap_frame(tmp));
}

/* Start a new reply slot: released when the client sends its next command */
static void reply_begin(void) {
    replies[reply_count].start = reply_size;
    replies[reply_count].len = 0;
    ++reply_count;
}
/* Append the current frame to the reply slot being built */
static void reply_add(void) {
    size_t n = wrap_frame(reply_data + reply_size);
    reply_size += n;
    replies[reply_count - 1].len += n;
}
static void reply(void) { reply_begin(); reply_add(); }
/* A command that gets no answer at all */
static void reply_nothing(void) { reply_begin(); }

/* ---- Message capture ---- */

#define MAX_GOT 64
static mesh_msg_t got[MAX_GOT];
static int got_count;

void mesh_on_message(const mesh_msg_t *msg) {
    if (got_count < MAX_GOT) got[got_count++] = *msg;
}

/* ---- Test plumbing ---- */

static int failures, checks;
static const char *current_test;

#define CHECK(cond) do { \
    ++checks; \
    if (!(cond)) { \
        ++failures; \
        printf("  FAIL %s:%d: %s\n", current_test, __LINE__, #cond); \
    } \
} while (0)

/* Text as the client stores it (PETSCII) for an ASCII test string */
static const char *pet(const char *ascii) {
    static char out[4][256];
    static int slot;
    char *o = out[slot = (slot + 1) % 4];
    ascii_to_petscii_str(o, (const uint8_t *)ascii, 255);
    return o;
}

static void script_reset(void) {
    rx_size = rx_pos = tx_size = 0;
    reply_size = 0;
    reply_count = reply_next = 0;
    got_count = 0;
    overflow_flag = 0;
    dial_ok = 1;
}

static void q_self_info(const char *name) {
    frame_begin(PKT_SELF_INFO);
    frame_fill(0, 57);          /* adv_type .. radio_cr */
    frame_str(name);
}

static void q_time(uint32_t t) { frame_begin(PKT_CURR_TIME); frame_le32(t); }

static void q_contact(uint8_t key0, uint8_t type, const char *name, uint32_t seen) {
    uint8_t key[32];
    char nm[32];
    memset(key, key0, sizeof(key));
    memset(nm, 0, sizeof(nm));
    strncpy(nm, name, 31);
    frame_begin(PKT_CONTACT);
    frame_bytes(key, 32);
    frame_u8(type);
    frame_u8(0);                /* flags */
    frame_u8(0);                /* path_len */
    frame_fill(0, 64);          /* out_path */
    frame_bytes(nm, 32);
    frame_le32(seen);
    frame_le32(0); frame_le32(0); frame_le32(seen);
}

static void q_dm_v3(uint8_t key0, uint32_t ts, const char *text) {
    frame_begin(PKT_CONTACT_MSG_V3);
    frame_u8(0); frame_u8(0); frame_u8(0);   /* snr, reserved */
    frame_fill(key0, 6);
    frame_u8(0xFF);             /* path_len */
    frame_u8(0);                /* txt_type */
    frame_le32(ts);
    frame_str(text);
}

static void q_chan_v3(uint8_t ch, uint32_t ts, const char *text) {
    frame_begin(PKT_CHANNEL_MSG_V3);
    frame_u8(0); frame_u8(0); frame_u8(0);
    frame_u8(ch);
    frame_u8(0xFF);
    frame_u8(0);
    frame_le32(ts);
    frame_str(text);
}

static void q_simple(uint8_t code) { frame_begin(code); }

#define DEVICE_TIME 1800000000UL

/* Connect with the standard handshake replies */
static char companion[20];
static uint8_t connect_default(void) {
    script_reset();
    q_self_info("C64 Node"); reply();
    q_time(DEVICE_TIME);     reply();
    return mesh_connect("host:5000", companion);
}

/* Last command frame the client wrote: payload pointer and length */
static const uint8_t *last_cmd(size_t *len) {
    size_t pos = 0, last = 0, flen = 0;
    while (pos + 3 <= tx_size) {
        flen = tx_data[pos + 1] | ((size_t)tx_data[pos + 2] << 8);
        last = pos;
        pos += 3 + flen;
    }
    *len = flen;
    return tx_data + last + 3;
}

/* Count command frames with the given code written so far */
static int count_cmds(uint8_t code) {
    size_t pos = 0;
    int n = 0;
    while (pos + 3 <= tx_size) {
        size_t flen = tx_data[pos + 1] | ((size_t)tx_data[pos + 2] << 8);
        if (tx_data[pos + 3] == code) ++n;
        pos += 3 + flen;
    }
    return n;
}

/* ---- Tests ---- */

static void test_connect(void) {
    size_t len;
    const uint8_t *cmd;

    current_test = "connect";
    CHECK(connect_default() == 1);
    CHECK(strcmp(companion, pet("C64 Node")) == 0);
    CHECK(mesh_fail_count == 0);
    CHECK(tx_data[0] == FRAME_TO_DEVICE && tx_data[1] == 13 && tx_data[2] == 0);
    CHECK(memcmp(tx_data + 3, "\x01\x03      mccli", 13) == 0);
    cmd = last_cmd(&len);
    CHECK(len == 1 && cmd[0] == CMD_GET_DEVICE_TIME);
    /* "C64 Node" is 8 chars: 160 - 2 - 8 */
    CHECK(mesh_max_channel_text() == 150);
}

static void test_connect_failures(void) {
    current_test = "connect failures";

    script_reset();
    dial_ok = 0;
    CHECK(mesh_connect("host:5000", companion) == 0);
    CHECK(tx_size == 0);

    /* No reply to either handshake attempt */
    script_reset();
    reply_nothing(); reply_nothing();
    CHECK(mesh_connect("host:5000", companion) == 0);
    CHECK(count_cmds(CMD_APP_START) == 2);

    /* First reply garbled, second attempt succeeds */
    script_reset();
    reply_nothing();
    q_self_info("Retry"); reply();
    q_time(DEVICE_TIME);  reply();
    CHECK(mesh_connect("host:5000", companion) == 1);
    CHECK(strcmp(companion, pet("Retry")) == 0);
}

static void test_resync_after_garbage(void) {
    uint8_t junk[] = { 0x4F, 0x4B, 0x0D, 0x0A,          /* "OK\r\n" modem chatter */
                       0x3E, 0xFF, 0xFF,                 /* marker + impossible length */
                       0x3E, 0x00, 0x00 };               /* marker + zero length */
    current_test = "resync";
    connect_default();
    script_reset();
    rx_append(junk, sizeof(junk));
    q_simple(PUSH_MSG_WAITING); push_now();
    CHECK(mesh_process_incoming() & 0x01);
}

static void test_overflow_discards_partial(void) {
    uint8_t partial[] = { 0x3E, 0x20, 0x00, 0x08, 0x01 };   /* start of a 32-byte frame */
    current_test = "overflow";
    connect_default();
    script_reset();
    rx_append(partial, sizeof(partial));
    CHECK(mesh_process_incoming() == 0);
    /* The rest of that frame was lost; without the reset the next frame
       would be swallowed as its payload. */
    overflow_flag = 1;
    q_simple(PUSH_MSG_WAITING); push_now();
    CHECK(mesh_process_incoming() & 0x01);
}

static void test_sync_delivers_messages(void) {
    current_test = "sync";
    connect_default();
    script_reset();

    q_chan_v3(2, 1800000100UL, "Alice: hello there");    reply();
    /* original (pre-V3) DM layout from an unknown sender */
    frame_begin(PKT_CONTACT_MSG);
    frame_fill(0xAB, 6); frame_u8(0xFF); frame_u8(0);
    frame_le32(1800000101UL); frame_str("old style");
    reply();
    /* signed DM: 4 signature bytes precede the text */
    frame_begin(PKT_CONTACT_MSG_V3);
    frame_u8(0); frame_u8(0); frame_u8(0);
    frame_fill(0xAB, 6); frame_u8(0xFF); frame_u8(2);
    frame_le32(1800000102UL); frame_fill(0x99, 4); frame_str("signed");
    reply();
    q_simple(PKT_NO_MORE_MSGS); reply();

    CHECK(mesh_sync() == 3);
    CHECK(got_count == 3);
    CHECK(got[0].is_channel == 1 && got[0].channel_idx == 2);
    CHECK(strcmp(got[0].text, pet("Alice: hello there")) == 0);
    CHECK(got[1].is_channel == 0);
    CHECK(strcmp(got[1].text, pet("old style")) == 0);
    CHECK(strcmp(got[2].text, pet("signed")) == 0);
    CHECK(count_cmds(CMD_SYNC_NEXT_MSG) == 4);
}

static void test_sync_batches(void) {
    int i;
    current_test = "sync batches";
    connect_default();
    script_reset();
    for (i = 0; i < MESH_SYNC_BATCH + 2; ++i) {
        q_chan_v3(0, 1800000100UL + i, "Bob: msg"); reply();
    }
    q_simple(PKT_NO_MORE_MSGS); reply();

    CHECK(mesh_sync() == MESH_SYNC_BATCH);
    CHECK(mesh_process_incoming() & 0x01);     /* more to fetch */
    CHECK(mesh_sync() == 2);
    CHECK((mesh_process_incoming() & 0x01) == 0);
    CHECK(got_count == MESH_SYNC_BATCH + 2);
}

/* The bug this layer was restructured for: a message that arrives after
   its SYNC command timed out must still be delivered. */
static void test_late_message_not_lost(void) {
    uint8_t ack[4];
    uint16_t tmo;
    uint8_t before;

    current_test = "late reply";
    connect_default();
    script_reset();
    q_simple(PKT_CONTACTS_START); frame_le32(1); reply();
    q_contact(0x11, ADV_TYPE_CHAT, "Alice", 100); reply_add();
    q_simple(PKT_CONTACTS_END); reply_add();
    CHECK(mesh_get_contacts() == 1);

    /* SYNC gets no answer in time */
    script_reset();
    reply_nothing();
    before = mesh_fail_count;
    CHECK(mesh_sync() == 0);
    CHECK(mesh_fail_count == before + 1);
    CHECK(got_count == 0);

    /* ...then the message turns up while we wait for a send's reply */
    reply_begin();
    q_dm_v3(0x11, 1800000200UL, "late but here"); reply_add();
    frame_begin(PKT_MSG_SENT); frame_u8(0); frame_le32(0xDEADBEEF); frame_le32(5000);
    reply_add();
    CHECK(mesh_send_dm(0, pet("hi"), ack, &tmo) == MESH_SEND_ACK);
    CHECK(got_count == 1);
    CHECK(strcmp(got[0].text, pet("late but here")) == 0);
    CHECK(got[0].contact_idx == 0 && got[0].new_contact == 0);
    CHECK(mesh_fail_count == 0);

    /* ...and equally if it arrives with nothing waiting at all */
    script_reset();
    q_dm_v3(0x11, 1800000201UL, "idle arrival"); push_now();
    mesh_process_incoming();
    CHECK(got_count == 1);
    CHECK(strcmp(got[0].text, pet("idle arrival")) == 0);
}

static void test_contacts_filter_and_overflow(void) {
    int i;
    char name[16];
    size_t len;
    const uint8_t *cmd;

    current_test = "contacts";
    connect_default();
    script_reset();

    /* 40 chat contacts (seen = 1000 + i), with repeaters, rooms and
       sensors mixed in, all in one stream */
    q_simple(PKT_CONTACTS_START); frame_le32(80); reply();
    for (i = 0; i < 40; ++i) {
        snprintf(name, sizeof(name), "Chat%02d", i);
        q_contact((uint8_t)(0x20 + i), ADV_TYPE_CHAT, name, 1000 + i); reply_add();
        q_contact((uint8_t)(0x80 + i), (uint8_t)(2 + i % 3), "Infra", 5000 + i); reply_add();
    }
    q_simple(PKT_CONTACTS_END); reply_add();
    /* reply to the command that follows the contact fetch */
    q_simple(PKT_NO_MORE_MSGS); reply();

    CHECK(mesh_get_contacts() == MAX_FETCHED_CONTACTS);
    CHECK(mesh_num_contacts == MAX_FETCHED_CONTACTS);

    /* Only chat contacts, and the 32 most recently heard of the 40 */
    for (i = 0; i < mesh_num_contacts; ++i) {
        CHECK(memcmp(mesh_contacts[i].name, pet("Chat"), 4) == 0);
        CHECK(mesh_contacts[i].prefix[0] >= 0x20 + 8 && mesh_contacts[i].prefix[0] < 0x20 + 40);
    }

    /* The whole stream was consumed: the next command sees its own reply
       rather than a leftover CONTACT frame */
    CHECK(mesh_sync() == 0);
    CHECK(mesh_fail_count == 0);
    cmd = last_cmd(&len);
    CHECK(len == 1 && cmd[0] == CMD_SYNC_NEXT_MSG);
    CHECK(rx_pos == rx_size);
}

static void test_unknown_dm_sender(void) {
    int i;
    char name[16];

    current_test = "unknown sender";
    connect_default();
    script_reset();
    q_simple(PKT_CONTACTS_START); frame_le32(1); reply();
    q_contact(0x11, ADV_TYPE_CHAT, "Alice", 100); reply_add();
    q_simple(PKT_CONTACTS_END); reply_add();
    mesh_get_contacts();

    script_reset();
    q_dm_v3(0xC4, 1800000300UL, "who am i"); push_now();
    q_dm_v3(0xC4, 1800000301UL, "again");    push_now();
    q_dm_v3(0x11, 1800000302UL, "known");    push_now();
    mesh_process_incoming();

    CHECK(got_count == 3);
    /* Its own conversation, not contact 0's */
    CHECK(got[0].contact_idx == 1 && got[0].new_contact == 1);
    /* (the name is built from a C literal, so it is plain ASCII on the host) */
    CHECK(strcmp(got[0].sender, "?c4c4c4") == 0);
    CHECK(got[1].contact_idx == 1 && got[1].new_contact == 0);
    CHECK(got[2].contact_idx == 0 && got[2].new_contact == 0);
    CHECK(mesh_num_contacts == 2);
    CHECK(memcmp(mesh_contacts[1].prefix, "\xC4\xC4\xC4\xC4\xC4\xC4", 6) == 0);

    /* With the table full, ad-hoc slots are recycled, never fetched ones */
    script_reset();
    q_simple(PKT_CONTACTS_START); frame_le32(32); reply();
    for (i = 0; i < MAX_FETCHED_CONTACTS; ++i) {
        snprintf(name, sizeof(name), "Chat%02d", i);
        q_contact((uint8_t)(0x20 + i), ADV_TYPE_CHAT, name, 1000 + i); reply_add();
    }
    q_simple(PKT_CONTACTS_END); reply_add();
    mesh_get_contacts();

    script_reset();
    for (i = 0; i < MAX_ADHOC_CONTACTS + 1; ++i) {
        q_dm_v3((uint8_t)(0xD0 + i), 1800000400UL + i, "x"); push_now();
    }
    mesh_process_incoming();
    CHECK(got_count == MAX_ADHOC_CONTACTS + 1);
    CHECK(mesh_num_contacts == MAX_CONTACTS);
    for (i = 0; i < MAX_ADHOC_CONTACTS; ++i) {
        CHECK(got[i].contact_idx == MAX_FETCHED_CONTACTS + i && got[i].new_contact == 1);
    }
    CHECK(got[MAX_ADHOC_CONTACTS].contact_idx == MAX_FETCHED_CONTACTS);
    CHECK(got[MAX_ADHOC_CONTACTS].new_contact == 1);
}

static void test_send_channel(void) {
    size_t len;
    const uint8_t *cmd;
    char longtext[200];

    current_test = "send channel";
    connect_default();

    script_reset();
    q_simple(PKT_OK); reply();
    CHECK(mesh_send(3, pet("Hello World")) == MESH_SEND_OK);
    cmd = last_cmd(&len);
    CHECK(len == 7 + 11);
    CHECK(cmd[0] == CMD_SEND_CHAN_TXT_MSG && cmd[1] == 0 && cmd[2] == 3);
    /* Timestamp comes from the radio's clock, not the C64's */
    {
        uint32_t ts = cmd[3] | ((uint32_t)cmd[4] << 8) | ((uint32_t)cmd[5] << 16) | ((uint32_t)cmd[6] << 24);
        CHECK(ts >= DEVICE_TIME && ts < DEVICE_TIME + 3600);
    }
    CHECK(memcmp(cmd + 7, "Hello World", 11) == 0);

    /* Radio refuses */
    script_reset();
    q_simple(PKT_ERR); frame_u8(2); reply();
    CHECK(mesh_send(3, pet("nope")) == MESH_SEND_FAIL);

    /* Radio silent */
    script_reset();
    reply_nothing();
    CHECK(mesh_send(3, pet("nope")) == MESH_SEND_FAIL);
    CHECK(mesh_fail_count == 1);

    /* Over-long text is cut to what the radio will actually transmit */
    script_reset();
    memset(longtext, 0x41, sizeof(longtext) - 1);   /* PETSCII 'a' */
    longtext[sizeof(longtext) - 1] = '\0';
    q_simple(PKT_OK); reply();
    CHECK(mesh_send(0, longtext) == MESH_SEND_OK);
    cmd = last_cmd(&len);
    CHECK(len == 7u + mesh_max_channel_text());
}

static void test_send_dm(void) {
    size_t len;
    const uint8_t *cmd;
    uint8_t ack[4] = { 0, 0, 0, 0 };
    uint16_t tmo = 0;

    current_test = "send dm";
    connect_default();
    script_reset();
    q_simple(PKT_CONTACTS_START); frame_le32(1); reply();
    q_contact(0x11, ADV_TYPE_CHAT, "Alice", 100); reply_add();
    q_simple(PKT_CONTACTS_END); reply_add();
    mesh_get_contacts();

    script_reset();
    frame_begin(PKT_MSG_SENT); frame_u8(0); frame_le32(0x04030201); frame_le32(10000);
    reply();
    CHECK(mesh_send_dm(0, pet("ping"), ack, &tmo) == MESH_SEND_ACK);
    CHECK(memcmp(ack, "\x01\x02\x03\x04", 4) == 0);
    /* 10 s estimate plus slack, in ticks */
    CHECK(tmo >= 10 * SERIAL_TICKS_PER_SEC && tmo <= 15 * SERIAL_TICKS_PER_SEC);
    cmd = last_cmd(&len);
    CHECK(len == 13 + 4);
    CHECK(cmd[0] == CMD_SEND_TXT_MSG && cmd[1] == 0 && cmd[2] == 0);
    CHECK(memcmp(cmd + 7, "\x11\x11\x11\x11\x11\x11", 6) == 0);
    CHECK(memcmp(cmd + 13, "ping", 4) == 0);

    /* Refused (e.g. contact unknown to the radio): must not report an ack */
    script_reset();
    q_simple(PKT_ERR); frame_u8(2); reply();
    CHECK(mesh_send_dm(0, pet("ping"), ack, &tmo) == MESH_SEND_FAIL);

    /* No such contact: nothing is sent */
    script_reset();
    CHECK(mesh_send_dm(9, pet("ping"), ack, &tmo) == MESH_SEND_FAIL);
    CHECK(tx_size == 0);
}

static void test_acks_and_pushes(void) {
    uint8_t ack[4];
    uint8_t flags;

    current_test = "acks";
    connect_default();
    script_reset();

    /* An ack that arrives while a command is waiting must be kept */
    reply_begin();
    frame_begin(PUSH_ACK); frame_le32(0x11111111); frame_le32(1234); reply_add();
    q_simple(PUSH_MSG_WAITING); reply_add();
    q_simple(PKT_OK); reply_add();
    CHECK(mesh_send(0, pet("x")) == MESH_SEND_OK);

    frame_begin(PUSH_ACK); frame_le32(0x22222222); frame_le32(1234); push_now();
    flags = mesh_process_incoming();
    CHECK(flags & 0x02);
    CHECK(flags & 0x01);    /* MSG_WAITING seen during the send is remembered */

    CHECK(mesh_next_ack(ack) == 1 && memcmp(ack, "\x11\x11\x11\x11", 4) == 0);
    CHECK(mesh_next_ack(ack) == 1 && memcmp(ack, "\x22\x22\x22\x22", 4) == 0);
    CHECK(mesh_next_ack(ack) == 0);
}

static void test_reconnect_threshold(void) {
    int i;
    current_test = "reconnect";
    connect_default();

    script_reset();
    for (i = 0; i < MESH_FAIL_THRESHOLD; ++i) reply_nothing();
    for (i = 0; i < MESH_FAIL_THRESHOLD; ++i) mesh_sync();
    CHECK(mesh_fail_count >= MESH_FAIL_THRESHOLD);

    script_reset();
    q_self_info("C64 Node"); reply();
    q_time(DEVICE_TIME + 60); reply();
    CHECK(mesh_reconnect("host:5000", companion) == 1);
    CHECK(mesh_fail_count == 0);
}

static void test_text_conversion(void) {
    char out[64];
    static const uint8_t utf8[] = { 0x48, 0x69, 0x20, 0xF0, 0x9F, 0x98, 0x80, 0x20,
                                    0x63, 0x61, 0x66, 0xC3, 0xA9, 0x0A, 0x78, 0x07, 0x79, 0 };
    current_test = "text";

    /* "Hi <emoji> caf<e-acute>\nx<BEL>y": one '?' per non-ASCII character,
       newline becomes a space, other control characters vanish */
    ascii_to_petscii_str(out, utf8, sizeof(utf8));
    CHECK(strlen(out) == 12);
    CHECK((uint8_t)out[0] == 0xC8 && (uint8_t)out[1] == 0x49);   /* 'H' 'i' */
    CHECK(out[3] == 0x3F && out[8] == 0x3F);
    CHECK(out[9] == 0x20 && out[10] == 0x58 && out[11] == 0x59);

    /* Round trip for everything that can be typed or shown */
    {
        uint8_t c;
        for (c = 0x20; c < 0x7F; ++c) {
            uint8_t p = ascii_to_petscii(c);
            if (c == 0x60 || c >= 0x7B) continue;      /* approximated */
            CHECK(p != 0 && petscii_to_ascii(p) == c);
        }
    }

    /* Word wrap */
    CHECK(wrap_len((const uint8_t *)"hello world", 11, 40) == 11);
    CHECK(wrap_len((const uint8_t *)"hello world", 11, 8) == 5);   /* break at the space */
    CHECK(wrap_len((const uint8_t *)"hello world", 11, 5) == 5);   /* space right at the edge */
    CHECK(wrap_len((const uint8_t *)"helloworld!", 11, 4) == 4);   /* no space: hard break */
    CHECK(wrap_len((const uint8_t *)"", 0, 40) == 0);
}

int main(void) {
    test_connect();
    test_connect_failures();
    test_resync_after_garbage();
    test_overflow_discards_partial();
    test_sync_delivers_messages();
    test_sync_batches();
    test_late_message_not_lost();
    test_contacts_filter_and_overflow();
    test_unknown_dm_sender();
    test_send_channel();
    test_send_dm();
    test_acks_and_pushes();
    test_reconnect_threshold();
    test_text_conversion();

    printf("%d checks, %d failed\n", checks, failures);
    return failures ? EXIT_FAILURE : EXIT_SUCCESS;
}
