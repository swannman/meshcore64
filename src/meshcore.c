#include <string.h>
#include "meshcore.h"
#include "serial.h"
#include "charset.h"

/* Protocol version we advertise */
#define APP_VERSION  0x03

/* Silence limit for one receive pass (~15ms at 1MHz). Timeouts proper
   are measured with serial_ticks(), not by counting these. */
#define RX_SILENCE   1000u

/* How long to wait for the reply to a command */
#define CMD_TIMEOUT       (2u * SERIAL_TICKS_PER_SEC)
/* Longest gap tolerated between frames of the contact list */
#define CONTACTS_TIMEOUT  (3u * SERIAL_TICKS_PER_SEC)
/* Slack added to the radio's delivery estimate before giving up on an ack */
#define ACK_SLACK_TICKS   (3u * SERIAL_TICKS_PER_SEC)

/* Reply classes a command can wait for (PKT_ERR is always accepted) */
#define RESP_SELF_INFO     0
#define RESP_DEVICE_INFO   1
#define RESP_CHANNEL_INFO  2
#define RESP_TIME          3
#define RESP_SENT          4
#define RESP_SYNC          5

/* Global state */
channel_t  mesh_channels[MAX_CHANNELS];
uint8_t    mesh_num_channels;
contact_t  mesh_contacts[MAX_CONTACTS];
uint8_t    mesh_num_contacts;
uint8_t    mesh_fail_count;

/* Length of our own node name as the radio knows it (untruncated) */
static uint8_t self_name_len;

/* Next ad-hoc contact slot to recycle once all are in use */
static uint8_t adhoc_next;

/* last_advert timestamp per fetched contact, used while loading to keep
   the most recently heard ones */
static uint32_t contact_seen[MAX_FETCHED_CONTACTS];

/* Ack ring buffer — holds multiple PUSH_ACK codes between polls */
#define MAX_ACK_BUF 8
static uint8_t ack_buf[MAX_ACK_BUF][4];
static uint8_t ack_head;
static uint8_t ack_tail;

/* Set when the radio says it has messages queued for us */
static uint8_t msg_waiting;

/* Unix time, taken from the radio's clock at connect and advanced with
   the jiffy clock. */
static uint32_t now_secs;
static uint16_t now_ticks;   /* serial_ticks() value now_secs corresponds to */
static uint8_t  time_synced;

/* RX accumulation buffer (one max-size frame plus header, with slack) */
static uint8_t  rx_buf[MAX_FRAME_SIZE + 24];
static uint16_t rx_len;

/* Temp buffer for building outbound payloads */
static uint8_t  tx_buf[13 + MSG_TEXT_LEN + 3];

/* Buffer for extracted frame payload */
static uint8_t  frame_buf[MAX_FRAME_SIZE];

/* Message being delivered to the application */
static mesh_msg_t rx_msg;

/* ---- Helpers ---- */

static uint32_t read_le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void set_time(uint32_t secs) {
    if (secs > 1700000000UL) {  /* sanity: after ~Nov 2023 */
        now_secs = secs;
        now_ticks = serial_ticks();
        time_synced = 1;
    }
}

/* Advance now_secs by the whole seconds elapsed. Must be called more
   often than the tick counter wraps (~18 min); the main loop does. */
static void tick_time(void) {
    uint16_t elapsed = (uint16_t)(serial_ticks() - now_ticks);
    while (elapsed >= SERIAL_TICKS_PER_SEC) {
        ++now_secs;
        now_ticks += SERIAL_TICKS_PER_SEC;
        elapsed -= SERIAL_TICKS_PER_SEC;
    }
}

/* ---- Low-level frame I/O ---- */

/* Send a frame: 0x3C + LE16 length + payload */
static void send_frame(const uint8_t *payload, uint16_t len) {
    uint8_t hdr[3];
    hdr[0] = FRAME_TO_DEVICE;
    hdr[1] = (uint8_t)(len & 0xFF);
    hdr[2] = (uint8_t)(len >> 8);
    serial_send(hdr, 3);
    serial_send(payload, len);
}

/* Try to extract one complete frame from rx_buf.
   Frame format: 0x3E + LE16(len) + payload[len]
   Returns payload length (copied to frame_buf), or 0 if no complete
   frame is buffered yet. Garbage before a marker and markers followed
   by an impossible length are skipped. */
