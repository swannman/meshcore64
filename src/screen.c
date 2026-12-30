#include <conio.h>
#include <string.h>
#include <c64.h>
#include "screen.h"
#include "charset.h"

/* None of this is re-entrant, so let cc65 keep locals in static storage:
   noticeably faster on a 6502 and it keeps the C stack small. */
#pragma static-locals(on)

/* Screen RAM base address (COLOR_RAM already in c64.h) */
#define SCREEN_RAM  ((uint8_t *)0x0400)

/* Colors */
#define COL_BORDER    0   /* black */
#define COL_BG        0   /* black */
#define COL_TEXT     14   /* light blue */
#define COL_SENDER   1   /* white */
#define COL_SYSTEM   7   /* yellow */
#define COL_PROMPT    7   /* yellow - input prompt */
#define COL_FRAME     6   /* dark blue - status bar and separator */

/* Screen codes used when scanning stored text */
#define SC_SPACE   0x20
#define SC_AT      0x00   /* @ */
#define SC_LBRACK  0x1B   /* [ */
#define SC_RBRACK  0x1D   /* ] */
#define SC_COLON   0x3A
#define SC_HLINE   0x40

/*
 * Message log
 *
 * Every conversation shares one log of variable-length records, oldest
 * first.  The screen is drawn from it on demand, which is what makes
 * scrollback and re-wrapping possible and costs far less memory than a
 * rendered screen per conversation.
 *
 *   [0] record length (header + sender + text)
 *   [1] conversation
 *   [2] colors: name color << 4 | text color
 *   [3] message id (never 0)
 *   [4] number of screen lines the message wraps to
 *   [5] sender length (0 = none, e.g. system messages)
 *   [6..] sender, then text, both as screen codes
 *
 * When the log fills up, the oldest quarter is dropped.
 */
#define LOG_SIZE   20480u
#define REC_HDR    6
#define REC_LEN    0
#define REC_CONV   1
#define REC_COLORS 2
#define REC_ID     3
#define REC_LINES  4
#define REC_SLEN   5

static uint8_t  log_buf[LOG_SIZE];
static uint16_t log_used;
static uint8_t  next_id;

static uint8_t  unread[MAX_CONVS];
static uint8_t  cur_conv;
static uint16_t scroll_off;   /* lines scrolled back from the newest */
static uint8_t  dirty;        /* message area needs redrawing */

/* Local device name (screen codes) for @-mention highlighting */
static uint8_t my_name[20];
static uint8_t my_name_len;

/* Row the renderer draws next */
static uint8_t draw_row;

void screen_set_my_name(const char *name) {
    uint8_t i = 0;
    while (name[i] && i < sizeof(my_name)) {
        my_name[i] = petscii_to_screen((uint8_t)name[i]);
        ++i;
    }
    my_name_len = i;
}

static void put_str(uint8_t row, uint8_t col, const char *s, uint8_t color) {
    uint8_t *sp = SCREEN_RAM + (uint16_t)row * SCR_W + col;
    uint8_t *cp = COLOR_RAM + (uint16_t)row * SCR_W + col;
    while (*s && col < SCR_W) {
        *sp++ = petscii_to_screen((uint8_t)*s++);
        *cp++ = color;
        ++col;
    }
}

static void draw_separator(void) {
    memset(SCREEN_RAM + (uint16_t)SEP_ROW2 * SCR_W, SC_HLINE, SCR_W);
    memset(COLOR_RAM + (uint16_t)SEP_ROW2 * SCR_W, COL_FRAME, SCR_W);
    if (scroll_off > 0) {
        put_str(SEP_ROW2, 25, " F6: newer ", COL_SYSTEM);
    }
}

void screen_init(void) {
    /* Switch to lowercase charset */
    *(uint8_t *)0xD018 = 0x17;

    bordercolor(COL_BORDER);
    bgcolor(COL_BG);
    textcolor(COL_TEXT);
    clrscr();

    draw_separator();
    dirty = 1;
}

void screen_reset_log(void) {
    log_used = 0;
    scroll_off = 0;
    memset(unread, 0, sizeof(unread));
    dirty = 1;
}

void screen_clear_conv(uint8_t conv) {
    uint16_t src = 0, dst = 0;
    uint8_t  len;

    while (src < log_used) {
        len = log_buf[src + REC_LEN];
        if (log_buf[src + REC_CONV] != conv) {
            if (dst != src) memmove(log_buf + dst, log_buf + src, len);
            dst += len;
        }
        src += len;
    }
    log_used = dst;
    if (conv < MAX_CONVS) unread[conv] = 0;
    if (conv == cur_conv) dirty = 1;
}

