/* HUD 风格 128x128 状态屏（未来感：统一深蓝底 + 状态色点缀）
 * 低功耗：IDLE 事件驱动渲染（无持续开销），REC/THINK 20fps（与旧版相同帧率）
 * 面板约束不变：只能全帧刷新（局部 CASET/RASET 会损坏 GC9107 GRAM）
 * 功能不变：按钮语义 / BLE 协议 / 背光节奏 / 800ms 自动返回 均未改动 */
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

#define ASR_TIMEOUT_MS_DISPLAY 15000   // 与 main.c 的 ASR_TIMEOUT_MS 一致（进度弧纯视觉）

static spi_device_handle_t s_spi = NULL;
static i2c_master_bus_handle_t s_i2c_bus = NULL;   // LP5562 I2C bus handle (must outlive device)
static i2c_master_dev_handle_t s_lp5562 = NULL;
static disp_state_t s_state = DISP_STATE_IDLE;
static bool s_ble_connected = false;
static TaskHandle_t s_anim = NULL;
static uint8_t *s_fb = NULL;  // MSB-first byte pairs, DMA-aligned
static uint8_t *s_bg = NULL;  // HUD 静态背景层缓存（渐变+网格+扫描线+角括号）
static bool s_bg_built = false;

// ---- 实时数据（跨任务，volatile 对齐写原子） ----
static volatile uint8_t  s_mic_level = 0;    // 0..255，es8311 读任务写入
static volatile uint32_t s_session = 0;      // 当前会话号，main.c 写入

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
static int64_t s_state_since_ms = 0;         // wall time of last state change

// ---- LED matrix state ----
static bool s_led_off_written = false;       // BL_OFF 时只写一次 0，避免持续 I2C
static bool s_woke_flash = false;            // 从熄灭唤醒时白色短闪

// ---- Forward declarations ----
static void px(int x, int y, uint16_t c);
static void blend_px(int x, int y, uint16_t fg, int a);
static void rect(int x, int y, int w, int h, uint16_t c);
static void rect_alpha(int x, int y, int w, int h, uint16_t c, int a);
static void circle_aa(int cx, int cy, float r, uint16_t c, bool fill, float alpha);
static void ring_aa(int cx, int cy, float r, uint16_t c, float alpha, float width);
static void line_aa(int x0, int y0, int x1, int y1, float w, uint16_t c);
static void line_aa_a(int x0, int y0, int x1, int y1, float w, uint16_t c, float alpha);
static void arc_aa(int cx, int cy, float r, float a0, float a1, uint16_t c, float alpha, float width);
static void draw_text_centered(int cx, int y, const char *s, uint16_t color);
static void flush(void);
static void clear_screen(void);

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

// ---- LP5562: backlight + RGB LED matrix (from xiaozhi-esp32) ----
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

// ---- RGB LED matrix ----
// LP5562: 0x01-0x06 = OUT0-5 电流 (0.1mA/步), 0x70-0x75 = OUT0-5 直接 PWM。
// AtomS3 上 RGB 矩阵占用 3 个通道；具体哪个 OUT 对应 R/G/B 待烧录验证
// （见 display_init 里的 led_channel_test，确认后调整下面三个宏并删除测试）。
#define LED_CH_R 0
#define LED_CH_G 1
#define LED_CH_B 2

static void led_set(uint8_t r, uint8_t g, uint8_t b) {
    if (!s_lp5562) return;
    i2c_master_transmit(s_lp5562, (uint8_t[]){0x70 + LED_CH_R, r}, 2, 100);
    i2c_master_transmit(s_lp5562, (uint8_t[]){0x70 + LED_CH_G, g}, 2, 100);
    i2c_master_transmit(s_lp5562, (uint8_t[]){0x70 + LED_CH_B, b}, 2, 100);
}

static void led_init(void) {
    if (!s_lp5562) return;
    // 保守电流 ~4.8mA/通道（矩阵共 25 颗 LED，后续可微调）
    for (int ch = 0; ch < 3; ch++) {
        i2c_master_transmit(s_lp5562, (uint8_t[]){0x01 + ch, 0x30}, 2, 100);
    }
    led_set(0, 0, 0);
}

