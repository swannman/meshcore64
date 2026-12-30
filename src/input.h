#ifndef INPUT_H
#define INPUT_H

#include <stdint.h>

/* Input actions */
#define INPUT_NONE      0
#define INPUT_SUBMIT    1
#define INPUT_NEXT_CH   2
#define INPUT_PREV_CH   3
#define INPUT_NEXT_CONTACT 4
#define INPUT_PREV_CONTACT 5
#define INPUT_SETTINGS     6
#define INPUT_UP           7
#define INPUT_DOWN         8
#define INPUT_PAGE_UP      9
#define INPUT_PAGE_DOWN   10
#define INPUT_NEXT_UNREAD 11

/* PETSCII key codes */
#define KEY_RETURN  0x0D
#define KEY_DEL     0x14
#define KEY_F1      0x85
#define KEY_F3      0x86
#define KEY_F5      0x87
#define KEY_F7      0x88
#define KEY_F2      0x89
#define KEY_F4      0x8A
#define KEY_F6      0x8B
#define KEY_F8      0x8C
#define KEY_UP      0x91
#define KEY_DOWN    0x11

/* Size of the input buffer. The line scrolls horizontally, so this is
   not tied to the screen width; input_set_limit() sets the usable part. */
#define INPUT_MAX_LEN   150

/* Initialize input system */
void input_init(void);

/* Non-blocking poll. Returns action code. */
uint8_t input_poll(void);

/* Get current input buffer */
const char *input_buf(void);

/* Clear input buffer and mention */
void input_clear(void);

/* Redraw the input line (after something else drew over it) */
void input_redraw(void);

/* Set how many characters may be typed (at most INPUT_MAX_LEN) */
void input_set_limit(uint8_t limit);

/* Set @-mention prefix displayed before the prompt.
   Pass NULL to clear. Redraws the input line. */
void input_set_mention(const char *name);

/* Get current mention (NULL if none) */
const char *input_mention(void);

#endif
