#ifndef SCREEN_H
#define SCREEN_H

#include <stdint.h>
#include "meshcore.h"

/* Screen dimensions */
#define SCR_W       40
#define SCR_H       25
#define MSG_TOP      2
#define MSG_BOTTOM  22
#define MSG_LINES   21
#define INPUT_ROW   24
#define SEP_ROW2    23

/* Conversations: one per channel, then one per contact */
#define CONV_DM_BASE  MAX_CHANNELS   /* conversation for contact i = CONV_DM_BASE + i */
#define MAX_CONVS     (MAX_CHANNELS + MAX_CONTACTS)

/* Longest sender name shown in front of a message */
#define SENDER_MAX_LEN 32

/* Initialize screen: colors, charset, separators */
void screen_init(void);

/* Set the local device name for highlighting @-mentions */
void screen_set_my_name(const char *name);

/* Forget all messages in all conversations */
void screen_reset_log(void);

/* Forget the messages of one conversation */
void screen_clear_conv(uint8_t conv);

/* Set the currently displayed conversation (clears its unread mark
   and jumps to the newest messages). */
void screen_set_channel(uint8_t conv);

/* Update status bar (row 0). dm_mode: 0=show F1/F3 hint, 1=show F5/F7 hint.
   unread: number of other conversations with unread messages. */
void screen_status(const char *companion, const char *channel,
                   uint8_t dm_mode, uint8_t unread);

/* Add a message to a conversation with explicit colors. If sender is
   empty, a leading "name: " in the text is used as the sender.
   Returns an id for screen_set_name_color(). The screen is updated on
   the next screen_refresh(). */
uint8_t screen_add_message_ch(uint8_t conv, const char *sender, const char *text,
                              uint8_t name_color, uint8_t text_color);

/* Change the sender-name color of a previously added message
   (delivery state). Does nothing if the message has scrolled out
   of the log. */
void screen_set_name_color(uint8_t id, uint8_t name_color);

/* Show a system message on the current conversation (yellow).
   Drawn immediately. */
void screen_system_msg(const char *text);

/* Redraw the message area if anything changed since the last call */
void screen_refresh(void);

/* Scroll the message area by whole pages: positive = towards older
   messages, negative = towards newer. */
void screen_scroll(int8_t pages);

/* 1 if the conversation has messages that arrived while it was not shown */
uint8_t screen_unread(uint8_t conv);

/* Number of conversations with unread messages */
uint8_t screen_unread_count(void);

/* Draw input line. Long input scrolls horizontally so the end (where
   the cursor is) stays visible.
   mention: if non-NULL, shown as "@[mention] " prefix before "> " prompt */
void screen_input_draw(const char *buf, uint8_t len, const char *mention);

#endif