void screen_set_channel(uint8_t conv) {
    if (conv >= MAX_CONVS) return;
    cur_conv = conv;
    unread[conv] = 0;
    scroll_off = 0;
    dirty = 1;
}

void screen_status(const char *companion, const char *channel,
                   uint8_t dm_mode, uint8_t unread_count) {
    uint8_t i;
    uint8_t *sp = SCREEN_RAM;
    uint8_t *cp = COLOR_RAM;
    const char *src;
    uint8_t col;
    uint8_t name_end = unread_count ? SCR_W - 12 : SCR_W - 8;

    /* Fill row 0 with dark blue (reverse video = dark blue background) */
    memset(sp, SC_SPACE, SCR_W);
    memset(cp, COL_FRAME, SCR_W);

    /* Write companion name */
    col = 1;
    src = companion;
    while (*src && col < 20) {
        sp[col] = petscii_to_screen((uint8_t)*src);
        ++src;
        ++col;
    }

    /* Separator */
    ++col;

    /* Write channel name */
    src = channel;
    while (*src && col < name_end) {
        sp[col] = petscii_to_screen((uint8_t)*src);
        ++src;
        ++col;
    }

    /* Unread marker "*N" in yellow, left of the nav hint */
    if (unread_count) {
        col = SCR_W - 11;
        sp[col] = 0x2A;  /* * */
        cp[col] = COL_SYSTEM;
        ++col;
        if (unread_count >= 10) {
            sp[col] = 0x30 + unread_count / 10;
            cp[col] = COL_SYSTEM;
            ++col;
        }
        sp[col] = 0x30 + unread_count % 10;
        cp[col] = COL_SYSTEM;
    }

    /* Nav hint right-aligned: "<F1 F3>" or "<F5 F7>" */
    {
        static const uint8_t hint_ch[] = {
            0x3c, 0x46, 0x31,       /* <F1 */
            0x20,                    /* space */
            0x46, 0x33, 0x3e        /* F3> */
        };
        static const uint8_t hint_dm[] = {
            0x3c, 0x46, 0x35,       /* <F5 */
            0x20,                    /* space */
            0x46, 0x37, 0x3e        /* F7> */
        };
        memcpy(sp + SCR_W - 7, dm_mode ? hint_dm : hint_ch, 7);
    }

    /* Set reverse video by OR'ing $80 into screen codes */
    for (i = 0; i < SCR_W; ++i) {
        sp[i] |= 0x80;
    }
}

/* ---- Message log ---- */

/* Number of screen lines a message wraps to. The first line is shorter
   by the "sender: " prefix. Must match draw_record(). */
static uint8_t count_lines(uint8_t slen, const uint8_t *text, uint8_t tlen) {
    uint8_t lines = 0;
    uint8_t avail = slen ? SCR_W - slen - 2 : SCR_W;
    uint8_t n;

    do {
        n = wrap_len(text, tlen, avail);
        text += n;
        tlen -= n;
        if (tlen && *text == SC_SPACE) {   /* the space we wrapped at */
            ++text;
            --tlen;
        }
        ++lines;
        avail = SCR_W;
    } while (tlen);

    return lines;
}

/* Make room for a record of `need` bytes by dropping the oldest records
   (at least a quarter of the log, so this runs rarely). */
static void log_make_room(uint8_t need) {
    uint16_t off = 0;

    if (log_used + need <= LOG_SIZE) return;

    while (off < log_used &&
           (off < LOG_SIZE / 4 || log_used - off + need > LOG_SIZE)) {
        off += log_buf[off + REC_LEN];
    }
    log_used -= off;
    memmove(log_buf, log_buf + off, log_used);
    dirty = 1;
}

/* Append a record. sender/text are PETSCII and need not be terminated. */
static uint8_t log_append(uint8_t conv, const char *sender, uint8_t slen,
                          const char *text, uint8_t tlen,
                          uint8_t name_color, uint8_t text_color) {
    uint8_t *rec;
    uint8_t  i;
    uint8_t  len = REC_HDR + slen + tlen;

    log_make_room(len);
    rec = log_buf + log_used;

    if (++next_id == 0) next_id = 1;

    rec[REC_LEN]    = len;
    rec[REC_CONV]   = conv;
    rec[REC_COLORS] = (uint8_t)(name_color << 4) | text_color;
    rec[REC_ID]     = next_id;
    rec[REC_SLEN]   = slen;
    for (i = 0; i < slen; ++i) {
        rec[REC_HDR + i] = petscii_to_screen((uint8_t)sender[i]);
    }
    for (i = 0; i < tlen; ++i) {
        rec[REC_HDR + slen + i] = petscii_to_screen((uint8_t)text[i]);
    }
    rec[REC_LINES] = count_lines(slen, rec + REC_HDR + slen, tlen);

    log_used += len;

    if (conv == cur_conv) {
        /* When reading older messages, keep the view where it is */
        if (scroll_off > 0) scroll_off += rec[REC_LINES];
        dirty = 1;
    } else {
        unread[conv] = 1;
    }
    return next_id;
}

