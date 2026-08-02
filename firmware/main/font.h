#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Glyph cell height in px (all glyphs share this; ASCII is narrower).
 */
#define FONT_GLYPH_H 16

/**
 * @brief Bitmap glyph (1bpp, rows MSB-first, (w+7)/8 bytes per row).
 * Data lives in generated font_data.h.
 */
typedef struct {
    uint32_t cp;           // Unicode codepoint
    uint8_t  w, h;         // bitmap size in px
    uint8_t  adv;          // advance width in px
    const uint8_t *data;   // 1bpp rows
} font_glyph_t;

/**
 * @brief Look up glyph by Unicode codepoint; NULL if not in font.
 */
const font_glyph_t *font_lookup(uint32_t cp);

/**
 * @brief Decode one UTF-8 codepoint from *s and advance the pointer.
 * Returns codepoint, or -1 on malformed input.
 */
int font_utf8_next(const char **s);

#ifdef __cplusplus
}
#endif