// 状态 → 灯光。由 anim 循环调用（IDLE 时 250ms 一次，活跃时 50ms 一次）。
// 背光熄灭时只写一次全 0；DIM 时幅度缩到 25%。
static void led_update(disp_state_t s, int64_t t_ms) {
    if (!s_lp5562) return;
    if (s_bl == BL_OFF) {
        if (!s_led_off_written) { s_led_off_written = true; led_set(0, 0, 0); }
        return;
    }
    s_led_off_written = false;
    float amp = (s_bl == BL_DIM) ? 0.25f : 1.0f;
    int r = 0, g = 0, b = 0;

    // 唤醒/按键反馈：150ms 白青短闪
    if (s_woke_flash && t_ms - s_last_activity_ms < 150) {
        float k = 1.0f - (float)(t_ms - s_last_activity_ms) / 150.0f;
        int lv = (int)(230.0f * k * amp);
        r = g = b = lv;
    } else {
        s_woke_flash = false;
        switch (s) {
        case DISP_STATE_IDLE: {
            // 呼吸蓝 ~0.33Hz；连接时偏青
            float v = 0.5f + 0.5f * sinf((float)t_ms * 0.0021f);
            int lv = (int)((14.0f + 26.0f * v) * amp);
            r = lv;
            g = s_ble_connected ? (int)(lv * 0.75f) : 0;
            b = lv;
            break;
        }
        case DISP_STATE_RECORDING: {
            // 红脉冲（1.2s 周期，与波环同步感）+ 真实麦克风电平调制
            float pulse = 0.5f + 0.5f * sinf((float)t_ms * 0.0052f);
            int lv = (int)((30.0f + 70.0f * pulse + (float)s_mic_level) * amp);
            if (lv > 255) lv = 255;
            r = lv;
            break;
        }
        case DISP_STATE_THINKING: {
            // 琥珀 1Hz 脉冲
            float pulse = 0.5f + 0.5f * sinf((float)t_ms * 0.0063f);
            int lv = (int)((20.0f + 50.0f * pulse) * amp);
            r = lv;
            g = (int)(lv * 0.72f);
            break;
        }
        case DISP_STATE_CONFIRMED: {
            int64_t dt = t_ms - s_state_since_ms;
            if (dt < 200 || (dt >= 400 && dt < 600)) g = (int)(200.0f * amp);  // 绿闪 x2
            break;
        }
        case DISP_STATE_CANCELLED: {
            int64_t dt = t_ms - s_state_since_ms;
            if (dt < 200 || (dt >= 400 && dt < 600)) r = (int)(200.0f * amp);  // 红闪 x2
            break;
        }
        case DISP_STATE_ERROR: {
            int64_t dt = t_ms - s_state_since_ms;
            if (((dt / 125) % 2) == 0) r = (int)(180.0f * amp);  // 4Hz 红闪
            break;
        }
        }
    }
    led_set((uint8_t)r, (uint8_t)g, (uint8_t)b);
}