static uint16_t extract_frame(void) {
    uint16_t frame_len, total, i;

    for (;;) {
        /* Drop anything before the next frame marker */
        for (i = 0; i < rx_len && rx_buf[i] != FRAME_FROM_DEVICE; ++i) { }
        if (i > 0) {
            rx_len -= i;
            memmove(rx_buf, rx_buf + i, rx_len);
        }

        /* Need at least header (3 bytes) */
        if (rx_len < 3) return 0;

        frame_len = (uint16_t)rx_buf[1] | ((uint16_t)rx_buf[2] << 8);
        if (frame_len == 0 || frame_len > MAX_FRAME_SIZE) {
            /* Not a real frame start — skip this marker and rescan */
            rx_buf[0] = 0;
            continue;
        }

        total = 3 + frame_len;
        if (rx_len < total) return 0;  /* Incomplete frame */

        memcpy(frame_buf, rx_buf + 3, frame_len);
        rx_len -= total;
        if (rx_len > 0) {
            memmove(rx_buf, rx_buf + total, rx_len);
        }
        return frame_len;
    }
}

/* Return the next frame, reading from serial if none is buffered.
   Returns 0 if nothing complete arrived in this pass. */
static uint16_t next_frame(void) {
    uint16_t plen;

    if (serial_rx_overflow()) {
        rx_len = 0;   /* bytes were lost: whatever is buffered is suspect */
    }

    plen = extract_frame();
    if (plen > 0) return plen;

    if (rx_len < sizeof(rx_buf)) {
        rx_len += serial_recv(rx_buf + rx_len,
                              (uint16_t)(sizeof(rx_buf) - rx_len), RX_SILENCE);
    }
    return extract_frame();
}

/* ---- Contacts ---- */

static uint8_t find_contact(const uint8_t *prefix6) {
    uint8_t i;
    for (i = 0; i < mesh_num_contacts; ++i) {
        if (memcmp(mesh_contacts[i].prefix, prefix6, 6) == 0) {
            return i;
        }
    }
    return 0xFF;
}

/* Give a DM sender we have no contact entry for its own slot, named
   after its key ("?a1b2c3"), so its messages get their own conversation
   and can be replied to. Sets rx_msg.new_contact. */
static uint8_t add_adhoc_contact(const uint8_t *prefix6) {
    static const char hex[] = "0123456789abcdef";
    uint8_t idx, i;
    char *name;

    if (mesh_num_contacts < MAX_CONTACTS) {
        idx = mesh_num_contacts++;
    } else {
        /* All slots used: recycle the ad-hoc ones in turn */
        idx = MAX_FETCHED_CONTACTS + adhoc_next;
        adhoc_next = (adhoc_next + 1) % MAX_ADHOC_CONTACTS;
    }

    memcpy(mesh_contacts[idx].prefix, prefix6, 6);
    name = mesh_contacts[idx].name;
    name[0] = '?';
    for (i = 0; i < 3; ++i) {
        name[1 + i * 2] = hex[prefix6[i] >> 4];
        name[2 + i * 2] = hex[prefix6[i] & 0x0F];
    }
    name[7] = '\0';

    rx_msg.new_contact = 1;
    return idx;
}

/* ---- Incoming frame handling ---- */

/* If frame_buf holds a received message (any of the four layouts),
   parse it, hand it to the application and return 1. Returns 0 for
   every other frame type.

   Layouts, with `off` = 1 for the original frames and 4 for V3 (which
   insert snr + 2 reserved bytes after the packet type):

   Channel message (0x08 / 0x11):
     [off]       channel_idx
     [off+1]     path_len
     [off+2]     txt_type
     [off+3..6]  timestamp
     [off+7..]   text ("name: message")

   Direct message (0x07 / 0x10):
     [off..+5]   pubkey_prefix (6 bytes)
     [off+6]     path_len
     [off+7]     txt_type
     [off+8..11] timestamp
     [off+12..]  text (preceded by a 4-byte signature if txt_type == 2) */
