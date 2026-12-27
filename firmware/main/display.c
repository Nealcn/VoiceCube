/* 显示驱动层 —— SPI/GC9107 初始化、LP5562 背光、整屏 flush、对外 API。
 *
 * 画面内容由 scene.c 编排，绘图原语在 render.c —— 这一层不画任何东西。
 */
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
#include "render.h"
#include "scene.h"
#include "board_config.h"

static const char *TAG = "display";

#define LCD_HOST        SPI3_HOST
#define PIN_SCLK        15
#define PIN_MOSI        21
#define PIN_CS          14
#define PIN_DC          42
#define PIN_RST         48
#define W               RENDER_W
#define H               RENDER_H
#define LCD_ROW_OFFSET  32   // GC9107 visible area starts at row 32 (160-row RAM)

// LP5562 I2C
#define I2C_SDA         45
#define I2C_SCL         0
#define LP5562_ADDR     0x30

// 帧率：光场是慢速流动，10~12fps 与 30fps 观感无差别，但 CPU 与 SPI
// 占用差 2~3 倍。录音期间音频链路要抢 CPU，低帧率是实打实的帮助。
// 背光变暗（30s 无操作）后进一步降到 3fps：此时屏幕几乎看不清，刷新整屏
// 的 32KB SPI 传输没有必要。
#define FPS_ACTIVE      12
#define FPS_IDLE        10
#define FPS_IDLE_DIM    3

// 调试：开机把每个场景导出一次为 PPM（仅此宏为 1 时生效）。
// 用来与 Python 参考渲染做逐像素对拍，验证整数实现与设计稿一致。
#ifndef VC_DISPLAY_PPM_DUMP
#define VC_DISPLAY_PPM_DUMP 0
#endif

static spi_device_handle_t s_spi = NULL;
static i2c_master_bus_handle_t s_i2c_bus = NULL;   // LP5562 bus handle (must outlive device)
static i2c_master_dev_handle_t s_lp5562 = NULL;
static disp_state_t s_state = DISP_STATE_IDLE;
static bool s_ble_connected = false;
static TaskHandle_t s_anim = NULL;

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
static int64_t s_state_since_ms = 0;      // 进入当前状态的时刻
static int64_t s_anim_ms = 0;             // 动画时钟（背光熄灭时冻结）
static int64_t s_last_anim_ms = 0;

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
    }
    if (s_lp5562) display_set_brightness(s_brightness);
    s_bl = BL_FULL;
}

static void activity_mark(void)
{
    s_last_activity_ms = esp_timer_get_time() / 1000;
}

// Called from the anim loop (≤100ms cadence); transitions dim → off.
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

// ---- Full-screen flush (GC9107 partial windows are unreliable) ----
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
    spi_data_hold(render_fb(), W * H * 2, false);

    spi_device_release_bus(s_spi);
}

// ---- 调试：PPM 导出 ----
#if VC_DISPLAY_PPM_DUMP
static const char B64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

/** @brief 写一帧为 base64 文本。
 *
 * 不能直接写二进制：控制台会把 \n 转成 \r\n，载荷里的 0x0A 字节会被
 * 改写，接收端就解析不出来了。base64 只含可打印字符，绕开这个问题。
 * 每帧 65536 个 base64 字符，接收端按 w*h*3 反解。
 */
static void ppm_dump(int scene_idx, int64_t t_ms)
{
    char hdr[64];
    int n = snprintf(hdr, sizeof(hdr), "PPMB64 %d %lld %d %d\n",
                     scene_idx, (long long)t_ms, W, H);
    fwrite(hdr, 1, n, stdout);

    uint8_t *fb = render_fb();
    uint8_t row[W * 3];
    char b64[W * 3 / 3 * 4 + 4];
    for (int y = 0; y < H; y++) {
        for (int x = 0; x < W; x++) {
            int i = y * W + x;
            uint16_t c = (uint16_t)((fb[i * 2] << 8) | fb[i * 2 + 1]);
            uint8_t r5 = (c >> 11) & 0x1F, g6 = (c >> 5) & 0x3F, b5 = c & 0x1F;
            row[x * 3 + 0] = (uint8_t)((r5 << 3) | (r5 >> 2));
            row[x * 3 + 1] = (uint8_t)((g6 << 2) | (g6 >> 4));
            row[x * 3 + 2] = (uint8_t)((b5 << 3) | (b5 >> 2));
        }
        int k = 0;
        for (int i = 0; i < W * 3; i += 3) {
            uint32_t v = ((uint32_t)row[i] << 16) | ((uint32_t)row[i + 1] << 8) | row[i + 2];
            b64[k++] = B64[(v >> 18) & 0x3F];
            b64[k++] = B64[(v >> 12) & 0x3F];
            b64[k++] = B64[(v >> 6) & 0x3F];
            b64[k++] = B64[v & 0x3F];
        }
        fwrite(b64, 1, k, stdout);
    }
    fwrite("\n", 1, 1, stdout);
    fflush(stdout);
}