// TEMP-REMOVE: LP5562 通道映射测试。
// 烧录后观察：串口每行日志对应的 600ms 期间，矩阵显示什么颜色 / 背光是否变化。
// 把每个 OUT 对应的 R/G/B/背光 报告回来 → 修正 LED_CH_* → 删除本函数。
static void led_channel_test(void) {
    if (!s_lp5562) return;
    uint8_t cur[6], pwm[6];
    for (int ch = 0; ch < 6; ch++) {
        uint8_t reg = (uint8_t)(0x01 + ch);
        i2c_master_transmit(s_lp5562, &reg, 1, 100);
        i2c_master_receive(s_lp5562, &cur[ch], 1, 100);
        reg = (uint8_t)(0x70 + ch);
        i2c_master_transmit(s_lp5562, &reg, 1, 100);
        i2c_master_receive(s_lp5562, &pwm[ch], 1, 100);
    }
    for (int ch = 0; ch < 6; ch++) {
        ESP_LOGI(TAG, "LED TEST: OUT%d ON (600ms) — 记录矩阵颜色/背光变化", ch);
        i2c_master_transmit(s_lp5562, (uint8_t[]){0x01 + ch, 0x30}, 2, 100);
        i2c_master_transmit(s_lp5562, (uint8_t[]){0x70 + ch, 0xFF}, 2, 100);
        vTaskDelay(pdMS_TO_TICKS(600));
        i2c_master_transmit(s_lp5562, (uint8_t[]){0x70 + ch, 0x00}, 2, 100);
    }
    for (int ch = 0; ch < 6; ch++) {
        i2c_master_transmit(s_lp5562, (uint8_t[]){0x01 + ch, cur[ch]}, 2, 100);
        i2c_master_transmit(s_lp5562, (uint8_t[]){0x70 + ch, pwm[ch]}, 2, 100);
    }
    ESP_LOGI(TAG, "LED TEST done — 报告结果后可删除本函数");
}

// ---- Colors (HUD 调色板：统一深蓝底 + 状态强调色) ----
#define RGB565(r,g,b) ((((r)>>3)<<11)|(((g)>>2)<<5)|((b)>>3))
static const uint16_t C_BLACK       = RGB565(0,0,0);
static const uint16_t C_HUD_BG_IN   = RGB565(8,18,42);    // 背景渐变中心
static const uint16_t C_HUD_BG_OUT  = RGB565(2,5,14);     // 背景渐变边缘
static const uint16_t C_HUD_CYAN    = RGB565(64,252,246); // 主强调色
static const uint16_t C_HUD_BLUE    = RGB565(40,120,255); // HUD 边框/角括号
static const uint16_t C_HUD_TXT     = RGB565(200,232,255);// 主文本
static const uint16_t C_HUD_TXT_DIM = RGB565(70,100,150); // 数据读数
static const uint16_t C_HUD_REC     = RGB565(255,76,92);  // 录音红
static const uint16_t C_HUD_AMBER   = RGB565(255,184,77); // 识别琥珀
static const uint16_t C_HUD_OK      = RGB565(61,255,126); // 成功绿
static const uint16_t C_HUD_ERR     = RGB565(255,60,64);  // 错误红
static const uint16_t C_DOT_GRAY    = RGB565(96,98,104);  // 未连接点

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

// ---- Drawing primitives ----
static void clear_screen(void)
{
    memset(s_fb, 0, W * H * 2);
}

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

static void rect_alpha(int x,int y,int w,int h,uint16_t c,int a) {
    for (int j=y;j<y+h&&j<H;j++) for (int i=x;i<x+w&&i<W;i++) blend_px(i,j,c,a);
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
    line_aa_a(x0, y0, x1, y1, w, c, 1.0f);
}

// Thick AA line with per-pixel alpha.
static void line_aa_a(int x0, int y0, int x1, int y1, float w, uint16_t c, float alpha) {
    float dx = (float)(x1 - x0), dy = (float)(y1 - y0);
    float len = sqrtf(dx*dx + dy*dy);
    if (len < 0.5f) return;
    int n = (int)(len * 2.0f);
    for (int i = 0; i <= n; i++) {
        float t = (float)i / (float)n;
        circle_aa((int)(x0 + dx*t + 0.5f), (int)(y0 + dy*t + 0.5f), w*0.5f, c, true, alpha);
    }
}

// Thick arc (circles sampled along the path).
static void arc_aa(int cx, int cy, float r, float a0, float a1, uint16_t c, float alpha, float width) {
    float da = a1 - a0;
    int n = (int)(fabsf(da) * r * 1.5f) + 1;
    if (n < 2) n = 2;
    for (int i = 0; i <= n; i++) {
        float a = a0 + da * (float)i / (float)n;
        circle_aa(cx + (int)(r * cosf(a)), cy + (int)(r * sinf(a)), width * 0.5f, c, true, alpha);
    }
}