static uint8_t handle_message_frame(uint16_t plen) {
    uint8_t code = frame_buf[0];
    uint8_t off, toff, is_channel, n;

    if (code == PKT_CHANNEL_MSG || code == PKT_CONTACT_MSG) {
        off = 1;
    } else if (code == PKT_CHANNEL_MSG_V3 || code == PKT_CONTACT_MSG_V3) {
        off = 4;
    } else {
        return 0;
    }
    is_channel = (code == PKT_CHANNEL_MSG || code == PKT_CHANNEL_MSG_V3);

    if (is_channel) {
        toff = off + 7;
        if (plen <= toff) return 1;   /* malformed: consume, nothing to show */
        rx_msg.channel_idx = frame_buf[off];
        rx_msg.contact_idx = 0xFF;
        rx_msg.new_contact = 0;
        rx_msg.sender[0] = '\0';
    } else {
        toff = off + 12;
        if (frame_buf[off + 7] == 2) toff += 4;   /* signed message */
        if (plen <= toff) return 1;
        rx_msg.channel_idx = 0xFF;
        rx_msg.new_contact = 0;
        rx_msg.contact_idx = find_contact(frame_buf + off);
        if (rx_msg.contact_idx == 0xFF) {
            rx_msg.contact_idx = add_adhoc_contact(frame_buf + off);
        }
        strcpy(rx_msg.sender, mesh_contacts[rx_msg.contact_idx].name);
    }
    rx_msg.is_channel = is_channel;

    n = (plen - toff < MSG_TEXT_LEN) ? (uint8_t)(plen - toff) : MSG_TEXT_LEN;
    ascii_to_petscii_str(rx_msg.text, frame_buf + toff, n);

    /* Fallback clock for firmware without GET_DEVICE_TIME: the sender's
       timestamp is better than nothing. */
    if (!time_synced) set_time(read_le32(frame_buf + toff - 4));

    mesh_on_message(&rx_msg);
    return 1;
}

/* Deal with a frame nobody was waiting for: push notifications, and
   replies that arrived after their command had already timed out.
   Message frames are always delivered — the radio dequeued them when
   it sent them, so dropping one here would lose it for good. */
static void dispatch_frame(uint16_t plen) {
    uint8_t code = frame_buf[0];
    uint8_t next;

    if (code == PUSH_MSG_WAITING) {
        msg_waiting = 1;
    } else if (code == PUSH_ACK && plen >= 5) {
        next = (ack_head + 1) % MAX_ACK_BUF;
        if (next != ack_tail) {  /* not full */
            memcpy(ack_buf[ack_head], frame_buf + 1, 4);
            ack_head = next;
        }
    } else {
        handle_message_frame(plen);
    }
}

static uint8_t is_expected(uint8_t resp_class, uint8_t code) {
    if (code == PKT_ERR) return 1;
    switch (resp_class) {
        case RESP_SELF_INFO:    return code == PKT_SELF_INFO;
        case RESP_DEVICE_INFO:  return code == PKT_DEVICE_INFO;
        case RESP_CHANNEL_INFO: return code == PKT_CHANNEL_INFO;
        case RESP_TIME:         return code == PKT_CURR_TIME;
        case RESP_SENT:         return code == PKT_OK || code == PKT_MSG_SENT;
        default:                /* RESP_SYNC */
            return code == PKT_NO_MORE_MSGS ||
                   code == PKT_CONTACT_MSG || code == PKT_CHANNEL_MSG ||
                   code == PKT_CONTACT_MSG_V3 || code == PKT_CHANNEL_MSG_V3;
    }
}

/* Send a command and wait for its reply (a frame of the given class, or
   PKT_ERR). Anything else that arrives meanwhile is dispatched normally.
   Returns the payload length (reply in frame_buf), or 0 on timeout. */
static uint16_t cmd_wait(const uint8_t *cmd, uint16_t cmd_len, uint8_t resp_class) {
    uint16_t plen;
    uint16_t start;

    send_frame(cmd, cmd_len);
    start = serial_ticks();

    for (;;) {
        plen = next_frame();
        if (plen > 0) {
            mesh_fail_count = 0;  /* The device is talking to us */
            if (is_expected(resp_class, frame_buf[0])) return plen;
            dispatch_frame(plen);
        } else if ((uint16_t)(serial_ticks() - start) >= CMD_TIMEOUT) {
            break;
        }
    }

    ++mesh_fail_count;
    return 0;
}

/* ---- Connection ---- */

/* Dial, switch to interrupt-driven receive, do the APP_START handshake
   and read the device clock. */
