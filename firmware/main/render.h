#pragma once

#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 渲染层 —— 帧缓冲与绘图原语。
 *
 * 这一层不认识应用状态，也不碰 SPI：只负责把像素画进帧缓冲。
 * 场景编排见 scene.c，屏幕驱动见 display.c。
 */

#define RENDER_W 128
#define RENDER_H 128

/** @brief 分配帧缓冲（DMA 对齐）。必须在任何绘制之前调用 */
esp_err_t render_fb_alloc(void);

/** @brief 释放帧缓冲 */
void render_fb_free(void);

/** @brief 取帧缓冲指针（RGB565，MSB-first 字节对） */
uint8_t *render_fb(void);

/** @brief 全屏清零 */
void render_clear(void);

/** @brief 画一个像素 */
void render_px(int x, int y, uint16_t c);

/** @brief 以 alpha (0..255) 把前景色混合到已有像素上 */
void render_blend_px(int x, int y, uint16_t fg, int a);

/** @brief 实心矩形 */
void render_rect(int x, int y, int w, int h, uint16_t c);

/**
 * @brief 抗锯齿圆
 * @param fill true = 实心圆盘；false = 描边圆环
 * @param alpha 整体不透明度 (0.0..1.0)
 */
void render_circle_aa(int cx, int cy, float r, uint16_t c, bool fill, float alpha);

/** @brief 抗锯齿圆环，带 alpha 横向衰减 */
void render_ring_aa(int cx, int cy, float r, uint16_t c, float alpha, float width);

/** @brief 抗锯齿粗线段 */
void render_line_aa(int x0, int y0, int x1, int y1, float w, uint16_t c);

/** @brief 抗锯齿圆角矩形填充 */
void render_round_rect_aa(int x0, int y0, int x1, int y1, float r, uint16_t c);

/**
 * @brief 水平居中绘制 UTF-8 文本（顶边在 y）
 * @param color 文字颜色（按 alpha 与背景混合）
 */
void render_text_centered(int cx, int y, const char *s, uint16_t color);

/** @brief 文本渲染宽度（像素） */
int render_text_width(const char *s);

/** @brief Bayer 抖动表（4×4），供 render_dither 内联使用 */
extern const uint8_t render_bayer[16];

/** @brief Bayer 抖动值（-8..+7），量化前加到像素值上以打散色带 */
static inline int render_dither(int x, int y)
{
    return (int)render_bayer[((y & 3) << 2) | (x & 3)] - 8;
}

#ifdef __cplusplus
}
#endif