// HUD 六边形靶框（6 段线）。
static void hex_frame(int cx, int cy, float r, uint16_t c, float alpha, float w) {
    for (int i = 0; i < 6; i++) {
        float a0 = M_PI / 6.0f + (float)i * M_PI / 3.0f;
        float a1 = M_PI / 6.0f + (float)(i + 1) * M_PI / 3.0f;
        line_aa_a(cx + (int)(r * cosf(a0)), cy + (int)(r * sinf(a0)),
                  cx + (int)(r * cosf(a1)), cy + (int)(r * sinf(a1)), w, c, alpha);
    }
}

// 故障感横带：窗口期内把一条 6px 高的横带左右错位一帧。
static void glitch_band(int64_t t_ms, int64_t t0, int64_t t1) {
    int64_t dt = t_ms - s_state_since_ms;
    if (dt < t0 || dt >= t1) return;
    int band_y = 16 + (int)((dt * 37) % 96);
    int shift = ((dt / 20) % 2) ? 6 : -6;
    for (int y = band_y; y < band_y + 6 && y < H; y++) {
        uint8_t *row = s_fb + y * W * 2;
        if (shift > 0) memmove(row + shift * 2, row, (W - shift) * 2);
        else           memmove(row, row - shift * 2, (W + shift) * 2);
    }
}

// 开场扫描线：一次性场景前 200ms 一条青色横线下扫。
static void scan_wipe(int64_t t_ms) {
    int64_t dt = t_ms - s_state_since_ms;
    if (dt >= 200) return;
    int y = (int)(dt * H / 200);
    rect_alpha(0, y, W, 2, C_HUD_CYAN, 130);
}

