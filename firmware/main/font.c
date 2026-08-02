#include <stddef.h>
#include "font.h"
#include "font_data.h"

const font_glyph_t *font_lookup(uint32_t cp)
{
    for (unsigned i = 0; i < FONT_GLYPH_COUNT; i++) {
        if (s_font_glyphs[i].cp == cp) {
            return &s_font_glyphs[i];
        }
    }
    return NULL;
}

int font_utf8_next(const char **sp)
{
    const uint8_t *s = (const uint8_t *)*sp;
    if (*s == 0) {
        return -1;
    }

    uint8_t b0 = *s++;
    if (b0 < 0x80) {
        *sp = (const char *)s;
        return b0;
    }

    int n;
    uint32_t cp;
    if ((b0 & 0xE0) == 0xC0) {
        n = 1; cp = b0 & 0x1F;
    } else if ((b0 & 0xF0) == 0xE0) {
        n = 2; cp = b0 & 0x0F;
    } else if ((b0 & 0xF8) == 0xF0) {
        n = 3; cp = b0 & 0x07;
    } else {
        *sp = (const char *)s;
        return -1;
    }

    for (int i = 0; i < n; i++) {
        uint8_t b = *s++;
        if ((b & 0xC0) != 0x80) {
            *sp = (const char *)s;
            return -1;
        }
        cp = (cp << 6) | (b & 0x3F);
    }

    *sp = (const char *)s;
    return (int)cp;
}
