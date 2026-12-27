/* 渲染层 —— 帧缓冲与绘图原语。 */
#include <string.h>
#include <math.h>

#include "esp_log.h"
#include "esp_heap_caps.h"

#include "render.h"
#include "font.h"

static const char *TAG = "render";

static uint8_t *s_fb = NULL;   // MSB-first byte pairs, DMA-aligned

// ---- Colors ----
#define RGB565(r, g, b) ((((r) >> 3) << 11) | (((g) >> 2) << 5) | ((b) >> 3))

// 4x4 Bayer dither mask — breaks gradient banding
const uint8_t render_bayer[16] = {
    0, 8, 2, 10, 12, 4, 14, 6, 3, 11, 1, 9, 15, 7, 13, 5
};

uint8_t *render_fb(void) { return s_fb; }

esp_err_t render_fb_alloc(void)
{
    s_fb = heap_caps_aligned_alloc(16, RENDER_W * RENDER_H * 2, MALLOC_CAP_DMA);
    if (!s_fb) {
        ESP_LOGE(TAG, "failed to allocate framebuffer");
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

void render_fb_free(void)
{
    if (s_fb) {
        free(s_fb);
        s_fb = NULL;
    }
}

void render_clear(void)
{
    if (s_fb) memset(s_fb, 0, RENDER_W * RENDER_H * 2);
}

// 绘制原语的内部实现用 static inline：对外仍导出 render_px /
// render_blend_px，但 render.c 内部（抗锯齿圆环、字模绘制）必须内联 ——
// 逐像素跨函数调用实测占了文字与符号耗时的大半。
static inline void px_inl(int x, int y, uint16_t c) {
    if (x < 0 || x >= RENDER_W || y < 0 || y >= RENDER_H) return;
    int i = (y * RENDER_W + x) * 2;
    s_fb[i] = c >> 8; s_fb[i + 1] = c & 0xFF;
}

static inline void blend_px_inl(int x, int y, uint16_t fg, int a) {
    if (x < 0 || x >= RENDER_W || y < 0 || y >= RENDER_H) return;
    if (a <= 0) return;
    if (a >= 255) { px_inl(x, y, fg); return; }
    int i = (y * RENDER_W + x) * 2;
    uint16_t bg = (uint16_t)((s_fb[i] << 8) | s_fb[i + 1]);
    int fr = (fg >> 11) & 0x1F, fg2 = (fg >> 5) & 0x3F, fb = fg & 0x1F;
    int br = (bg >> 11) & 0x1F, bg2 = (bg >> 5) & 0x3F, bb = bg & 0x1F;
    int r = br + ((fr - br) * a + 127) / 255;
    int g = bg2 + ((fg2 - bg2) * a + 127) / 255;
    int b = bb + ((fb - bb) * a + 127) / 255;
    uint16_t c = (uint16_t)((r << 11) | (g << 5) | b);
    s_fb[i] = c >> 8; s_fb[i + 1] = c & 0xFF;
}

void render_px(int x, int y, uint16_t c) { px_inl(x, y, c); }

void render_blend_px(int x, int y, uint16_t fg, int a) { blend_px_inl(x, y, fg, a); }

void render_rect(int x, int y, int w, int h, uint16_t c) {
    for (int j = y; j < y + h && j < RENDER_H; j++)
        for (int i = x; i < x + w && i < RENDER_W; i++)
            px_inl(i, j, c);
}

// AA circle. fill=true: disc with feathered edge; fill=false: 3px outline.
// alpha scales overall opacity (1.0 = opaque).
// sqrtf is only evaluated in the narrow edge band (squared-distance prefilter).
// 范围判断用整数阈值并在循环外收好边界：逐像素做浮点比较/边界判断在 128 屏
// 上会让每个符号多花几百微秒。
void render_circle_aa(int cx, int cy, float r, uint16_t c, bool fill, float alpha) {
    int r0 = (int)(r + 1.5f);
    int a_solid = (int)(alpha * 255.0f);
    float band = fill ? 0.5f : 1.5f;
    float lo = r - band, hi = r + band;
    int lo2 = (int)(lo * lo), hi2 = (int)(hi * hi);
    int x0 = cx - r0 < 0 ? 0 : cx - r0;
    int x1 = cx + r0 > RENDER_W - 1 ? RENDER_W - 1 : cx + r0;
    int y0 = cy - r0 < 0 ? 0 : cy - r0;
    int y1 = cy + r0 > RENDER_H - 1 ? RENDER_H - 1 : cy + r0;
    for (int y = y0; y <= y1; y++) {
        int dy = y - cy, dy2 = dy * dy;
        for (int x = x0; x <= x1; x++) {
            int dx = x - cx;
            int d2 = dx * dx + dy2;
            if (d2 < lo2) {
                if (fill) blend_px_inl(x, y, c, a_solid);
                continue;
            }
            if (d2 > hi2) continue;
            float d = sqrtf((float)d2);
            if (fill) {
                int a = (int)((hi - d) * 255.0f * alpha);
                blend_px_inl(x, y, c, a);
            } else {
                float wdt = fabsf(d - r);
                int a = (int)((band - wdt) / band * 255.0f * alpha);
                blend_px_inl(x, y, c, a);
            }
        }
    }
}

// Expanding ring with alpha falloff across its width.
//
// 用平方距离近似替代开方：|d - r| ≈ |d² - r²| / (2r)。sqrtf 在 S3 上是
// 库调用（每像素一次），换成一次乘加后每帧能省约 0.1ms；在 width ≪ r 时
// 误差远小于 1/255 的亮度分辨率。
void render_ring_aa(int cx, int cy, float r, uint16_t c, float alpha, float width) {
    int r0 = (int)(r + width + 1);
    float lo = r - width, hi = r + width;
    int lo2 = (int)(lo * lo), hi2 = (int)(hi * hi);
    float r2 = r * r;
    float inv = 1.0f / (2.0f * r * width);
    int x0 = cx - r0 < 0 ? 0 : cx - r0;
    int x1 = cx + r0 > RENDER_W - 1 ? RENDER_W - 1 : cx + r0;
    int y0 = cy - r0 < 0 ? 0 : cy - r0;
    int y1 = cy + r0 > RENDER_H - 1 ? RENDER_H - 1 : cy + r0;
    for (int y = y0; y <= y1; y++) {
        int dy = y - cy, dy2 = dy * dy;
        // 弦长限制：外接方框四角约 25% 的像素落在圆外，跳过
        int rem = hi2 - dy2;
        if (rem < 0) continue;
        int hw = (int)sqrtf((float)rem);
        int sx0 = cx - hw; if (sx0 < x0) sx0 = x0;
        int sx1 = cx + hw; if (sx1 > x1) sx1 = x1;
        for (int x = sx0; x <= sx1; x++) {
            int dx = x - cx;
            int d2 = dx * dx + dy2;
            if (d2 < lo2 || d2 > hi2) continue;
            float wdt = fabsf((float)d2 - r2) * inv;
            int a = (int)((1.0f - wdt) * 255.0f * alpha);
            blend_px_inl(x, y, c, a);
        }
    }
}

// Thick AA line (drawn as overlapping circles along the path).
void render_line_aa(int x0, int y0, int x1, int y1, float w, uint16_t c) {
    float dx = (float)(x1 - x0), dy = (float)(y1 - y0);
    float len = sqrtf(dx * dx + dy * dy);
    if (len < 0.5f) return;
    int n = (int)(len * 2.0f);
    for (int i = 0; i <= n; i++) {
        float t = (float)i / (float)n;
        render_circle_aa((int)(x0 + dx * t + 0.5f), (int)(y0 + dy * t + 0.5f),
                         w * 0.5f, c, true, 1.0f);
    }
}

// Filled rounded rectangle (AA corners).
void render_round_rect_aa(int x0, int y0, int x1, int y1, float r, uint16_t c) {
    int rr = (int)r;
    render_rect(x0 + rr, y0, x1 - x0 - 2 * rr + 1, y1 - y0 + 1, c);
    render_rect(x0, y0 + rr, x1 - x0 + 1, y1 - y0 - 2 * rr + 1, c);
    render_circle_aa(x0 + rr, y0 + rr, r, c, true, 1.0f);
    render_circle_aa(x1 - rr, y0 + rr, r, c, true, 1.0f);
    render_circle_aa(x0 + rr, y1 - rr, r, c, true, 1.0f);
    render_circle_aa(x1 - rr, y1 - rr, r, c, true, 1.0f);
}

// ---- Text ----
// 字模是 8bpp alpha（每个像素一个灰度），绘制时与背景混合，
// 因此笔画边缘是平滑过渡而不是硬阈值锯齿。
static void draw_glyph(int x, int y, const font_glyph_t *g, uint16_t c) {
    for (int row = 0; row < g->h; row++) {
        const uint8_t *r = g->data + row * g->w;
        for (int col = 0; col < g->w; col++) {
            uint8_t a = r[col];
            if (a) blend_px_inl(x + col, y + row, c, a);
        }
    }
}

int render_text_width(const char *s) {
    int total = 0;
    while (*s) {
        int cp = font_utf8_next(&s);
        if (cp < 0) break;
        const font_glyph_t *g = font_lookup((uint32_t)cp);
        total += g ? g->adv : FONT_GLYPH_H;
    }
    return total;
}

// Draw UTF-8 text horizontally centered on cx, top row at y.
void render_text_centered(int cx, int y, const char *s, uint16_t color) {
    int x = cx - render_text_width(s) / 2;
    while (*s) {
        int cp = font_utf8_next(&s);
        if (cp < 0) break;
        const font_glyph_t *g = font_lookup((uint32_t)cp);
        if (!g) { x += FONT_GLYPH_H; continue; }
        draw_glyph(x, y, g, color);
        x += g->adv;
    }
}