uint8_t screen_add_message_ch(uint8_t conv, const char *sender, const char *text,
                              uint8_t name_color, uint8_t text_color) {
    uint8_t slen = 0;
    uint8_t tlen;
    const char *colon;

    if (conv >= MAX_CONVS) return 0;
    if (!text) text = "";

    if (sender && *sender) {
        slen = (uint8_t)strlen(sender);
        if (slen > SENDER_MAX_LEN) slen = SENDER_MAX_LEN;
    } else {
        /* Channel messages carry the sender as "name: text" */
        colon = strchr(text, ':');
        if (colon && colon != text && colon - text <= SENDER_MAX_LEN) {
            sender = text;
            slen = (uint8_t)(colon - text);
            text = colon + 1;
            if (*text == ' ') ++text;  /* skip space after colon */
        }
    }

    tlen = (uint8_t)strlen(text);
    if (tlen > MSG_TEXT_LEN) tlen = MSG_TEXT_LEN;

    return log_append(conv, sender, slen, text, tlen, name_color, text_color);
}

void screen_set_name_color(uint8_t id, uint8_t name_color) {
    uint16_t off = 0;
    uint8_t *found = 0;

    if (id == 0) return;

    /* Ids repeat after 255 messages: the newest match is the right one */
    while (off < log_used) {
        if (log_buf[off + REC_ID] == id) found = log_buf + off;
        off += log_buf[off + REC_LEN];
    }
    if (!found) return;

    found[REC_COLORS] = (uint8_t)(name_color << 4) | (found[REC_COLORS] & 0x0F);
    if (found[REC_CONV] == cur_conv) dirty = 1;
}

void screen_system_msg(const char *text) {
    uint8_t tlen = (uint8_t)strlen(text);
    log_append(cur_conv, 0, 0, text, tlen, COL_SYSTEM, COL_SYSTEM);
    screen_refresh();
}

/* ---- Rendering ---- */

/* Draw one message at draw_row, skipping its first `skip` lines, and
   advance draw_row. Stops at the bottom of the message area.
   @[...] mentions are highlighted: yellow if it is us, light blue
   otherwise; the highlight carries across wrapped lines. */
static void draw_record(const uint8_t *rec, uint8_t skip) {
    uint8_t ncol = rec[REC_COLORS] >> 4;
    uint8_t tcol = rec[REC_COLORS] & 0x0F;
    uint8_t slen = rec[REC_SLEN];
    const uint8_t *p = rec + REC_HDR + slen;
    uint8_t rem = rec[REC_LEN] - REC_HDR - slen;
    uint8_t first = 1;
    uint8_t in_mention = 0;
    uint8_t mention_color = COL_TEXT;
    uint8_t col, n, i, c, draw;
    uint8_t *sp, *cp;

    do {
        if (draw_row > MSG_BOTTOM) return;

        draw = (skip == 0);
        sp = SCREEN_RAM + (uint16_t)draw_row * SCR_W;
        cp = COLOR_RAM + (uint16_t)draw_row * SCR_W;
        col = 0;

        if (first && slen) {
            if (draw) {
                memcpy(sp, rec + REC_HDR, slen);
                memset(cp, ncol, slen + 1);
                sp[slen] = SC_COLON;
                sp[slen + 1] = SC_SPACE;
                cp[slen + 1] = tcol;
            }
            col = slen + 2;
        }

        n = wrap_len(p, rem, SCR_W - col);
        for (i = 0; i < n; ++i) {
            c = p[i];
            if (!in_mention && c == SC_AT && rem - i >= 2 &&
                p[i + 1] == SC_LBRACK) {
                in_mention = 1;
                if (my_name_len > 0 && rem - i >= my_name_len + 3 &&
                    memcmp(p + i + 2, my_name, my_name_len) == 0 &&
                    p[i + 2 + my_name_len] == SC_RBRACK) {
                    mention_color = COL_SYSTEM;  /* yellow: that's us */
                } else {
                    mention_color = COL_TEXT;    /* light blue */
                }
            }
            if (draw) {
                sp[col] = c;
                cp[col] = in_mention ? mention_color : tcol;
            }
            if (in_mention && c == SC_RBRACK) in_mention = 0;
            ++col;
        }

        if (draw) {
            if (col < SCR_W) {
                memset(sp + col, SC_SPACE, SCR_W - col);
                memset(cp + col, tcol, SCR_W - col);
            }
            ++draw_row;
        } else {
            --skip;
        }

        p += n;
        rem -= n;
        if (rem && *p == SC_SPACE) {   /* the space we wrapped at */
            ++p;
            --rem;
        }
        first = 0;
    } while (rem);
}

