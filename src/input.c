#include <conio.h>
#include <string.h>
#include "input.h"
#include "screen.h"

static char buf[INPUT_MAX_LEN + 1];
static uint8_t pos;  /* cursor / length */
static uint8_t limit = INPUT_MAX_LEN;
static const char *mention;  /* current @-mention name, or NULL */

void input_redraw(void) {
    screen_input_draw(buf, pos, mention);
}

void input_init(void) {
    buf[0] = '\0';
    pos = 0;
    mention = 0;
    input_redraw();
}

uint8_t input_poll(void) {
    uint8_t c;

    if (!kbhit()) return INPUT_NONE;

    c = (uint8_t)cgetc();

    switch (c) {
        case KEY_RETURN: return INPUT_SUBMIT;
        case KEY_F1:     return INPUT_NEXT_CH;
        case KEY_F3:     return INPUT_PREV_CH;
        case KEY_F2:     return INPUT_SETTINGS;
        case KEY_F5:     return INPUT_NEXT_CONTACT;
        case KEY_F7:     return INPUT_PREV_CONTACT;
        case KEY_F4:     return INPUT_PAGE_UP;
        case KEY_F6:     return INPUT_PAGE_DOWN;
        case KEY_F8:     return INPUT_NEXT_UNREAD;
        case KEY_UP:     return INPUT_UP;
        case KEY_DOWN:   return INPUT_DOWN;

        case KEY_DEL:
            if (pos > 0) {
                --pos;
                buf[pos] = '\0';
                input_redraw();
            }
            return INPUT_NONE;

        default:
            /* Store printable PETSCII characters directly.
               Unshifted letters: $41-$5A, shifted: $C1-$DA,
               space/punct/digits: $20-$3F, brackets: $5B/$5D */
            if (pos < limit &&
                ((c >= 0x20 && c <= 0x5B) || c == 0x5D ||
                 (c >= 0xC1 && c <= 0xDA))) {
                buf[pos] = (char)c;
                ++pos;
                buf[pos] = '\0';
                input_redraw();
            }
            return INPUT_NONE;
    }
}

const char *input_buf(void) {
    return buf;
}

void input_clear(void) {
    buf[0] = '\0';
    pos = 0;
    mention = 0;
    input_redraw();
}

void input_set_limit(uint8_t new_limit) {
    limit = new_limit < INPUT_MAX_LEN ? new_limit : INPUT_MAX_LEN;
}

void input_set_mention(const char *name) {
    mention = name;
    input_redraw();
}

const char *input_mention(void) {
    return mention;
}
