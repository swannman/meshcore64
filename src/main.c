#include <string.h>
#include <conio.h>
#include <c64.h>
#include "screen.h"
#include "serial.h"
#include "meshcore.h"
#include "input.h"
#include "config.h"
#include "charset.h"

/* Address offered on first launch (edit it on the setup screen) */
#define DEFAULT_HOST "192.168.2.145:5000"

/* Channel shown after connecting, if the radio has it */
#define DEFAULT_CHANNEL "#c64"

/* How often to ask the radio for messages even without a push */
#define POLL_INTERVAL (3u * SERIAL_TICKS_PER_SEC)

/* Colors */
#define COL_WHITE       1
#define COL_GREEN       5
#define COL_YELLOW      7
#define COL_LIGHT_RED  10
#define COL_LIGHT_BLUE 14
#define COL_LIGHT_GRAY 15

#define COL_PENDING   COL_YELLOW      /* sent to radio */
#define COL_CONFIRMED COL_GREEN       /* delivery confirmed */
#define COL_FAILED    COL_LIGHT_RED   /* not sent, or never confirmed */

static char host_buf[CONFIG_MAX_HOST];
static char companion_name[20];
static uint8_t current_ch;
static uint8_t current_contact;
static uint8_t dm_mode;        /* 0 = channel mode, 1 = DM mode */
static uint8_t shown_unread;   /* unread count currently in the status bar */
static uint8_t got_message;    /* a message arrived since the last beep */
static uint8_t link_down;      /* connection lost, reconnect in progress */

/* ---- @-mention cycling ---- */

#define MAX_MENTIONS 4

typedef struct {
    char names[MAX_MENTIONS][CONTACT_NAME_LEN + 1];
    uint8_t count;
} mention_list_t;

static mention_list_t ch_mentions[MAX_CHANNELS];
static uint8_t mention_sel;  /* 0 = no mention, 1..count */

/* Add a sender name to a channel's mention list */
static void mention_add(uint8_t ch, const char *name) {
    mention_list_t *ml;
    uint8_t i;
    if (!name || !*name || ch >= MAX_CHANNELS) return;
    if (strcmp(name, companion_name) == 0) return;
    ml = &ch_mentions[ch];
    for (i = 0; i < ml->count; ++i) {
        if (strcmp(ml->names[i], name) == 0) return;
    }
    if (ml->count < MAX_MENTIONS) {
        strcpy(ml->names[ml->count], name);
        ++ml->count;
    }
}

/* ---- Conversation selection ---- */

static uint8_t current_conv(void) {
    return dm_mode ? CONV_DM_BASE + current_contact : current_ch;
}

static const char *current_channel_name(void) {
    if (current_ch < mesh_num_channels && mesh_channels[current_ch].valid) {
        return mesh_channels[current_ch].name;
    }
    return "---";
}

static void update_status(void) {
    shown_unread = screen_unread_count();
    if (dm_mode) {
        screen_status(companion_name,
                      mesh_contacts[current_contact].name, 1, shown_unread);
    } else {
        screen_status(companion_name, current_channel_name(), 0, shown_unread);
    }
}

/* Tell the input line how much may be typed here. Channel messages
   share the radio's text limit with our name and any @-mention. */
static void update_input_limit(void) {
    uint8_t limit;
    const char *m = input_mention();

    if (dm_mode) {
        limit = MAX_DM_TEXT;
    } else {
        limit = mesh_max_channel_text();
        if (m) limit -= (uint8_t)strlen(m) + 4;   /* "@[" + name + "] " */
    }
    input_set_limit(limit);
}

static void set_mention(const char *name) {
    input_set_mention(name);
    update_input_limit();
}

static void mention_cycle(int8_t dir) {
    mention_list_t *ml = &ch_mentions[current_ch];
    uint8_t total = ml->count + 1;  /* +1 for "no mention" */
    mention_sel = (mention_sel + total + dir) % total;
    set_mention(mention_sel ? ml->names[mention_sel - 1] : 0);
}

/* Display the conversation selected by dm_mode/current_ch/current_contact */
static void show_conversation(void) {
    mention_sel = 0;
    set_mention(0);
    screen_set_channel(current_conv());
    update_status();
}

/* Step to the next (dir = 1) or previous (dir = -1) valid channel */
static void step_channel(int8_t dir) {
    uint8_t i, idx;

    dm_mode = 0;
    if (mesh_num_channels == 0) return;
    idx = current_ch;
    for (i = 0; i < mesh_num_channels; ++i) {
        idx = (idx + mesh_num_channels + dir) % mesh_num_channels;
        if (mesh_channels[idx].valid) {
            current_ch = idx;
            return;
        }
    }
}

