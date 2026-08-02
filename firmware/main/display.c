#include <string.h>
#include <stdio.h>
#include <math.h>
#ifndef M_PI
#define M_PI 3.14159265358979323846f
#endif
#include "esp_log.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "esp_random.h"
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "driver/i2c_master.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/event_groups.h"

#include "display.h"
#include "font.h"
#include "board_config.h"

static const char *TAG = "display";

#define LCD_HOST        SPI3_HOST
#define PIN_SCLK        15
#define PIN_MOSI        21
#define PIN_CS          14
#define PIN_DC          42
#define PIN_RST         48
#define W               128
#define H               128
#define LCD_ROW_OFFSET  32   // GC9107 visible area starts at row 32 (160-row RAM)

// LP5562 I2C
#define I2C_SDA         45
#define I2C_SCL         0
#define LP5562_ADDR     0x30

static spi_device_handle_t s_spi = NULL;
static i2c_master_bus_handle_t s_i2c_bus = NULL;   // LP5562 I2C bus handle (must outlive device)
static i2c_master_dev_handle_t s_lp5562 = NULL;
static disp_state_t s_state = DISP_STATE_IDLE;
static bool s_ble_connected = false;
static TaskHandle_t s_anim = NULL;
static uint8_t *s_fb = NULL;  // MSB-first byte pairs, DMA-aligned

// ---- Event-driven animation ----
// EVT_SCENE: state/status changed → render the current scene now.
// EVT_ACTIVITY: user activity → wake backlight path (SCENE is set alongside).
#define EVT_SCENE    BIT0
#define EVT_ACTIVITY BIT1
static EventGroupHandle_t s_evt = NULL;

// ---- Backlight state machine ----
typedef enum { BL_FULL, BL_DIM, BL_OFF } bl_level_t;
static bl_level_t s_bl = BL_FULL;
static int64_t s_last_activity_ms = 0;
static uint8_t s_brightness = DISPLAY_BRIGHTNESS_DEFAULT;

// ---- Scene state ----
static disp_state_t s_bg_state = (disp_state_t)0xFF;  // which state's static bg is in fb
static int64_t s_state_since_ms = 0;                   // wall time of last state change

// ---- Dirty region (flushed once per frame) ----
static int s_dx, s_dy, s_dw, s_dh;
static void dirty_reset(void) { s_dw = 0; }
static void mark_dirty_full(void) { s_dx = 0; s_dy = 0; s_dw = W; s_dh = H; }
static void mark_dirty(int x, int y, int w, int h)
{
    if (w <= 0 || h <= 0) return;
    if (s_dw == 0) {
        s_dx = x; s_dy = y; s_dw = w; s_dh = h;
        return;
    }
    int x0 = s_dx < x ? s_dx : x;
    int y0 = s_dy < y ? s_dy : y;
    int x1 = (s_dx + s_dw) > (x + w) ? (s_dx + s_dw) : (x + w);
    int y1 = (s_dy + s_dh) > (y + h) ? (s_dy + s_dh) : (y + h);
    s_dx = x0; s_dy = y0; s_dw = x1 - x0; s_dh = y1 - y0;
}

// ---- SPI with DC callback ----
static void spi_pre_cb(spi_transaction_t *t) {
    gpio_set_level(PIN_DC, (int)t->user);
}

// ---- SPI helpers with optional CS hold ----
static void spi_cmd_hold(uint8_t cmd, bool hold_cs) {
    uint32_t flags = SPI_TRANS_USE_TXDATA;
    if (hold_cs) flags |= SPI_TRANS_CS_KEEP_ACTIVE;
    spi_transaction_t t = { .length = 8, .flags = flags,
        .tx_data = {cmd}, .user = (void*)0 };
    spi_device_transmit(s_spi, &t);
}

static void spi_data_hold(const uint8_t *d, size_t len, bool hold_cs) {
    if (len == 0) return;
    spi_transaction_t t = { .length = len * 8, .tx_buffer = d,
        .user = (void*)1,
        .flags = hold_cs ? SPI_TRANS_CS_KEEP_ACTIVE : 0 };
    spi_device_transmit(s_spi, &t);
}

// Shorthand wrappers matching original API
static void spi_cmd(uint8_t cmd) { spi_cmd_hold(cmd, false); }
static void spi_data(const uint8_t *d, size_t len) { spi_data_hold(d, len, false); }

