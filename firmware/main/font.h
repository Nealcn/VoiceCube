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
 * @brief Bitmap glyph — 8bpp alpha.
 *
 * `data` holds w*h grayscale bytes in row-major order, one byte per pixel,
 * where 0 = transparent and 255 = full ink. Rendering with a hard threshold
 * instead would give jagged stroke edges that read as "cheap" against the
 * soft aurora background; the alpha plane lets the glyph blend smoothly
 * into whatever is behind it.
 *
 * Data lives in generated font_data.h (regenerate with tools/gen_font.py).
 */
typedef struct {
    uint32_t cp;           // Unicode codepoint
    uint8_t  w, h;         // bitmap size in px
    uint8_t  adv;          // advance width in px
    const uint8_t *data;   // 8bpp alpha, w*h bytes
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