static uint8_t link_up(const char *ip_port, char *companion_name) {
    uint16_t plen = 0;
    uint8_t  attempt;

    mesh_fail_count = 0;
    msg_waiting = 0;
    ack_head = ack_tail = 0;

    if (!serial_dial(ip_port)) {
        return 0;
    }

    /* Bytes are now buffered by interrupt, so none are lost during
       CPU-intensive processing (memcpy, screen updates, etc.) */
    serial_start_nmi();

    /* APP_START handshake (must be first command).
       Payload: 0x01 0x03 0x20 0x20 0x20 0x20 0x20 0x20 "mccli"
       Matches meshcore_py exactly: bytearray(b"\x01\x03      mccli")
       Tried twice: leftover modem chatter can garble the first reply. */
    for (attempt = 0; attempt < 2; ++attempt) {
        rx_len = 0;
        tx_buf[0] = CMD_APP_START;
        tx_buf[1] = APP_VERSION;
        memset(tx_buf + 2, 0x20, 6);              /* 6 spaces */
        tx_buf[8]  = 0x6D; tx_buf[9]  = 0x63;     /* "mccli" in ASCII */
        tx_buf[10] = 0x63; tx_buf[11] = 0x6C;
        tx_buf[12] = 0x69;
        plen = cmd_wait(tx_buf, 13, RESP_SELF_INFO);
        if (plen > 0 && frame_buf[0] == PKT_SELF_INFO) break;
        plen = 0;
    }
    if (plen == 0) return 0;

    /* SELF_INFO payload layout (verified against test vectors):
       [0]     packet_type (0x05)
       [1]     adv_type
       [2]     tx_power
       [3]     max_tx_power
       [4-35]  public_key (32 bytes)
       [36-39] adv_lat (LE32)
       [40-43] adv_lon (LE32)
       [44]    multi_acks
       [45]    adv_loc_policy
       [46]    telemetry_mode
       [47]    manual_add_contacts
       [48-51] radio_freq (LE32)
       [52-55] radio_bw (LE32)
       [56]    radio_sf
       [57]    radio_cr
       [58+]   name (ASCII, variable length) */
    if (plen > 58) {
        self_name_len = (plen - 58 < 32) ? (uint8_t)(plen - 58) : 32;
        ascii_to_petscii_str(companion_name, frame_buf + 58,
                             (uint8_t)(self_name_len < 19 ? self_name_len : 19));
    } else {
        self_name_len = 8;
        strcpy(companion_name, "meshcore");
    }

    /* Outgoing messages carry our timestamp, so use the radio's clock.
       CURR_TIME: [0]=0x09 [1-4]=unix time (LE32) */
    tx_buf[0] = CMD_GET_DEVICE_TIME;
    plen = cmd_wait(tx_buf, 1, RESP_TIME);
    if (plen >= 5 && frame_buf[0] == PKT_CURR_TIME) {
        set_time(read_le32(frame_buf + 1));
    }

    mesh_fail_count = 0;
    return 1;
}

uint8_t mesh_connect(const char *ip_port, char *companion_name) {
    mesh_num_channels = 0;
    mesh_num_contacts = 0;
    adhoc_next = 0;
    self_name_len = 0;
    now_secs = 0;
    now_ticks = serial_ticks();
    time_synced = 0;

    if (!link_up(ip_port, companion_name)) {
        strcpy(companion_name, "?");
        return 0;
    }
    return 1;
}

uint8_t mesh_reconnect(const char *ip_port, char *companion_name) {
    serial_hangup();
    return link_up(ip_port, companion_name);
}

uint8_t mesh_query_device(void) {
    uint16_t plen;

    /* DEVICE_QUERY: 0x16 0x03 */
    tx_buf[0] = CMD_DEVICE_QUERY;
    tx_buf[1] = APP_VERSION;
    plen = cmd_wait(tx_buf, 2, RESP_DEVICE_INFO);

    if (plen >= 4 && frame_buf[0] == PKT_DEVICE_INFO) {
        /* [0] pkt_type (0x0D)
           [1] fw_ver
           [2] max_contacts / 2
           [3] max_channels */
        mesh_num_channels = frame_buf[3];
        if (mesh_num_channels > MAX_CHANNELS)
            mesh_num_channels = MAX_CHANNELS;
    }

    return mesh_num_channels;
}