// ---- GC9107 init (from xiaozhi-esp32) ----
static void lcd_init(void) {
    gpio_set_level(PIN_RST, 0); vTaskDelay(pdMS_TO_TICKS(50));
    gpio_set_level(PIN_RST, 1); vTaskDelay(pdMS_TO_TICKS(120));

    spi_cmd(0xFE); spi_cmd(0xEF);
    spi_cmd(0xB0); spi_data((uint8_t[]){0xC0},1);
    spi_cmd(0xB2); spi_data((uint8_t[]){0x2F},1);
    spi_cmd(0xB3); spi_data((uint8_t[]){0x03},1);
    spi_cmd(0xB6); spi_data((uint8_t[]){0x19},1);
    spi_cmd(0xB7); spi_data((uint8_t[]){0x01},1);
    spi_cmd(0xAC); spi_data((uint8_t[]){0xCB},1);
    spi_cmd(0xAB); spi_data((uint8_t[]){0x0E},1);
    spi_cmd(0xB4); spi_data((uint8_t[]){0x04},1);
    spi_cmd(0xA8); spi_data((uint8_t[]){0x19},1);
    spi_cmd(0xB8); spi_data((uint8_t[]){0x08},1);
    spi_cmd(0xE8); spi_data((uint8_t[]){0x24},1);
    spi_cmd(0xE9); spi_data((uint8_t[]){0x48},1);
    spi_cmd(0xEA); spi_data((uint8_t[]){0x22},1);
    spi_cmd(0xC6); spi_data((uint8_t[]){0x30},1);
    spi_cmd(0xC7); spi_data((uint8_t[]){0x18},1);
    spi_cmd(0xF0); spi_data((uint8_t[]){0x1F,0x28,0x04,0x3E,0x2A,0x2E,0x20,0x00,0x0C,0x06,0x00,0x1C,0x1F,0x0F},14);
    spi_cmd(0xF1); spi_data((uint8_t[]){0x00,0x2D,0x2F,0x3C,0x6F,0x1C,0x0B,0x00,0x00,0x00,0x07,0x0D,0x11,0x0F},14);
    spi_cmd(0x36); spi_data((uint8_t[]){0x08},1);  // BGR
    spi_cmd(0x3A); spi_data((uint8_t[]){0x05},1);  // RGB565
    spi_cmd(0x11); vTaskDelay(pdMS_TO_TICKS(120));
    spi_cmd(0x29); vTaskDelay(pdMS_TO_TICKS(20));
}

// ---- LP5562 backlight (from xiaozhi-esp32) ----
static esp_err_t lp5562_init(void) {
    i2c_master_bus_config_t b = { .i2c_port = I2C_NUM_0, .sda_io_num = I2C_SDA,
        .scl_io_num = I2C_SCL, .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7, .flags.enable_internal_pullup = 1 };
    ESP_RETURN_ON_ERROR(i2c_new_master_bus(&b, &s_i2c_bus), TAG, "i2c");
    i2c_device_config_t d = { .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = LP5562_ADDR, .scl_speed_hz = 100000 };
    ESP_RETURN_ON_ERROR(i2c_master_bus_add_device(s_i2c_bus, &d, &s_lp5562), TAG, "lp5562");
    i2c_master_transmit(s_lp5562, (uint8_t[]){0x00,0x40}, 2, 100); vTaskDelay(5);
    i2c_master_transmit(s_lp5562, (uint8_t[]){0x08,0x01}, 2, 100);
    i2c_master_transmit(s_lp5562, (uint8_t[]){0x70,0x00}, 2, 100);
    i2c_master_transmit(s_lp5562, (uint8_t[]){0x08,0x41}, 2, 100); vTaskDelay(5);
    i2c_master_transmit(s_lp5562, (uint8_t[]){0x0E,0x50}, 2, 100); // Dimmer (~31%)
    return ESP_OK;
}

// ---- Colors ----
#define RGB565(r,g,b) ((((r)>>3)<<11)|(((g)>>2)<<5)|((b)>>3))
static const uint16_t C_BLACK       = RGB565(0,0,0);
static const uint16_t C_WHITE       = RGB565(255,255,255);
static const uint16_t C_NEAR_WHITE  = RGB565(224,232,244);  // soft white text on dark bg
static const uint16_t C_DARK_TEXT   = RGB565(40,34,22);     // text on yellow bg
static const uint16_t C_BTN_GREEN   = RGB565(0,200,92);     // idle record button disc
static const uint16_t C_BTN_GREEN_DIM = RGB565(0,118,58);   // dimmed when disconnected
static const uint16_t C_BTN_RING    = RGB565(0,150,72);     // button outer ring
static const uint16_t C_DOT_GREEN   = RGB565(64,255,130);   // BLE connected dot
static const uint16_t C_DOT_GRAY    = RGB565(96,98,104);    // BLE disconnected dot
static const uint16_t C_EQ_ALT      = RGB565(238,206,206);  // alternating EQ bar