void screen_refresh(void) {
    uint16_t off;
    uint16_t total = 0;
    uint16_t skip = 0;
    const uint8_t *rec;

    if (!dirty) return;
    dirty = 0;

    /* How many lines does this conversation have in all? */
    for (off = 0; off < log_used; off += log_buf[off + REC_LEN]) {
        if (log_buf[off + REC_CONV] == cur_conv) total += log_buf[off + REC_LINES];
    }

    if (total <= MSG_LINES) {
        scroll_off = 0;
    } else {
        if (scroll_off > total - MSG_LINES) scroll_off = total - MSG_LINES;
        skip = total - MSG_LINES - scroll_off;
    }

    draw_row = MSG_TOP;
    for (off = 0; off < log_used && draw_row <= MSG_BOTTOM;
         off += log_buf[off + REC_LEN]) {
        rec = log_buf + off;
        if (rec[REC_CONV] != cur_conv) continue;
        if (skip >= rec[REC_LINES]) {
            skip -= rec[REC_LINES];
        } else {
            draw_record(rec, (uint8_t)skip);
            skip = 0;
        }
    }

    /* Blank whatever is left below the last message */
    if (draw_row <= MSG_BOTTOM) {
        off = (uint16_t)draw_row * SCR_W;
        total = (uint16_t)(MSG_BOTTOM + 1 - draw_row) * SCR_W;
        memset(SCREEN_RAM + off, SC_SPACE, total);
        memset(COLOR_RAM + off, COL_TEXT, total);
    }

    draw_separator();
}

void screen_scroll(int8_t pages) {
    uint16_t step = MSG_LINES - 1;   /* keep one line of context */

    if (pages > 0) {
        scroll_off += step;          /* clamped to the top on redraw */
    } else if (scroll_off > step) {
        scroll_off -= step;
    } else {
        scroll_off = 0;
    }
    dirty = 1;
}

uint8_t screen_unread(uint8_t conv) {
    return conv < MAX_CONVS ? unread[conv] : 0;
}

uint8_t screen_unread_count(void) {
    uint8_t i, n = 0;
    for (i = 0; i < MAX_CONVS; ++i) {
        if (unread[i]) ++n;
    }
    return n;
}

void screen_input_draw(const char *buf, uint8_t len, const char *mention) {
    uint8_t *sp = SCREEN_RAM + (uint16_t)INPUT_ROW * SCR_W;
    uint8_t *cp = COLOR_RAM + (uint16_t)INPUT_ROW * SCR_W;
    uint8_t col = 0;
    uint8_t width, i;
    const char *src;

    /* Clear line */
    memset(sp, SC_SPACE, SCR_W);
    memset(cp, COL_TEXT, SCR_W);

    /* Mention prefix: "@[name] " in yellow */
    if (mention && *mention) {
        sp[col] = SC_AT; cp[col] = COL_SYSTEM; ++col;
        sp[col] = SC_LBRACK; cp[col] = COL_SYSTEM; ++col;
        src = mention;
        while (*src && col < SCR_W / 2) {
            sp[col] = petscii_to_screen((uint8_t)*src);
            cp[col] = COL_SYSTEM;
            ++src; ++col;
        }
        sp[col] = SC_RBRACK; cp[col] = COL_SYSTEM; ++col;
        ++col;  /* space after mention */
    }

    /* Prompt "> " (yellow) */
    sp[col] = 0x3E;
    cp[col] = COL_PROMPT;
    col += 2;

    /* Text (white). If it doesn't fit, show the tail behind a "<" so the
       cursor at the end stays on screen. */
    width = SCR_W - col - 1;   /* one cell is kept for the cursor */
    i = 0;
    if (len > width) {
        i = len - width + 1;
        sp[col] = 0x3C;
        cp[col] = COL_PROMPT;
        ++col;
    }
    for (; i < len; ++i) {
        sp[col] = petscii_to_screen((uint8_t)buf[i]);
        cp[col] = COL_SENDER;
        ++col;
    }

    /* Cursor: reverse-video space after the text */
    sp[col] |= 0x80;
}