/* Step to the next or previous contact and switch to DM mode */
static void step_contact(int8_t dir) {
    if (mesh_num_contacts == 0) return;
    current_contact = (current_contact + mesh_num_contacts + dir)
                      % mesh_num_contacts;
    dm_mode = 1;
}

/* Apply a navigation action. Returns 1 if it was one. */
static uint8_t navigate(uint8_t action) {
    switch (action) {
        case INPUT_NEXT_CH:      step_channel(1);  break;
        case INPUT_PREV_CH:      step_channel(-1); break;
        case INPUT_NEXT_CONTACT: step_contact(1);  break;
        case INPUT_PREV_CONTACT: step_contact(-1); break;
        default: return 0;
    }
    return 1;
}

/* Jump to the next conversation with unread messages, if any */
static void next_unread(void) {
    uint8_t i, conv;

    for (i = 1; i < MAX_CONVS; ++i) {
        conv = (current_conv() + i) % MAX_CONVS;
        if (!screen_unread(conv)) continue;
        if (conv < CONV_DM_BASE) {
            current_ch = conv;
            dm_mode = 0;
        } else {
            current_contact = conv - CONV_DM_BASE;
            dm_mode = 1;
        }
        show_conversation();
        return;
    }
}

static uint8_t find_channel(const char *name) {
    uint8_t i;
    uint8_t first_valid = 0xFF;

    for (i = 0; i < mesh_num_channels; ++i) {
        if (!mesh_channels[i].valid) continue;
        if (strcmp(mesh_channels[i].name, name) == 0) return i;
        if (first_valid == 0xFF) first_valid = i;
    }
    return first_valid != 0xFF ? first_valid : 0;
}

/* ---- Incoming messages ---- */

/* Called by the protocol layer for every received message */
void mesh_on_message(const mesh_msg_t *msg) {
    const char *colon;
    char sname[CONTACT_NAME_LEN + 1];
    uint8_t slen;
    uint8_t conv;

    if (msg->is_channel) {
        if (msg->channel_idx >= MAX_CHANNELS) return;
        conv = msg->channel_idx;

        /* Track sender for @-mention cycling.
           Channel msgs have sender embedded as "name: text". */
        colon = strchr(msg->text, ':');
        if (colon && (colon - msg->text) <= CONTACT_NAME_LEN) {
            slen = (uint8_t)(colon - msg->text);
            memcpy(sname, msg->text, slen);
            sname[slen] = '\0';
            mention_add(conv, sname);
        }
    } else {
        conv = CONV_DM_BASE + msg->contact_idx;
        if (msg->new_contact) {
            /* The slot may have belonged to someone else before */
            screen_clear_conv(conv);
        }
    }

    screen_add_message_ch(conv, msg->sender, msg->text,
                          COL_LIGHT_BLUE, COL_LIGHT_GRAY);
    got_message = 1;
}

/* Short "ding" on SID voice 1. The envelope decays to silence by
   itself, so nothing has to switch it off later. */
static void beep(void) {
    SID.v1.ctrl = 0x10;        /* gate off: restart the envelope */
    SID.v1.freq = 0x2E00;
    SID.v1.ad   = 0x07;        /* instant attack, ~240ms decay */
    SID.v1.sr   = 0x00;
    SID.amp     = 0x0F;
    SID.v1.ctrl = 0x11;        /* triangle, gate on */
}

/* ---- Pending (unconfirmed) direct messages ---- */

#define MAX_PENDING 8

#define PENDING_FREE     0
#define PENDING_WAITING  1
#define PENDING_EXPIRED  2   /* shown as failed, but a late ack still counts */

typedef struct {
    uint8_t  state;
    uint8_t  msg_id;        /* from screen_add_message_ch */
    uint8_t  ack_code[4];
    uint16_t sent_at;
    uint16_t timeout;
} pending_msg_t;

static pending_msg_t pending[MAX_PENDING];
static uint8_t pending_idx;

static void pending_add(uint8_t msg_id, const uint8_t *ack_code,
                        uint16_t timeout) {
    pending_msg_t *p = &pending[pending_idx];
    p->state = PENDING_WAITING;
    p->msg_id = msg_id;
    memcpy(p->ack_code, ack_code, 4);
    p->sent_at = serial_ticks();
    p->timeout = timeout;
    pending_idx = (pending_idx + 1) % MAX_PENDING;
}

static void pending_confirm_ack(const uint8_t *ack_code) {
    uint8_t i;
    for (i = 0; i < MAX_PENDING; ++i) {
        if (pending[i].state != PENDING_FREE &&
            memcmp(pending[i].ack_code, ack_code, 4) == 0) {
            screen_set_name_color(pending[i].msg_id, COL_CONFIRMED);
            pending[i].state = PENDING_FREE;
            return;
        }
    }
}