// ---- Forward declarations ----
static void px(int x, int y, uint16_t c);
static void blend_px(int x, int y, uint16_t fg, int a);
static void rect(int x, int y, int w, int h, uint16_t c);
static void circle_aa(int cx, int cy, float r, uint16_t c, bool fill, float alpha);
static void ring_aa(int cx, int cy, float r, uint16_t c, float alpha, float width);
static void line_aa(int x0, int y0, int x1, int y1, float w, uint16_t c);
static void round_rect_aa(int x0, int y0, int x1, int y1, float r, uint16_t c);
static void draw_text_centered(int cx, int y, const char *s, uint16_t color);
static void flush_rect(int x, int y, int w, int h);

// ---- Gradient ----
static uint16_t s_grad_lut[256];  // precomputed radial falloff, index 0=center

static void grad_build(uint16_t c0, uint16_t c1)
{
    int r0 = (c0 >> 11) & 0x1F, g0 = (c0 >> 5) & 0x3F, b0 = c0 & 0x1F;
    int r1 = (c1 >> 11) & 0x1F, g1 = (c1 >> 5) & 0x3F, b1 = c1 & 0x1F;
    for (int i = 0; i < 256; i++) {
        int r = r0 + ((r1 - r0) * i + 127) / 255;
        int g = g0 + ((g1 - g0) * i + 127) / 255;
        int b = b0 + ((b1 - b0) * i + 127) / 255;
        s_grad_lut[i] = (uint16_t)((r << 11) | (g << 5) | b);
    }
}

// 4x4 Bayer dither mask — breaks gradient banding
static const uint8_t s_bayer[16] = {
    0, 8, 2, 10, 12, 4, 14, 6, 3, 11, 1, 9, 15, 7, 13, 5
};

static void bg_radial(int cx, int cy, uint16_t c0, uint16_t c1)
{
    grad_build(c0, c1);
    int r2max = 1;
    int corners[4][2] = {{0,0},{W-1,0},{0,H-1},{W-1,H-1}};
    for (int i = 0; i < 4; i++) {
        int dx = corners[i][0] - cx, dy = corners[i][1] - cy;
        int d2 = dx*dx + dy*dy;
        if (d2 > r2max) r2max = d2;
    }
    for (int y = 0; y < H; y++) {
        for (int x = 0; x < W; x++) {
            int dx = x - cx, dy = y - cy;
            float t = (float)(dx*dx + dy*dy) * 255.0f / (float)r2max
                    + ((int)s_bayer[((y & 3) << 2) | (x & 3)] - 8) * 0.5f;
            if (t < 0) t = 0;
            else if (t > 255) t = 255;
            px(x, y, s_grad_lut[(int)t]);
        }
    }
}

static void clear_screen(void)
{
    memset(s_fb, 0, W * H * 2);
}

// ---- Drawing primitives ----
static void px(int x, int y, uint16_t c) {
    if (x<0||x>=W||y<0||y>=H) return;
    int i = (y*W+x)*2;
    s_fb[i] = c>>8; s_fb[i+1] = c&0xFF;
}

// Blend fg over existing framebuffer pixel with alpha a (0..255)
static void blend_px(int x, int y, uint16_t fg, int a) {
    if (x<0||x>=W||y<0||y>=H) return;
    if (a <= 0) return;
    if (a >= 255) { px(x, y, fg); return; }
    int i = (y*W+x)*2;
    uint16_t bg = (uint16_t)((s_fb[i] << 8) | s_fb[i+1]);
    int fr = (fg>>11)&0x1F, fg2 = (fg>>5)&0x3F, fb = fg&0x1F;
    int br = (bg>>11)&0x1F, bg2 = (bg>>5)&0x3F, bb = bg&0x1F;
    int r = br + ((fr-br)*a + 127)/255;
    int g = bg2 + ((fg2-bg2)*a + 127)/255;
    int b = bb + ((fb-bb)*a + 127)/255;
    uint16_t c = (uint16_t)((r<<11) | (g<<5) | b);
    s_fb[i] = c>>8; s_fb[i+1] = c&0xFF;
}