// 环境粒子（确定性：每帧由 t_ms 直接算出位置，无需状态数组，无残留）。
static void particles(int64_t t_ms, int n) {
    for (int i = 0; i < n; i++) {
        float ph = (float)i * 1.7f;
        float x = 6.0f + fmodf((float)i * 31.7f + 18.0f * sinf((float)t_ms * 0.0009f + ph), 116.0f);
        float y = fmodf((float)t_ms * (0.010f + 0.004f * (float)(i % 3)) + (float)i * 23.0f, 120.0f) - 8.0f;
        float tw = 0.5f + 0.5f * sinf((float)t_ms * 0.001f + ph);
        circle_aa((int)x, (int)y, 1.0f, C_HUD_CYAN, true, 0.15f + 0.25f * tw);
    }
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

// Draw UTF-8 text left-aligned at (x, y).
static void draw_text(int x, int y, const char *s, uint16_t color) {
    while (*s) {
        int cp = font_utf8_next(&s);
        if (cp < 0) break;
        const font_glyph_t *g = font_lookup((uint32_t)cp);
        if (!g) { x += FONT_GLYPH_H; continue; }
        draw_glyph(x, y, g, color);
        x += g->adv;
    }
}

// Draw UTF-8 text horizontally centered on cx, top row at y.
static void draw_text_centered(int cx, int y, const char *s, uint16_t color) {
    draw_text(cx - text_width(s) / 2, y, s, color);
}

// 整数倍放大文本（大计时器 HUD 用）。
static void draw_text_scaled(int x, int y, const char *s, uint16_t color, int scale) {
    while (*s) {
        int cp = font_utf8_next(&s);
        if (cp < 0) break;
        const font_glyph_t *g = font_lookup((uint32_t)cp);
        if (!g) { x += FONT_GLYPH_H * scale; continue; }
        int bpr = (g->w + 7) / 8;
        for (int row = 0; row < g->h; row++) {
            const uint8_t *r = g->data + row * bpr;
            for (int col = 0; col < g->w; col++) {
                if (r[col >> 3] & (0x80 >> (col & 7))) {
                    rect(x + col * scale, y + row * scale, scale, scale, color);
                }
            }
        }
        x += g->adv * scale;
    }
}

// ---- HUD 静态背景层（渐变 + 网格 + 扫描线 + 角括号） ----
// 只构建一次到 s_bg，每帧 memcpy 合成 → 无残留、CPU 渲染量低于旧版逐帧 bg_radial。
static void hud_chrome(void) {
    bg_radial(64, 60, C_HUD_BG_IN, C_HUD_BG_OUT);
    // 16px 网格
    for (int x = 16; x < W; x += 16) rect_alpha(x, 0, 1, H, C_HUD_CYAN, 10);
    for (int y = 16; y < H; y += 16) rect_alpha(0, y, W, 1, C_HUD_CYAN, 10);
    // 扫描线（每 3 行一条）
    for (int y = 0; y < H; y += 3) rect_alpha(0, y, W, 1, C_BLACK, 16);
    // 四角括号
    line_aa_a(2, 2, 11, 2, 2.0f, C_HUD_BLUE, 0.65f);
    line_aa_a(2, 2, 2, 11, 2.0f, C_HUD_BLUE, 0.65f);
    line_aa_a(W-3, 2, W-12, 2, 2.0f, C_HUD_BLUE, 0.65f);
    line_aa_a(W-3, 2, W-3, 11, 2.0f, C_HUD_BLUE, 0.65f);
    line_aa_a(2, H-3, 11, H-3, 2.0f, C_HUD_BLUE, 0.65f);
    line_aa_a(2, H-3, 2, H-12, 2.0f, C_HUD_BLUE, 0.65f);
    line_aa_a(W-3, H-3, W-12, H-3, 2.0f, C_HUD_BLUE, 0.65f);
    line_aa_a(W-3, H-3, W-3, H-12, 2.0f, C_HUD_BLUE, 0.65f);
}

// 构建背景缓存（一次性；无 s_bg 时退化：每帧重算）
static void ensure_bg(void) {
    if (s_bg_built) return;
    s_bg_built = true;
    if (s_bg) {
        uint8_t *saved = s_fb;
        s_fb = s_bg;
        hud_chrome();
        s_fb = saved;
    }
}

// 每帧起点：静态背景层进 fb
static void fb_copy(void) {
    if (s_bg) {
        memcpy(s_fb, s_bg, W * H * 2);
    } else {
        hud_chrome();
    }
}

// ---- Scenes ----
static void scene_idle(int64_t t_ms)
{
    fb_copy();
    particles(t_ms, 14);
    int cx = 64, cy = 58;
    float pulse = 0.5f + 0.5f * sinf((float)t_ms * 0.0105f);   // ~600ms 呼吸
    ring_aa(cx, cy, 23.0f + 1.5f * pulse, C_HUD_CYAN, 0.30f + 0.18f * pulse, 1.5f);
    ring_aa(cx, cy, 16.0f, C_HUD_CYAN, 0.20f, 1.2f);
    if (s_ble_connected) {
        circle_aa(cx, cy, 5.0f, C_HUD_OK, true, 1.0f);
        circle_aa(cx, cy, 9.0f, C_HUD_OK, false, 0.8f);
    } else {
        circle_aa(cx, cy, 5.0f, C_DOT_GRAY, true, 1.0f);
    }
    char buf[24];
    snprintf(buf, sizeof(buf), "S:%u", s_session);
    draw_text(6, 2, buf, C_HUD_TXT_DIM);
    draw_text(100, 2, "BLE", C_HUD_TXT_DIM);
    circle_aa(122, 10, 2.5f, s_ble_connected ? C_HUD_OK : C_DOT_GRAY, true, 1.0f);
    draw_text(6, 110, s_ble_connected ? "RDY" : "ADV", C_HUD_TXT_DIM);
    draw_text_centered(64, 86, s_ble_connected ? "就绪" : "未连接", C_HUD_TXT);
}

// VU 包络：目标来自真实麦克风电平 + 每柱增益曲线，attack 快 / decay 慢。
static float s_vu[7];
static void update_vu(int64_t t_ms)
{
    float base = (float)s_mic_level / 255.0f;
    for (int i = 0; i < 7; i++) {
        float tgt = base * (0.40f + 0.08f * (float)i)
                  + 0.05f * sinf((float)t_ms * 0.02f + (float)i * 1.7f);
        if (tgt > 1.0f) tgt = 1.0f;
        if (tgt < 0.0f) tgt = 0.0f;
        float k = (tgt > s_vu[i]) ? 0.5f : 0.08f;
        s_vu[i] += (tgt - s_vu[i]) * k;
    }
}

// 计时器格式：<10min → M:SS；≥10min → H:MM（大字号同宽）
static void format_timer(char *buf, size_t n, int64_t t_ms)
{
    int secs = (int)((t_ms - s_state_since_ms) / 1000);
    if (secs >= 3600) snprintf(buf, n, "%d:%02d", secs / 3600, (secs % 3600) / 60);
    else snprintf(buf, n, "%d:%02d", secs / 60, secs % 60);
}

static void scene_rec(int64_t t_ms)
{
    fb_copy();
    particles(t_ms, 10);
    int cx = 64, cy = 52;
    // 3 个扩张波环（400ms 间隔 / 1200ms 周期），红青交替
    for (int i = 0; i < 3; i++) {
        int age = (int)((t_ms - s_state_since_ms - i * 400) % 1200);
        if (age < 0) age += 1200;
        float p = (float)age / 1200.0f;
        ring_aa(cx, cy, 14.0f + p * 26.0f, (i % 2) ? C_HUD_CYAN : C_HUD_REC,
                (1.0f - p) * 0.5f, 1.6f);
    }
    // 大计时器（2x），未连接时替换为 未连接（VU 仍随真实声音动）
    char buf[16];
    if (s_ble_connected) {
        format_timer(buf, sizeof(buf), t_ms);
    } else {
        strcpy(buf, "未连接");
    }
    draw_text_scaled(cx - text_width(buf), 30, buf, C_HUD_CYAN, 2);
    // 真实电平 VU 7 条（右侧）
    update_vu(t_ms);
    for (int i = 0; i < 7; i++) {
        int bh = 8 + (int)(s_vu[i] * 42.0f);
        uint16_t c = (i == 6 && s_vu[i] > 0.9f) ? C_HUD_REC : C_HUD_CYAN;
        rect(103 + i * 3, 106 - bh, 2, bh, c);
    }
    // 读数
    draw_text(6, 2, "REC", C_HUD_REC);
    if (((t_ms / 200) % 2) == 0) circle_aa(46, 10, 2.5f, C_HUD_REC, true, 1.0f);
    snprintf(buf, sizeof(buf), "S:%u", s_session);
    draw_text(122 - text_width(buf), 2, buf, C_HUD_TXT_DIM);
    draw_text_centered(64, 110, "录音中", C_HUD_TXT);
}

static void scene_think(int64_t t_ms)
{
    fb_copy();
    particles(t_ms, 8);
    int cx = 64, cy = 52;
    // 静态琥珀环 + 800ms 周期声呐 ping
    ring_aa(cx, cy, 26.0f, C_HUD_AMBER, 0.30f, 1.5f);
    int age = (int)((t_ms - s_state_since_ms) % 800);
    float p = (float)age / 800.0f;
    ring_aa(cx, cy, 8.0f + p * 18.0f, C_HUD_AMBER, (1.0f - p) * 0.45f, 1.8f);
    // 6 轨道点 + 3 拖尾
    float base = (float)t_ms * 0.0022f;
    for (int i = 0; i < 6; i++) {
        float a = base + (float)i * (M_PI / 3.0f);
        circle_aa(cx + (int)(30.0f * cosf(a)), cy + (int)(30.0f * sinf(a)), 2.4f, C_HUD_AMBER, true, 1.0f);
    }
    for (int k = 1; k <= 3; k++) {
        float a = base - k * 0.32f;
        float al = 0.30f - k * 0.08f;
        if (al > 0.0f) circle_aa(cx + (int)(30.0f * cosf(a)), cy + (int)(30.0f * sinf(a)), 2.0f, C_HUD_AMBER, true, al);
    }
    // 15s 超时进度弧（纯视觉，超时逻辑在 main.c 不变）
    float frac = (float)(t_ms - s_state_since_ms) / (float)ASR_TIMEOUT_MS_DISPLAY;
    if (frac > 1.0f) frac = 1.0f;
    arc_aa(cx, cy, 34.0f, -M_PI / 2.0f, -M_PI / 2.0f + frac * 2.0f * M_PI, C_HUD_AMBER, 0.85f, 2.0f);
    // 读数
    char buf[24];
    snprintf(buf, sizeof(buf), "S:%u", s_session);
    draw_text(6, 2, buf, C_HUD_TXT_DIM);
    draw_text_centered(64, 88, "识别中", C_HUD_TXT);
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
    fb_copy();
    scan_wipe(t_ms);
    glitch_band(t_ms, 200, 240);
    glitch_band(t_ms, 480, 520);
    float s = pop_scale(t_ms);
    int cx = 64, cy = 54;
    hex_frame(cx, cy, 24.0f * s, C_HUD_OK, 0.9f, 2.0f);
    line_aa((int)(cx - 22*s), (int)(cy + 2*s), (int)(cx - 10*s), (int)(cy + 14*s), 3.5f, C_HUD_OK);
    line_aa((int)(cx - 10*s), (int)(cy + 14*s), (int)(cx + 22*s), (int)(cy - 14*s), 3.5f, C_HUD_OK);
    draw_text_centered(64, 88, "已复制", C_HUD_TXT);
}

static void scene_cancel(int64_t t_ms)
{
    fb_copy();
    scan_wipe(t_ms);
    glitch_band(t_ms, 200, 240);
    glitch_band(t_ms, 480, 520);
    float s = pop_scale(t_ms);
    int cx = 64, cy = 54;
    hex_frame(cx, cy, 24.0f * s, C_HUD_REC, 0.9f, 2.0f);
    line_aa((int)(cx - 20*s), (int)(cy - 20*s), (int)(cx + 20*s), (int)(cy + 20*s), 3.5f, C_HUD_REC);
    line_aa((int)(cx - 20*s), (int)(cy + 20*s), (int)(cx + 20*s), (int)(cy - 20*s), 3.5f, C_HUD_REC);
    draw_text_centered(64, 88, "已取消", C_HUD_TXT);
}

static void scene_error(int64_t t_ms)
{
    fb_copy();
    glitch_band(t_ms, 100, 140);
    glitch_band(t_ms, 300, 340);
    int phase = (int)((t_ms - s_state_since_ms) / 100) % 2;
    if (phase) {
        // dark overlay（5Hz 闪烁）
        for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) blend_px(x, y, C_BLACK, 150);
    }
    hex_frame(64, 54, 24.0f, C_HUD_ERR, 0.9f, 2.0f);
    rect(61, 42, 6, 16, C_HUD_ERR);
    circle_aa(64, 66, 3.0f, C_HUD_ERR, true, 1.0f);
    draw_text_centered(64, 90, "出错", C_HUD_TXT);
}

