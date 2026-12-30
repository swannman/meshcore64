#include "charset.h"

/* IMPORTANT: cc65 char literals are PETSCII, not ASCII, so everything in
   here uses hex constants. That also keeps the host-side tests honest. */

uint8_t petscii_to_screen(uint8_t c) {
    if (c < 0x20u) return c + 0x80u;
    if (c < 0x40u) return c;          /* space, digits, punct */
    if (c < 0x60u) return c - 0x40u;  /* unshifted letters -> $00-$1F (lowercase) */
    if (c < 0x80u) return c - 0x20u;
    if (c < 0xA0u) return c + 0x40u;
    if (c < 0xC0u) return c - 0x40u;
    return c - 0x80u;                 /* shifted letters -> $40-$5F (uppercase) */
}

uint8_t ascii_to_petscii(uint8_t c) {
    if (c >= 0x61u && c <= 0x7Au) return c - 0x20u;            /* a-z -> $41-$5A */
    if (c >= 0x41u && c <= 0x5Au) return (uint8_t)(c + 0x80u); /* A-Z -> $C1-$DA */
    if (c == 0x5Fu) return 0xA4u;                              /* _ -> underline glyph */
    if (c >= 0x20u && c <= 0x5Eu) return c;                    /* space, digits, punct */
    if (c == 0x60u) return 0x27u;                              /* ` -> ' */
    if (c == 0x7Bu) return 0x28u;                              /* { -> ( */
    if (c == 0x7Cu) return 0x7Du;                              /* | -> vertical bar glyph */
    if (c == 0x7Du) return 0x29u;                              /* } -> ) */
    if (c == 0x7Eu) return 0x2Du;                              /* ~ -> - */
    return 0;
}

uint8_t petscii_to_ascii(uint8_t c) {
    if (c == 0x0Au) return 0x0Du;                     /* cc65 '\r' -> ASCII CR */
    if (c >= 0xC1u && c <= 0xDAu) return c - 0x80u;   /* shifted -> A-Z */
    if (c >= 0x41u && c <= 0x5Au) return c + 0x20u;   /* unshifted -> a-z */
    if (c == 0xA4u) return 0x5Fu;                     /* underline glyph -> _ */
    if (c == 0x7Du) return 0x7Cu;                     /* vertical bar glyph -> | */
    return c;
}

void ascii_to_petscii_str(char *dst, const uint8_t *src, uint8_t maxlen) {
    uint8_t si, di = 0;
    uint8_t c, p;

    for (si = 0; si < maxlen; ++si) {
        c = src[si];
        if (c == 0) break;
        if (c >= 0xC0u) {
            p = 0x3Fu;              /* UTF-8 lead byte: one '?' per character */
        } else if (c >= 0x80u) {
            continue;               /* UTF-8 continuation byte */
        } else if (c == 0x09u || c == 0x0Au || c == 0x0Du) {
            p = 0x20u;              /* tab / newline -> space */
        } else {
            p = ascii_to_petscii(c);
            if (p == 0) continue;
        }
        dst[di++] = (char)p;
    }
    dst[di] = '\0';
}

uint8_t wrap_len(const uint8_t *p, uint8_t len, uint8_t avail) {
    uint8_t i;

    if (len <= avail) return len;
    for (i = avail; i > 0; --i) {
        if (p[i] == 0x20u) return i;
    }
    return avail;
}