static void rect(int x,int y,int w,int h,uint16_t c) {
    for (int j=y;j<y+h&&j<H;j++) for (int i=x;i<x+w&&i<W;i++) px(i,j,c);
}

// AA circle. fill=true: disc with feathered edge; fill=false: 3px outline.
// alpha scales overall opacity (1.0 = opaque).
// sqrtf is only evaluated in the narrow edge band (squared-distance prefilter).
static void circle_aa(int cx, int cy, float r, uint16_t c, bool fill, float alpha) {
    int r0 = (int)(r + 1.5f);
    int a_solid = (int)(alpha * 255.0f);
    float band = fill ? 0.5f : 1.5f;
    float lo = r - band, hi = r + band;
    float lo2 = lo * lo, hi2 = hi * hi;
    for (int y = cy - r0; y <= cy + r0; y++) {
        for (int x = cx - r0; x <= cx + r0; x++) {
            if (x < 0 || x >= W || y < 0 || y >= H) continue;
            int d2 = (x-cx)*(x-cx) + (y-cy)*(y-cy);
            if (d2 < lo2) {
                if (fill) blend_px(x, y, c, a_solid);
                continue;
            }
            if (d2 > hi2) continue;
            float d = sqrtf((float)d2);
            if (fill) {
                int a = (int)((hi - d) * 255.0f * alpha);
                blend_px(x, y, c, a);
            } else {
                float wdt = fabsf(d - r);
                int a = (int)((band - wdt) / band * 255.0f * alpha);
                blend_px(x, y, c, a);
            }
        }
    }
}

// Expanding ring with alpha falloff across its width.
static void ring_aa(int cx, int cy, float r, uint16_t c, float alpha, float width) {
    int r0 = (int)(r + width + 1);
    float lo = r - width, hi = r + width;
    float lo2 = lo * lo, hi2 = hi * hi;
    for (int y = cy - r0; y <= cy + r0; y++) {
        for (int x = cx - r0; x <= cx + r0; x++) {
            if (x < 0 || x >= W || y < 0 || y >= H) continue;
            int d2 = (x-cx)*(x-cx) + (y-cy)*(y-cy);
            if (d2 < lo2 || d2 > hi2) continue;
            float d = sqrtf((float)d2);
            float wdt = fabsf(d - r);
            int a = (int)((1.0f - wdt / width) * 255.0f * alpha);
            blend_px(x, y, c, a);
        }
    }
}

// Thick AA line (drawn as overlapping circles along the path).
static void line_aa(int x0, int y0, int x1, int y1, float w, uint16_t c) {
    float dx = (float)(x1 - x0), dy = (float)(y1 - y0);
    float len = sqrtf(dx*dx + dy*dy);
    if (len < 0.5f) return;
    int n = (int)(len * 2.0f);
    for (int i = 0; i <= n; i++) {
        float t = (float)i / (float)n;
        circle_aa((int)(x0 + dx*t + 0.5f), (int)(y0 + dy*t + 0.5f), w*0.5f, c, true, 1.0f);
    }
}

// Filled rounded rectangle (AA corners).
static void round_rect_aa(int x0, int y0, int x1, int y1, float r, uint16_t c) {
    int rr = (int)r;
    rect(x0 + rr, y0, x1 - x0 - 2*rr + 1, y1 - y0 + 1, c);
    rect(x0, y0 + rr, x1 - x0 + 1, y1 - y0 - 2*rr + 1, c);
    circle_aa(x0 + rr, y0 + rr, r, c, true, 1.0f);
    circle_aa(x1 - rr, y0 + rr, r, c, true, 1.0f);
    circle_aa(x0 + rr, y1 - rr, r, c, true, 1.0f);
    circle_aa(x1 - rr, y1 - rr, r, c, true, 1.0f);
}

// Programmatic mic icon: capsule body + semicircle head + stand.
static void mic_aa(int cx, int cy, float s, uint16_t c) {
    float w = s * 0.34f, h = s * 0.44f, r = w / 2.0f;
    int x0 = (int)(cx - w/2), x1 = (int)(cx + w/2);
    int y0 = (int)(cy - h/2), y1 = (int)(cy + h/2);
    round_rect_aa(x0, y0, x1, y1, r, c);
    circle_aa(cx, y0, r, c, false, 1.0f);  // head arc (bottom half hidden by capsule)
    int sy0 = y1, sy1 = (int)(cy + h/2 + s*0.18f);
    line_aa(cx, sy0, cx, sy1, w*0.4f, c);  // stand
    int by = sy1 - 2;
    round_rect_aa((int)(cx - w*0.85f), by, (int)(cx + w*0.85f), by + 2, 1.2f, c);  // base bar
}

