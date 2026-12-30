#ifndef MESHCORE_H
#define MESHCORE_H

#include <stdint.h>

/* Frame markers (verified against meshcore_py tcp_cx.py) */
#define FRAME_TO_DEVICE   0x3C  /* TX: C64 -> companion */
#define FRAME_FROM_DEVICE 0x3E  /* RX: companion -> C64 */

/* Max frame payload (companion firmware MAX_FRAME_SIZE is 172) */
#define MAX_FRAME_SIZE  176

/* Command codes (sent by us) */
#define CMD_APP_START           0x01
#define CMD_SEND_TXT_MSG        0x02
#define CMD_SEND_CHAN_TXT_MSG   0x03
#define CMD_GET_CONTACTS        0x04
#define CMD_GET_DEVICE_TIME     0x05
#define CMD_SYNC_NEXT_MSG       0x0A
#define CMD_DEVICE_QUERY        0x16
#define CMD_GET_CHANNEL         0x1F

/* Packet types (received from device) */
#define PKT_OK                 0x00
#define PKT_ERR                0x01
#define PKT_CONTACTS_START     0x02
#define PKT_CONTACT            0x03
#define PKT_CONTACTS_END       0x04
#define PKT_SELF_INFO          0x05
#define PKT_MSG_SENT           0x06
#define PKT_CONTACT_MSG        0x07
#define PKT_CHANNEL_MSG        0x08
#define PKT_CURR_TIME          0x09
#define PKT_NO_MORE_MSGS       0x0A
#define PKT_DEVICE_INFO        0x0D
#define PKT_CONTACT_MSG_V3     0x10
#define PKT_CHANNEL_MSG_V3     0x11
#define PKT_CHANNEL_INFO       0x12

/* Push notifications (async, unsolicited) */
#define PUSH_ADVERT            0x80
#define PUSH_PATH_UPDATED      0x81
#define PUSH_ACK               0x82
#define PUSH_MSG_WAITING       0x83

/* Contact types (advert type byte) */
#define ADV_TYPE_CHAT          1

/* Limits */
#define MAX_CHANNELS          8
#define MAX_FETCHED_CONTACTS 32   /* chat contacts loaded from the radio */
#define MAX_ADHOC_CONTACTS    4   /* slots for DM senders not in that list */
#define MAX_CONTACTS         (MAX_FETCHED_CONTACTS + MAX_ADHOC_CONTACTS)
#define CONTACT_NAME_LEN     16
#define CHANNEL_NAME_LEN     32
#define MSG_TEXT_LEN        160   /* firmware MAX_TEXT_LEN */
#define MAX_DM_TEXT         150   /* longest DM text we send */

/* Channel info */
typedef struct {
    char name[CHANNEL_NAME_LEN + 1];
    uint8_t valid;
} channel_t;

/* Contact cache entry (compact: 6-byte prefix + short name) */
typedef struct {
    uint8_t prefix[6];
    char    name[CONTACT_NAME_LEN + 1];
} contact_t;

/* Parsed message */
typedef struct {
    char    sender[CONTACT_NAME_LEN + 1];  /* DMs only; channel text carries "name: " */
    char    text[MSG_TEXT_LEN + 1];
    uint8_t channel_idx;   /* channel messages */
    uint8_t contact_idx;   /* DMs: index into mesh_contacts[] */
    uint8_t new_contact;   /* DMs: contact_idx slot was just (re)assigned to this sender */
    uint8_t is_channel;    /* 1=channel msg, 0=DM */
} mesh_msg_t;

/* Implemented by the application: called for every received message,
   whenever it arrives (during a sync, or late while another command
   was waiting for its reply). The pointer is only valid for the call. */
void mesh_on_message(const mesh_msg_t *msg);

/* Connect to meshcore device via modem, do APP_START handshake and
   read the device clock. Fills companion_name (up to 19 chars + NUL).
   Returns 1 on success. */
uint8_t mesh_connect(const char *ip_port, char *companion_name);

/* Reconnect to device (hangup + re-dial + APP_START), keeping the
   channel and contact lists. Returns 1 on success. */
uint8_t mesh_reconnect(const char *ip_port, char *companion_name);

/* Query device info, populate mesh_num_channels. Returns max_channels. */
uint8_t mesh_query_device(void);

/* Fetch channel list (calls GET_CHANNEL for each index). */
uint8_t mesh_get_channels(void);

/* Fetch chat contacts into mesh_contacts[] (repeaters, rooms and sensors
   are skipped; if the radio has more than MAX_FETCHED_CONTACTS the most
   recently heard are kept). Returns count. */
uint8_t mesh_get_contacts(void);

/* Fetch queued messages from the radio, delivering each one through
   mesh_on_message(). Fetches at most MESH_SYNC_BATCH per call; a return
   value of MESH_SYNC_BATCH means there may be more. */
#define MESH_SYNC_BATCH 8
uint8_t mesh_sync(void);

/* Send results */
#define MESH_SEND_FAIL 0   /* no reply, or the radio refused it */
#define MESH_SEND_OK   1   /* accepted, no delivery ack to wait for */
#define MESH_SEND_ACK  2   /* accepted, ack_out/timeout_out are valid */

/* Send channel text message. Returns MESH_SEND_FAIL or MESH_SEND_OK. */
uint8_t mesh_send(uint8_t channel_idx, const char *text);

/* Send direct message to a contact. On MESH_SEND_ACK, ack_out holds the
   4-byte expected ack code and *timeout_out the radio's delivery
   estimate in ticks (SERIAL_TICKS_PER_SEC). */
uint8_t mesh_send_dm(uint8_t contact_idx, const char *text,
                     uint8_t *ack_out, uint16_t *timeout_out);

/* Longest channel message text the radio will send untruncated
   (it prefixes "name: " within the same 160-byte limit). */
uint8_t mesh_max_channel_text(void);

/* Process incoming serial data, handle push notifications.
   Call from main loop. Returns bitmask:
   bit 0 = radio has messages waiting (call mesh_sync)
   bit 1 = PUSH_ACK(s) buffered (retrieve with mesh_next_ack) */
uint8_t mesh_process_incoming(void);

/* Retrieve next buffered PUSH_ACK code. Returns 1 and copies 4-byte
   ack code to ack_out if available, 0 if no more acks. */
uint8_t mesh_next_ack(uint8_t *ack_out);

/* Number of consecutive commands that got no reply. */
extern uint8_t mesh_fail_count;

/* Threshold for considering connection lost */
#define MESH_FAIL_THRESHOLD 3

/* Global data */
extern channel_t  mesh_channels[MAX_CHANNELS];
extern uint8_t    mesh_num_channels;
extern contact_t  mesh_contacts[MAX_CONTACTS];
extern uint8_t    mesh_num_contacts;

#endif