/* Mark messages whose delivery estimate has passed without an ack */
static void pending_check_timeouts(void) {
    uint8_t i;
    uint16_t now = serial_ticks();
    for (i = 0; i < MAX_PENDING; ++i) {
        if (pending[i].state == PENDING_WAITING &&
            (uint16_t)(now - pending[i].sent_at) >= pending[i].timeout) {
            screen_set_name_color(pending[i].msg_id, COL_FAILED);
            pending[i].state = PENDING_EXPIRED;
        }
    }
}

/* ---- Sending ---- */

static void submit(void) {
    static char send_buf[MSG_TEXT_LEN + 1];
    const char *text = input_buf();
    const char *m = input_mention();
    uint8_t ack_code[4];
    uint16_t timeout;
    uint8_t result, id;

    if (!*text) return;

    if (dm_mode) {
        result = mesh_send_dm(current_contact, text, ack_code, &timeout);
    } else {
        if (m) {
            /* Prepend @[name] */
            strcpy(send_buf, "@[");
            strcat(send_buf, m);     /* at most CONTACT_NAME_LEN */
            strcat(send_buf, "] ");
            strncat(send_buf, text, MSG_TEXT_LEN - strlen(send_buf));
            text = send_buf;
        }
        result = mesh_send(current_ch, text);
    }

    screen_set_channel(current_conv());   /* jump back to the newest messages */
    id = screen_add_message_ch(current_conv(), "Me", text,
                               result == MESH_SEND_FAIL ? COL_FAILED : COL_PENDING,
                               COL_WHITE);
    if (result == MESH_SEND_ACK) {
        pending_add(id, ack_code, timeout);
    }

    input_clear();
    mention_sel = 0;
    update_input_limit();
}

/* ---- Setup screen ---- */

/* Draw the setup screen UI.
   Returns: 0 = RETURN (confirmed), or INPUT_NEXT_CH/INPUT_PREV_CH/
   INPUT_NEXT_CONTACT/INPUT_PREV_CONTACT if user pressed a nav key. */
static uint8_t show_setup_screen(char *buf, uint8_t allow_cancel) {
    uint8_t pos;
    uint8_t c;

    clrscr();
    screen_status("MeshCore64", "Setup", 0, 0);
    memset((uint8_t *)0x0400 + 33, 0xA0, 7);   /* no nav hint on this screen */

    gotoxy(0, 3);
    textcolor(COL_LIGHT_GRAY);
    cputs("Companion address:");

    /* Hint text */
    gotoxy(0, 6);
    textcolor(COL_YELLOW);
    if (allow_cancel) {
        cputs("RETURN to reconnect");
        gotoxy(0, 8);
        textcolor(COL_LIGHT_GRAY);
        cputs("F1/F3 channels  F5/F7 contacts");
    } else {
        cputs("RETURN to connect");
    }

    pos = (uint8_t)strlen(buf);

    while (1) {
        /* Input line at row 4 */
        gotoxy(0, 4);
        textcolor(COL_YELLOW);
        cputs("> ");
        textcolor(COL_WHITE);
        cputs(buf);
        revers(1);
        cputc(' ');     /* cursor */
        revers(0);
        cputc(' ');     /* erase the old cursor after a DEL */

        c = (uint8_t)cgetc();

        if (c == KEY_RETURN) {
            return 0;
        }

        if (c == KEY_DEL) {
            if (pos > 0) buf[--pos] = '\0';
            continue;
        }

        /* Nav keys — cancel if allowed */
        if (allow_cancel) {
            if (c == KEY_F1) return INPUT_NEXT_CH;
            if (c == KEY_F3) return INPUT_PREV_CH;
            if (c == KEY_F5) return INPUT_NEXT_CONTACT;
            if (c == KEY_F7) return INPUT_PREV_CONTACT;
        }

        /* Printable characters (digits, letters, punct for IP:port) */
        if (pos < CONFIG_MAX_HOST - 1 &&
            c >= 0x20 && c <= 0x5A) {
            buf[pos] = (char)c;
            ++pos;
            buf[pos] = '\0';
        }
    }
}

/* Ask for the companion address and save it if it changed */
static uint8_t edit_host(uint8_t allow_cancel) {
    static char old_host[CONFIG_MAX_HOST];
    uint8_t result;

    strcpy(old_host, host_buf);
    result = show_setup_screen(host_buf, allow_cancel);

    if (result != 0) {
        strcpy(host_buf, old_host);   /* cancelled: drop the edits */
    } else if (strcmp(old_host, host_buf) != 0) {
        /* Disk I/O and serial NMIs don't mix: stop receiving first */
        serial_stop_nmi();
        config_save(host_buf);
    }
    return result;
}