// ---- Text ----
static void draw_glyph(int x, int y, const font_glyph_t *g, uint16_t c) {
    int bpr = (g->w + 7) / 8;
    for (int row = 0; row < g->h; row++) {
        const uint8_t *r = g->data + row * bpr;
        for (int col = 0; col < g->w; col++) {
            if (r[col >> 3] & (0x80 >> (col & 7))) px(x + col, y + row, c);
        }
    }
}

static int text_width(const char *s) {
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
static void draw_text_centered(int cx, int y, const char *s, uint16_t color) {
    int x = cx - text_width(s) / 2;
    while (*s) {
        int cp = font_utf8_next(&s);
        if (cp < 0) break;
        const font_glyph_t *g = font_lookup((uint32_t)cp);
        if (!g) { x += FONT_GLYPH_H; continue; }
        draw_glyph(x, y, g, color);
        x += g->adv;
    }
}

// ---- Static background per state (rendered once per scene) ----
static void ensure_bg(disp_state_t s)
{
    if (s_bg_state == s) return;
    s_bg_state = s;
    switch (s) {
    case DISP_STATE_IDLE:
        bg_radial(64, 60, RGB565(26,44,118), RGB565(5,9,36));
        break;
    case DISP_STATE_RECORDING:
        bg_radial(48, 40, RGB565(202,48,44), RGB565(98,12,16));
        break;
    case DISP_STATE_THINKING:
        bg_radial(64, 56, RGB565(216,192,44), RGB565(124,102,10));
        break;
    case DISP_STATE_CONFIRMED:
        bg_radial(64, 48, RGB565(36,170,68), RGB565(8,74,32));
        break;
    case DISP_STATE_CANCELLED:
        bg_radial(64, 48, RGB565(202,48,44), RGB565(98,12,16));
        break;
    case DISP_STATE_ERROR:
        bg_radial(64, 48, RGB565(150,22,24), RGB565(56,8,10));
        break;
    }
    mark_dirty_full();
}

// ---- Scenes ----
static void scene_idle(void)
{
    ensure_bg(DISP_STATE_IDLE);
    int cx = 64, cy = 50;
    // record button: outer ring + disc + subtle inner bevel
    circle_aa(cx, cy, 24.0f, C_BTN_RING, false, 1.0f);
    circle_aa(cx, cy, 15.0f, s_ble_connected ? C_BTN_GREEN : C_BTN_GREEN_DIM, true, 1.0f);
    ring_aa(cx, cy, 13.4f, C_WHITE, s_ble_connected ? 0.20f : 0.08f, 1.2f);
    // BLE indicator (top-right)
    if (s_ble_connected) {
        ring_aa(120, 8, 5.5f, C_DOT_GREEN, 0.30f, 1.5f);
        circle_aa(120, 8, 3.0f, C_DOT_GREEN, true, 1.0f);
    } else {
        circle_aa(120, 8, 2.5f, C_DOT_GRAY, true, 1.0f);
    }
    draw_text_centered(64, 88, s_ble_connected ? "就绪" : "未连接", C_NEAR_WHITE);
    mark_dirty(40, 2, 86, 102);  // button + dot + text union
}

// EQ bar envelope followers (attack fast / decay slow — no random jumps)
static float s_eq[6];
static float s_eq_tgt[6];
static int64_t s_eq_next_tgt_ms = 0;
static void update_eq(int64_t t_ms)
{
    if (t_ms >= s_eq_next_tgt_ms) {
        s_eq_next_tgt_ms = t_ms + 120 + (esp_random() % 120);
        for (int i = 0; i < 6; i++) {
            s_eq_tgt[i] = (float)(esp_random() % 1000) / 1000.0f;
        }
    }
    for (int i = 0; i < 6; i++) {
        float k = (s_eq_tgt[i] > s_eq[i]) ? 0.35f : 0.06f;
        s_eq[i] += (s_eq_tgt[i] - s_eq[i]) * k;
    }
}

static void scene_rec(int64_t t_ms)
{
    ensure_bg(DISP_STATE_RECORDING);
    int cx = 56, cy = 46;
    // 3 expanding wave rings, 400ms apart, 1200ms period
    for (int i = 0; i < 3; i++) {
        int age = (int)((t_ms - s_state_since_ms - i * 400) % 1200);
        if (age < 0) age += 1200;
        float p = (float)age / 1200.0f;
        ring_aa(cx, cy, 14.0f + p * 26.0f, C_WHITE, (1.0f - p) * 0.5f, 1.6f);
    }
    mic_aa(cx, cy, 46.0f, C_WHITE);
    // EQ bars (right side)
    update_eq(t_ms);
    for (int i = 0; i < 6; i++) {
        int bh = 14 + (int)(s_eq[i] * 30.0f);
        rect(97 + i * 5, 66 - bh, 3, bh, (i % 2) ? C_WHITE : C_EQ_ALT);
    }
    // labels
    draw_text_centered(64, 80, "录音中", C_WHITE);
    char buf[16];
    int secs = (int)((t_ms - s_state_since_ms) / 1000);
    snprintf(buf, sizeof(buf), "%d:%02d", secs / 60, secs % 60);
    draw_text_centered(64, 99, buf, C_WHITE);
    mark_dirty(14, 4, 113, 111);
}

static void scene_think(int64_t t_ms)
{
    ensure_bg(DISP_STATE_THINKING);
    mic_aa(64, 50, 44.0f, C_DARK_TEXT);
    // 6 dots orbiting smoothly (float phase, no stepping)
    float base = (float)t_ms * 0.0022f;
    for (int i = 0; i < 6; i++) {
        float a = base + (float)i * (M_PI / 3.0f);
        int sx = 64 + (int)(30.0f * cosf(a));
        int sy = 50 + (int)(30.0f * sinf(a));
        circle_aa(sx, sy, 2.5f, C_DARK_TEXT, true, 1.0f);
    }
    // fading trail behind the leading dot
    for (int k = 1; k <= 3; k++) {
        float a = base - k * 0.32f;
        int sx = 64 + (int)(30.0f * cosf(a));
        int sy = 50 + (int)(30.0f * sinf(a));
        float al = 0.30f - k * 0.08f;
        if (al > 0.0f) circle_aa(sx, sy, 2.0f, C_DARK_TEXT, true, al);
    }
    draw_text_centered(64, 86, "识别中", C_DARK_TEXT);
    mark_dirty(31, 17, 66, 85);
}

// scale-in helper: ease-out over first 375ms of an 800ms one-shot
static float pop_scale(int64_t t_ms)
{
    float p = (float)(t_ms - s_state_since_ms) / 800.0f;
    if (p > 1.0f) p = 1.0f;
    float s = 1.0f;
    if (p < 0.375f) {
        float q = p / 0.375f;
        s = 1.0f - (1.0f - q) * (1.0f - q);
    }
    return s;
}

static void scene_confirm(int64_t t_ms)
{
    ensure_bg(DISP_STATE_CONFIRMED);
    float p = (float)(t_ms - s_state_since_ms) / 800.0f;
    if (p > 1.0f) p = 1.0f;
    ring_aa(64, 54, 14.0f + p * 24.0f, C_WHITE, (1.0f - p) * 0.45f, 2.0f);
    float s = pop_scale(t_ms);
    int cx = 64, cy = 54;
    line_aa((int)(cx - 22*s), (int)(cy + 2*s), (int)(cx - 10*s), (int)(cy + 14*s), 3.5f, C_WHITE);
    line_aa((int)(cx - 10*s), (int)(cy + 14*s), (int)(cx + 22*s), (int)(cy - 14*s), 3.5f, C_WHITE);
    draw_text_centered(64, 88, "已复制", C_WHITE);
    mark_dirty(26, 16, 76, 88);
}

static void scene_cancel(int64_t t_ms)
{
    ensure_bg(DISP_STATE_CANCELLED);
    float s = pop_scale(t_ms);
    int cx = 64, cy = 54;
    line_aa((int)(cx - 20*s), (int)(cy - 20*s), (int)(cx + 20*s), (int)(cy + 20*s), 3.5f, C_WHITE);
    line_aa((int)(cx - 20*s), (int)(cy + 20*s), (int)(cx + 20*s), (int)(cy - 20*s), 3.5f, C_WHITE);
    draw_text_centered(64, 88, "已取消", C_WHITE);
    mark_dirty(40, 30, 48, 74);
}

static void scene_error(int64_t t_ms)
{
    ensure_bg(DISP_STATE_ERROR);
    int phase = (int)((t_ms - s_state_since_ms) / 200) % 2;
    if (phase) {
        // dark overlay
        for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) blend_px(x, y, C_BLACK, 150);
    }
    rect(61, 40, 6, 26, C_WHITE);
    circle_aa(64, 74, 3.5f, C_WHITE, true, 1.0f);
    draw_text_centered(64, 90, "出错", C_WHITE);
    mark_dirty_full();
}

