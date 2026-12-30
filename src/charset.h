#ifndef CHARSET_H
#define CHARSET_H

#include <stdint.h>

/* Convert PETSCII byte to screen code for direct screen RAM write.
   Works with cc65 string literals (which are already PETSCII). */
uint8_t petscii_to_screen(uint8_t c);

/* Convert network ASCII byte to PETSCII for internal storage.
   Returns 0 for bytes with no sensible PETSCII equivalent. */
uint8_t ascii_to_petscii(uint8_t c);

/* Convert PETSCII keystroke/literal to ASCII for network transmission. */
uint8_t petscii_to_ascii(uint8_t c);

/* Copy up to maxlen bytes of network text (ASCII/UTF-8, stops at NUL) into
   a NUL-terminated PETSCII string. Each non-ASCII (UTF-8) character becomes
   a single '?', control characters become spaces. dst needs maxlen+1 bytes. */
void ascii_to_petscii_str(char *dst, const uint8_t *src, uint8_t maxlen);

/* Word wrap: how many of the len characters at p fit on a line of avail
   cells. Breaks at the last space that fits (the caller skips that space),
   or mid-word if there is none. Works on PETSCII, ASCII and screen codes,
   which all use 0x20 for space. Returns len if everything fits. */
uint8_t wrap_len(const uint8_t *p, uint8_t len, uint8_t avail);

#endif