uint8_t mesh_get_channels(void) {
    uint8_t i;
    uint16_t plen;

    for (i = 0; i < mesh_num_channels; ++i) {
        tx_buf[0] = CMD_GET_CHANNEL;
        tx_buf[1] = i;
        plen = cmd_wait(tx_buf, 2, RESP_CHANNEL_INFO);

        mesh_channels[i].valid = 0;

        if (plen >= 34 && frame_buf[0] == PKT_CHANNEL_INFO) {
            /* [0]     pkt_type (0x12)
               [1]     channel_idx
               [2-33]  name (32 bytes, null-terminated)
               [34-49] secret (16 bytes) */
            ascii_to_petscii_str(mesh_channels[i].name,
                                 frame_buf + 2, CHANNEL_NAME_LEN);
            mesh_channels[i].valid = (mesh_channels[i].name[0] != '\0');
        }
    }

    return mesh_num_channels;
}

/* Store the CONTACT frame in frame_buf if it is a chat contact.
   CONTACT payload:
     [0]       pkt_type (0x03)
     [1-32]    public_key (32 bytes)
     [33]      type
     [34]      flags
     [35]      path_len
     [36-99]   out_path (64 bytes)
     [100-131] name (32 bytes, null-terminated)
     [132-135] last_advert timestamp (LE32)
     [136+]    lat, lon, lastmod */
static void store_contact(uint16_t plen) {
    uint32_t seen = 0;
    uint8_t  slot, i;

    if (frame_buf[33] != ADV_TYPE_CHAT) return;   /* repeater, room, sensor */
    if (plen >= 136) seen = read_le32(frame_buf + 132);

    if (mesh_num_contacts < MAX_FETCHED_CONTACTS) {
        slot = mesh_num_contacts++;
    } else {
        /* Full: replace the least recently heard, if this one is newer */
        slot = 0;
        for (i = 1; i < MAX_FETCHED_CONTACTS; ++i) {
            if (contact_seen[i] < contact_seen[slot]) slot = i;
        }
        if (seen <= contact_seen[slot]) return;
    }

    contact_seen[slot] = seen;
    memcpy(mesh_contacts[slot].prefix, frame_buf + 1, 6);
    ascii_to_petscii_str(mesh_contacts[slot].name,
                         frame_buf + 100, CONTACT_NAME_LEN);
}

uint8_t mesh_get_contacts(void) {
    uint16_t plen;
    uint16_t last_rx;
    uint8_t  code;

    mesh_num_contacts = 0;
    adhoc_next = 0;

    /* Send GET_CONTACTS (no lastmod parameter) */
    tx_buf[0] = CMD_GET_CONTACTS;
    send_frame(tx_buf, 1);

    /* The radio streams CONTACTS_START, one CONTACT frame per contact
       (all of them, ~150 bytes each) and CONTACTS_END. Read the whole
       stream even once our table is full: anything left unread would be
       mistaken for the reply to a later command. */
    last_rx = serial_ticks();
    for (;;) {
        plen = next_frame();
        if (plen == 0) {
            if ((uint16_t)(serial_ticks() - last_rx) >= CONTACTS_TIMEOUT) {
                ++mesh_fail_count;
                break;
            }
            continue;
        }
        last_rx = serial_ticks();
        mesh_fail_count = 0;
        code = frame_buf[0];

        if (code == PKT_CONTACTS_END || code == PKT_ERR) break;
        if (code == PKT_CONTACTS_START) continue;
        if (code == PKT_CONTACT) {
            if (plen >= 132) store_contact(plen);
            continue;
        }
        dispatch_frame(plen);
    }

    return mesh_num_contacts;
}

uint8_t mesh_sync(void) {
    uint16_t plen;
    uint8_t  count = 0;

    msg_waiting = 0;

    while (count < MESH_SYNC_BATCH) {
        tx_buf[0] = CMD_SYNC_NEXT_MSG;
        plen = cmd_wait(tx_buf, 1, RESP_SYNC);
        if (plen == 0 || !handle_message_frame(plen)) {
            return count;   /* timeout, NO_MORE_MSGS or error */
        }
        ++count;
    }

    msg_waiting = 1;   /* batch full: come back for the rest */
    return count;
}

/* ---- Sending ---- */