// ---- Backlight / screen power ----
// SPI is only ever touched by the anim task. The panel wake command (SLPOUT)
// is therefore deferred to the anim task, and GRAM writes are held off for
// the panel wake time after it: flushing during the 120ms wake window
// corrupts the address/GRAM state and leaves the screen garbled (partial
// flushes afterwards never repair it).
static bool s_lcd_wake_pending = false;
static int64_t s_lcd_flush_ok_ms = 0;

// Non-blocking: must be safe to call from button task and BLE callback context.
static void bl_wake(void)
{
    if (s_bl == BL_OFF) {
        s_lcd_wake_pending = true;  // 0x11 is sent by the anim task
    }
    if (s_lp5562) display_set_brightness(s_brightness);
    s_bl = BL_FULL;
}

static void activity_mark(void)
{
    s_last_activity_ms = esp_timer_get_time() / 1000;
}

// Called from the anim loop (≤250ms cadence); transitions dim → off.
static void backlight_tick(int64_t t_ms)
{
    if (!s_lp5562) return;
    int64_t idle_ms = t_ms - s_last_activity_ms;
    if (s_bl == BL_FULL) {
        if (idle_ms >= DISPLAY_DIM_DELAY_MS) {
            s_bl = BL_DIM;
            display_set_brightness(DISPLAY_DIM_BRIGHTNESS);
        }
    } else if (s_bl == BL_DIM) {
        if (idle_ms >= DISPLAY_OFF_DELAY_MS) {
            s_bl = BL_OFF;
            display_set_brightness(0);
            spi_cmd(0x10);  // SLPIN — keep GRAM
        }
    }
}