// ---- Backlight / screen power ----
// SPI is only ever touched by the anim task. The panel wake command (SLPOUT)
// is therefore deferred to the anim task, and GRAM writes are held off for
// the panel wake time after it: flushing during the 120ms wake window
// corrupts the address/GRAM state and leaves the screen garbled (subsequent
// frames never repair it).
static bool s_lcd_wake_pending = false;
static int64_t s_lcd_flush_ok_ms = 0;

// Non-blocking: must be safe to call from button task and BLE callback context.
static void bl_wake(void)
{
    if (s_bl == BL_OFF) {
        s_lcd_wake_pending = true;  // 0x11 is sent by the anim task
        s_woke_flash = true;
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
// 低功耗策略：IDLE 只在 EVT_SCENE（状态/BLE 变化）时渲染一次，其他时间任务
// 以 ≤250ms 周期醒来做背光检查 + LED 呼吸（无 SPI 流量）。
// REC/THINK/一次性场景：50ms（20fps，与旧版相同）。
// NOTE: always full-screen flush. Partial CASET/RASET windows were found to
// corrupt this GC9107 panel's GRAM (garbled screen that survives re-flush).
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

        switch (s) {
        case DISP_STATE_IDLE:
            if (must_render) { scene_idle(t_ms); flush(); }
            break;

        case DISP_STATE_RECORDING:
            scene_rec(t_ms); flush();
            delay_ms = 50;   // ~20 fps
            break;

        case DISP_STATE_THINKING:
            scene_think(t_ms); flush();
            delay_ms = 50;   // ~20 fps
            break;

        case DISP_STATE_CONFIRMED:
            scene_confirm(t_ms); flush();
            delay_ms = 50;
            if (t_ms - s_state_since_ms >= 800) display_set_state(DISP_STATE_IDLE);
            break;

        case DISP_STATE_CANCELLED:
            scene_cancel(t_ms); flush();
            delay_ms = 50;
            if (t_ms - s_state_since_ms >= 800) display_set_state(DISP_STATE_IDLE);
            break;

        case DISP_STATE_ERROR:
            scene_error(t_ms); flush();
            delay_ms = 50;
            if (t_ms - s_state_since_ms >= 800) display_set_state(DISP_STATE_IDLE);
            break;
        }

        led_update(s, t_ms);
        backlight_tick(t_ms);
    }
}