/* Finish and send a text command whose first hdr_len bytes are already
   in tx_buf. Both text commands keep the timestamp at [3-6]. */
static uint8_t send_text(uint8_t hdr_len, const char *text, uint8_t max_len,
                         uint8_t *ack_out, uint16_t *timeout_out) {
    uint16_t plen;
    uint16_t text_len;
    uint32_t ms;
    uint8_t  i;

    tick_time();
    tx_buf[3] = (uint8_t)(now_secs);
    tx_buf[4] = (uint8_t)(now_secs >> 8);
    tx_buf[5] = (uint8_t)(now_secs >> 16);
    tx_buf[6] = (uint8_t)(now_secs >> 24);

    text_len = (uint16_t)strlen(text);
    if (text_len > max_len) text_len = max_len;
    for (i = 0; i < text_len; ++i) {
        tx_buf[hdr_len + i] = petscii_to_ascii((uint8_t)text[i]);
    }

    plen = cmd_wait(tx_buf, hdr_len + text_len, RESP_SENT);
    if (plen == 0 || frame_buf[0] == PKT_ERR) return MESH_SEND_FAIL;

    /* MSG_SENT: [0]=0x06 [1]=flood flag [2-5]=expected_ack [6-9]=timeout ms */
    if (frame_buf[0] == PKT_MSG_SENT && plen >= 10 && ack_out &&
        read_le32(frame_buf + 2) != 0) {
        memcpy(ack_out, frame_buf + 2, 4);
        ms = read_le32(frame_buf + 6);
        if (ms > 600000UL) ms = 600000UL;   /* keep within 16-bit ticks */
        *timeout_out = (uint16_t)(ms * SERIAL_TICKS_PER_SEC / 1000UL)
                       + ACK_SLACK_TICKS;
        return MESH_SEND_ACK;
    }
    return MESH_SEND_OK;
}

uint8_t mesh_max_channel_text(void) {
    /* The radio sends "<name>: <text>" in at most MSG_TEXT_LEN bytes */
    return (uint8_t)(MSG_TEXT_LEN - 2 - self_name_len);
}

uint8_t mesh_send(uint8_t channel_idx, const char *text) {
    /* SEND_CHANNEL_TXT_MSG:
       [0]    cmd (0x03)
       [1]    txt_type (0x00 = plain)
       [2]    channel_idx
       [3-6]  timestamp (LE32)
       [7+]   text (ASCII) */
    tx_buf[0] = CMD_SEND_CHAN_TXT_MSG;
    tx_buf[1] = 0x00;
    tx_buf[2] = channel_idx;
    return send_text(7, text, mesh_max_channel_text(), 0, 0);
}

uint8_t mesh_send_dm(uint8_t contact_idx, const char *text,
                     uint8_t *ack_out, uint16_t *timeout_out) {
    if (contact_idx >= mesh_num_contacts) return MESH_SEND_FAIL;

    /* SEND_TXT_MSG:
       [0]    cmd (0x02)
       [1]    txt_type (0x00 = plain)
       [2]    attempt (0x00)
       [3-6]  timestamp (LE32)
       [7-12] pubkey_prefix (6 bytes)
       [13+]  text (ASCII) */
    tx_buf[0] = CMD_SEND_TXT_MSG;
    tx_buf[1] = 0x00;
    tx_buf[2] = 0x00;
    memcpy(tx_buf + 7, mesh_contacts[contact_idx].prefix, 6);
    return send_text(13, text, MAX_DM_TEXT, ack_out, timeout_out);
}

/* ---- Main-loop servicing ---- */

uint8_t mesh_process_incoming(void) {
    uint16_t plen;
    uint8_t  result = 0;

    tick_time();

    /* One receive pass, then handle every complete frame it produced */
    plen = next_frame();
    while (plen > 0) {
        mesh_fail_count = 0;  /* Got data from device */
        dispatch_frame(plen);
        plen = extract_frame();
    }

    if (msg_waiting) result |= 0x01;
    if (ack_head != ack_tail) result |= 0x02;
    return result;
}

uint8_t mesh_next_ack(uint8_t *ack_out) {
    if (ack_tail == ack_head) return 0;  /* empty */
    memcpy(ack_out, ack_buf[ack_tail], 4);
    ack_tail = (ack_tail + 1) % MAX_ACK_BUF;
    return 1;
}