// ---- Animation ----
// IDLE renders only on EVT_SCENE (state/BLE changes); otherwise the task
// sleeps on the event group and wakes ≤250ms for backlight checks — no
// periodic SPI traffic when idle.
static void anim(void *p)
{
    (void)p;
    int delay_ms = 250;
    for (;;) {
        TickType_t tmo = pdMS_TO_TICKS(delay_ms);
        if (tmo > pdMS_TO_TICKS(250)) tmo = pdMS_TO_TICKS(250);
        EventBits_t evt = xEventGroupWaitBits(s_evt, EVT_SCENE, pdTRUE, pdFALSE, tmo);
        bool must_render = (evt & EVT_SCENE) != 0;

        int64_t t_ms = esp_timer_get_time() / 1000;

        // Wake the panel from the anim task (the only SPI owner) and hold
        // off rendering until it is fully awake.
        if (s_lcd_wake_pending) {
            s_lcd_wake_pending = false;
            spi_cmd(0x11);              // SLPOUT — GRAM contents are preserved
            s_lcd_flush_ok_ms = t_ms + 120;
            delay_ms = 120;             // next iteration renders the fresh scene
            continue;                   // (EVT_SCENE is already set by the wake)
        }

        disp_state_t s = s_state;
        delay_ms = 250;  // default: idle → only the backlight check wakes us
        dirty_reset();

        switch (s) {
        case DISP_STATE_IDLE:
            if (must_render) scene_idle();
            break;

        case DISP_STATE_RECORDING:
            scene_rec(t_ms);
            delay_ms = 50;   // ~20 fps
            break;

        case DISP_STATE_THINKING:
            scene_think(t_ms);
            delay_ms = 50;   // ~20 fps
            break;

        case DISP_STATE_CONFIRMED:
            scene_confirm(t_ms);
            delay_ms = 33;
            if (t_ms - s_state_since_ms >= 800) display_set_state(DISP_STATE_IDLE);
            break;

        case DISP_STATE_CANCELLED:
            scene_cancel(t_ms);
            delay_ms = 33;
            if (t_ms - s_state_since_ms >= 800) display_set_state(DISP_STATE_IDLE);
            break;

        case DISP_STATE_ERROR:
            scene_error(t_ms);
            delay_ms = 33;
            if (t_ms - s_state_since_ms >= 800) display_set_state(DISP_STATE_IDLE);
            break;
        }

        if (s_dw > 0) flush_rect(s_dx, s_dy, s_dw, s_dh);
        backlight_tick(t_ms);
    }
}