// ---- Full-screen flush (GC9107 partial windows are unreliable — see anim) ----
static void flush(void)
{
    spi_device_acquire_bus(s_spi, portMAX_DELAY);

    // CASET: full visible width
    spi_cmd_hold(0x2A, true);
    spi_data_hold((uint8_t[]){0x00,0x00,0x00,0x7F}, 4, true);
    // RASET: GC9107 has 160 rows of internal RAM; visible 128 rows
    // start at offset 32. Write to rows 32..159.
    spi_cmd_hold(0x2B, true);
    spi_data_hold((uint8_t[]){0x00,LCD_ROW_OFFSET,0x00,LCD_ROW_OFFSET+H-1}, 4, true);
    spi_cmd_hold(0x2C, true);

    // Pixel data in one burst, CS de-asserted after last byte
    spi_data_hold(s_fb, W * H * 2, false);

    spi_device_release_bus(s_spi);
}

// ---- API ----
esp_err_t display_init(void)
{
    // FB: aligned DMA memory (16-byte alignment for S3 cache/DMA)
    s_fb = heap_caps_aligned_alloc(16, W*H*2, MALLOC_CAP_DMA);
    if (!s_fb) {
        ESP_LOGE(TAG, "failed to allocate framebuffer");
        return ESP_ERR_NO_MEM;
    }
    // HUD 背景层缓存：内部 DMA RAM → PSRAM → 逐帧重算（永不硬失败）
    s_bg = heap_caps_aligned_alloc(16, W*H*2, MALLOC_CAP_DMA);
    if (!s_bg) s_bg = heap_caps_aligned_alloc(16, W*H*2, MALLOC_CAP_SPIRAM | MALLOC_CAP_DMA);
    if (s_bg) ESP_LOGI(TAG, "HUD bg cache allocated");
    else ESP_LOGW(TAG, "HUD bg cache unavailable — per-frame recompute");

    lp5562_init();
    led_init();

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

    ensure_bg();

    // Draw the initial idle scene immediately (before the anim task starts)
    clear_screen();
    scene_idle(esp_timer_get_time() / 1000);
    flush();

    // TEMP-REMOVE: 首次烧录观察 LP5562 通道映射（约 3.6s 启动延时），
    // 报告串口日志后删除并修正 LED_CH_R/G/B。
    led_channel_test();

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

void display_set_mic_level(uint8_t level) {
    s_mic_level = level;
}

void display_set_session(uint32_t session_id) {
    s_session = session_id;
}

void display_deinit(void) {
    if (s_anim) vTaskDelete(s_anim);
    if (s_bg) free(s_bg);
    if (s_fb) free(s_fb);
}