static void ppm_dump_task(void *arg)
{
    (void)arg;
    vTaskDelay(pdMS_TO_TICKS(1500));   // 给开机日志一点时间
    // 静默其它日志：避免日志行插进 base64 大行里把帧数据弄坏
    esp_log_level_set("*", ESP_LOG_NONE);
    for (;;) {
        for (int phase = 0; phase < 2; phase++) {
            int64_t t = phase == 0 ? 0 : 400;   // 动画相位：验证呼吸/扩散等动效
            for (int i = 0; i < scene_count(); i++) {
                scene_render_index(i, t);
                ppm_dump(i, t);
                vTaskDelay(pdMS_TO_TICKS(80));
            }
        }
        vTaskDelay(pdMS_TO_TICKS(2000));
    }
}
#endif

// ---- Animation ----
// 光场是慢速流动，动画持续播放：活动状态 12fps、空闲 10fps。
// 背光熄灭时停止推帧（GRAM 内容保留），唤醒后从冻结处继续。
// NOTE: always full-screen flush. Partial CASET/RASET windows were found to
// corrupt this GC9107 panel's GRAM (garbled screen that survives re-flush).
static void anim(void *p)
{
    (void)p;
    int delay_ms = 1000 / FPS_IDLE;
    for (;;) {
        // 背光熄灭且空闲时彻底阻塞等事件（display_wake / display_set_state
        // 会设 EVT_SCENE 唤醒），不再每 100ms 超时空转醒一次。
        TickType_t tmo;
        if (s_bl == BL_OFF && s_state == DISP_STATE_IDLE) {
            tmo = portMAX_DELAY;
        } else {
            tmo = pdMS_TO_TICKS(delay_ms);
        }
        xEventGroupWaitBits(s_evt, EVT_SCENE, pdTRUE, pdFALSE, tmo);

        int64_t t_ms = esp_timer_get_time() / 1000;

        // Wake the panel from the anim task (the only SPI owner) and hold
        // off rendering until it is fully awake.
        if (s_lcd_wake_pending) {
            s_lcd_wake_pending = false;
            spi_cmd(0x11);              // SLPOUT — GRAM contents are preserved
            s_lcd_flush_ok_ms = t_ms + 120;
            delay_ms = 120;             // next iteration renders the fresh scene
            continue;
        }

        disp_state_t s = s_state;
        bool active = (s != DISP_STATE_IDLE);
        if (active) {
            delay_ms = 1000 / FPS_ACTIVE;
        } else if (s_bl == BL_DIM) {
            delay_ms = 1000 / FPS_IDLE_DIM;   // 变暗后降帧率省 SPI/CPU
        } else {
            delay_ms = 1000 / FPS_IDLE;
        }

        if (s_bl != BL_OFF) {
            // 动画时钟只在真正渲染时推进：背光熄灭期间冻结，唤醒后不会跳相位
            s_anim_ms += (t_ms - s_last_anim_ms);
            scene_render(s, s_ble_connected, s_anim_ms, s_state_since_ms);
            flush();
        }
        s_last_anim_ms = t_ms;

        // 一次性状态到期回 IDLE
        if (s == DISP_STATE_CONFIRMED || s == DISP_STATE_CANCELLED || s == DISP_STATE_ERROR) {
            if (t_ms - s_state_since_ms >= 800) display_set_state(DISP_STATE_IDLE);
        }

        backlight_tick(t_ms);
    }
}

// ---- API ----
esp_err_t display_init(void)
{
    ESP_RETURN_ON_ERROR(render_fb_alloc(), TAG, "fb");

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
    scene_init();

    lcd_init();

    // Draw the initial idle scene immediately (before the anim task starts)
    s_last_anim_ms = esp_timer_get_time() / 1000;
    scene_render(DISP_STATE_IDLE, s_ble_connected, s_anim_ms, s_state_since_ms);
    flush();

#if VC_DISPLAY_PPM_DUMP
    // 调试构建：只跑导出任务，不启动动画任务 —— 两者都会写帧缓冲，
    // 同时跑会在对拍时引入混合帧。
    (void)s_anim;
    xTaskCreate(ppm_dump_task, "ppmdump", 6144, NULL, 4, NULL);
    ESP_LOGI(TAG, "PPM dump mode");
#else
    xTaskCreate(anim, "disp", 8192, NULL, 5, &s_anim);   // 8K — cosf/sinf need stack
    ESP_LOGI(TAG, "Display ready");
#endif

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
    render_fb_free();
}