// ---- Partial flush (only the dirty region is pushed over SPI) ----
static void flush_rect(int x, int y, int w, int h)
{
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > W) w = W - x;
    if (y + h > H) h = H - y;
    if (w <= 0 || h <= 0) return;

    spi_device_acquire_bus(s_spi, portMAX_DELAY);
    spi_cmd_hold(0x2A, true);
    spi_data_hold((uint8_t[]){0x00, (uint8_t)x, 0x00, (uint8_t)(x + w - 1)}, 4, true);
    spi_cmd_hold(0x2B, true);
    spi_data_hold((uint8_t[]){0x00, (uint8_t)(LCD_ROW_OFFSET + y),
                               0x00, (uint8_t)(LCD_ROW_OFFSET + y + h - 1)}, 4, true);
    spi_cmd_hold(0x2C, true);
    spi_data_hold(s_fb + (y * W + x) * 2, w * h * 2, false);
    spi_device_release_bus(s_spi);
}

static void flush(void) { flush_rect(0, 0, W, H); }

// ---- API ----
esp_err_t display_init(void)
{
    // FB: aligned DMA memory (16-byte alignment for S3 cache/DMA)
    s_fb = heap_caps_aligned_alloc(16, W*H*2, MALLOC_CAP_DMA);
    if (!s_fb) {
        ESP_LOGE(TAG, "failed to allocate framebuffer");
        return ESP_ERR_NO_MEM;
    }

    lp5562_init();

    // Verify backlight is on by re-applying brightness after setup
    if (s_lp5562) {
        display_set_brightness(s_brightness);
    } else {
        ESP_LOGW(TAG, "backlight not available — screen may appear dark");
    }

    spi_bus_config_t b = { .mosi_io_num=PIN_MOSI, .miso_io_num=-1,
        .sclk_io_num=PIN_SCLK, .quadwp_io_num=-1, .quadhd_io_num=-1,
        .max_transfer_sz=W*H*2 };
    spi_bus_initialize(LCD_HOST, &b, SPI_DMA_CH_AUTO);

    spi_device_interface_config_t d = { .clock_speed_hz=20*1000*1000,
        .mode=0, .spics_io_num=PIN_CS, .queue_size=2, .pre_cb=spi_pre_cb };
    spi_bus_add_device(LCD_HOST, &d, &s_spi);

    gpio_set_direction(PIN_DC, GPIO_MODE_OUTPUT);
    gpio_set_direction(PIN_RST, GPIO_MODE_OUTPUT);

    s_evt = xEventGroupCreate();

    lcd_init();

    // Draw the initial idle scene immediately (before the anim task starts)
    clear_screen();
    scene_idle();
    flush();

    xTaskCreate(anim, "disp", 8192, NULL, 5, &s_anim);   // 8K — cosf/sinf need stack
    ESP_LOGI(TAG, "Display ready");
    return ESP_OK;
}

void display_set_ble_connected(bool connected)
{
    s_ble_connected = connected;
    activity_mark();
    bl_wake();
    xEventGroupSetBits(s_evt, EVT_SCENE | EVT_ACTIVITY);
}

void display_set_state(disp_state_t state)
{
    static const char *names[] = {"IDLE","REC","THINK","OK","CANCEL","ERR"};
    ESP_LOGI(TAG, "state => %s", state < 6 ? names[state] : "?");
    s_state = state;
    s_state_since_ms = esp_timer_get_time() / 1000;
    activity_mark();
    bl_wake();
    xEventGroupSetBits(s_evt, EVT_SCENE | EVT_ACTIVITY);
}

void display_wake(void)
{
    activity_mark();
    bl_wake();
    xEventGroupSetBits(s_evt, EVT_SCENE | EVT_ACTIVITY);
}

void display_set_brightness(uint8_t p) {
    if (!s_lp5562) return;
    i2c_master_transmit(s_lp5562, (uint8_t[]){0x0E, p>100?255:p*255/100}, 2, 100);
}
void display_deinit(void) {
    if (s_anim) vTaskDelete(s_anim);
    if (s_fb) free(s_fb);
}