/* ---- Connect sequence ---- */

static uint8_t do_connect(void) {
    screen_init();
    screen_reset_log();
    screen_set_channel(0);
    screen_status("MeshCore64", "Connecting...", 0, 0);
    screen_system_msg("Initializing serial...");

    if (!serial_init()) {
        screen_system_msg("SERIAL INIT FAILED!");
        screen_system_msg("SwiftLink not found at $DE00");
        return 0;
    }

    screen_system_msg("Dialing companion...");
    screen_system_msg(host_buf);

    if (!mesh_connect(host_buf, companion_name)) {
        screen_system_msg("CONNECTION FAILED!");
        screen_system_msg("Check the address and modem.");
        screen_system_msg("Press any key.");
        return 0;
    }

    screen_system_msg("Connected! Querying device...");
    mesh_query_device();
    mesh_get_channels();

    screen_system_msg("Fetching contacts...");
    mesh_get_contacts();

    screen_set_my_name(companion_name);

    current_ch = find_channel(DEFAULT_CHANNEL);
    current_contact = 0;
    dm_mode = 0;
    link_down = 0;
    pending_idx = 0;
    memset(pending, 0, sizeof(pending));
    memset(ch_mentions, 0, sizeof(ch_mentions));

    screen_reset_log();
    input_init();
    show_conversation();
    screen_refresh();

    /* Fetch whatever queued up while we were away (no beep for these) */
    while (mesh_sync() == MESH_SYNC_BATCH) {
        screen_refresh();
    }
    got_message = 0;
    update_status();
    screen_refresh();

    return 1;
}

/* Connect, going back to the setup screen after each failure */
static void connect_until_ok(void) {
    while (!do_connect()) {
        cgetc();
        edit_host(0);
    }
}

/* ---- Main ---- */

int main(void) {
    uint16_t last_poll;
    uint8_t action;
    uint8_t ack_code[4];

    screen_init();

    /* Load config or show first-launch setup */
    if (!config_load(host_buf)) {
        strcpy(host_buf, DEFAULT_HOST);
        show_setup_screen(host_buf, 0);  /* first launch, no cancel */
        config_save(host_buf);
    }

    connect_until_ok();
    last_poll = serial_ticks();

    /* ---- Main loop ---- */
    while (1) {
        /* Handle whatever the radio sent; fetch messages when it says
           there are some, and every few seconds regardless */
        if ((mesh_process_incoming() & 0x01) ||
            (uint16_t)(serial_ticks() - last_poll) >= POLL_INTERVAL) {
            mesh_sync();
            last_poll = serial_ticks();
        }

        /* Delivery confirmations (collected by any protocol call) */
        while (mesh_next_ack(ack_code)) {
            pending_confirm_ack(ack_code);
        }
        pending_check_timeouts();

        /* Handle keyboard */
        action = input_poll();

        switch (action) {
            case INPUT_SUBMIT:
                submit();
                break;

            case INPUT_UP:
                if (!dm_mode) mention_cycle(-1);
                break;

            case INPUT_DOWN:
                if (!dm_mode) mention_cycle(1);
                break;

            case INPUT_PAGE_UP:
                screen_scroll(1);
                break;

            case INPUT_PAGE_DOWN:
                screen_scroll(-1);
                break;

            case INPUT_NEXT_UNREAD:
                next_unread();
                break;

            case INPUT_SETTINGS:
                action = edit_host(1);
                if (action == 0) {
                    /* Confirmed — disconnect and connect again */
                    serial_hangup();
                    connect_until_ok();
                } else {
                    /* Cancelled with a nav key — put the chat screen back.
                       The message log is untouched by the setup screen. */
                    screen_init();
                    navigate(action);
                    show_conversation();
                    input_redraw();
                }
                last_poll = serial_ticks();
                break;

            default:
                if (navigate(action)) show_conversation();
                break;
        }

        if (got_message) {
            got_message = 0;
            beep();
        }
        if (screen_unread_count() != shown_unread) {
            update_status();
        }
        screen_refresh();

        /* Detect connection loss and auto-reconnect */
        if (mesh_fail_count >= MESH_FAIL_THRESHOLD) {
            if (!link_down) {
                link_down = 1;
                screen_system_msg("Connection lost. Reconnecting...");
            }
            if (mesh_reconnect(host_buf, companion_name)) {
                link_down = 0;
                screen_system_msg("Reconnected!");
                update_status();
                mesh_sync();
            }
            last_poll = serial_ticks();
        }
    }

    return 0;
}
