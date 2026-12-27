/* 场景层 —— 流体光场背景 + 极简符号 + 状态文字。 */
#include <string.h>
#include <math.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846f
#endif

#include "esp_log.h"
#include "esp_timer.h"

#include "scene.h"
#include "render.h"
#include "display.h"

// 渲染耗时剖面日志：默认关闭（省串口输出与计时开销）。
// 排查性能时用 build_fw.py --prof 或 -DVC_DISPLAY_PROF=1 打开。
#ifndef VC_DISPLAY_PROF
#define VC_DISPLAY_PROF 0
#endif

#if VC_DISPLAY_PROF
static const char *TAG = "scene";
#endif

#define RGB565(r, g, b) ((((r) >> 3) << 11) | (((g) >> 2) << 5) | ((b) >> 3))

// ------------------------------------------------------------------
// 光场常量
// ------------------------------------------------------------------

// 径向衰减 LUT：索引 = (d2 * inv_r2) >> 16，inv_r2 = (255<<16)/r^2
// 用定点倒数而不是位移，才能让衰减在光斑半径处精确归零 —— 位移量化会
// 留下非零尾巴，表现为包围盒被硬切的矩形接缝。
//
// 包围盒四角的 d2 可达 2r²，归一化索引最大约 510，所以 LUT 开 512 项，
// 后 256 项恒为 0 —— 省掉内层循环里的 clamp。
#define FALL_N        512

// 底部压暗（scrim）：文字所在行压到 SCRIM_MIN，保证对比度
#define SCRIM_TOP     88
#define SCRIM_MIN     115
#define SCRIM_SPAN    (RENDER_H - SCRIM_TOP)

// 分带累加：整屏三通道累加需要 96KB，按 16 行一带只需 8KB（打包成 32 位）
#define BAND_H        16

// 光斑漂移幅度与周期
#define DRIFT_AMP_X   10.0f
#define DRIFT_AMP_Y   8.0f
#define DRIFT_PERIOD_MS  SCENE_DRIFT_PERIOD_MS

// ------------------------------------------------------------------
// 场景定义
// ------------------------------------------------------------------

typedef struct {
    int16_t bx, by;      // 基准位置
    int16_t r;           // 半径
    uint8_t level;       // 亮度级 0..255
    float   phase;       // 漂移相位（弧度）
} scene_blob_t;

typedef enum {
    SYM_NONE,        // 无符号
    SYM_RECORD,      // 记录圆环（就绪）
    SYM_BREATH,      // 同心环 + 亮核，随呼吸起伏（录音中）
    SYM_ORBIT,       // 同心环 + 环绕光点（识别中）
    SYM_BURST,       // 同心环 + 一次性扩散环（已复制）
    SYM_FLASH,       // 同心环 + 亮核，闪一次（出错）
} symbol_kind_t;

typedef struct {
    uint16_t     color;      // 主色 RGB565
    uint8_t      n_blobs;
    scene_blob_t blobs[3];
    const char  *label;
    symbol_kind_t symbol;
    bool         has_symbol;
} scene_def_t;

// 配色取自低饱和单色系：同状态内背景/符号/文字同色系，相邻状态色相拉开。
// level 是整数亮度级，与 Python 参考实现 docs/design/mockups/lightfield_ref.py
// 逐位一致，改动必须两边同步。
static const scene_def_t s_scenes[] = {
    // IDLE（已连接）：冷蓝
    { RGB565(0x3C, 0x6F, 0xD8), 3,
      { { 58, 50, 58, 255, 0.0f }, { 92, 88, 44, 140, 2.1f }, { 30, 92, 40, 102, 4.2f } },
      "就绪", SYM_RECORD, true },
    // IDLE（未连接）：暗蓝去饱和，无符号
    { RGB565(0x2E, 0x3A, 0x52), 2,
      { { 58, 52, 56, 178, 0.0f }, { 88, 90, 42, 89, 2.4f } },
      "未连接", SYM_NONE, false },
    // RECORDING：红洋红
    { RGB565(0xC8, 0x38, 0x4A), 3,
      { { 56, 46, 58, 255, 0.0f }, { 94, 86, 46, 153, 2.0f }, { 34, 90, 42, 115, 4.1f } },
      "录音中", SYM_BREATH, true },
    // THINKING：琥珀金
    { RGB565(0xD8, 0xA8, 0x3C), 3,
      { { 64, 56, 50, 242, 0.0f }, { 40, 40, 40, 140, 2.2f }, { 88, 76, 42, 127, 4.3f } },
      "识别中", SYM_ORBIT, true },
    // CONFIRMED：青绿
    { RGB565(0x3C, 0xB8, 0x7A), 3,
      { { 62, 50, 56, 242, 0.0f }, { 36, 84, 42, 140, 2.1f }, { 92, 40, 40, 115, 4.2f } },
      "已复制", SYM_BURST, true },
    // CANCELLED：中性灰
    { RGB565(0x4A, 0x4E, 0x58), 2,
      { { 62, 54, 52, 178, 0.0f }, { 88, 86, 40, 89, 2.4f } },
      "已取消", SYM_NONE, false },
    // ERROR：暗红
    { RGB565(0x8E, 0x24, 0x30), 2,
      { { 64, 52, 50, 217, 0.0f }, { 90, 88, 40, 115, 2.5f } },
      "出错", SYM_FLASH, true },
};

#define SCENE_COUNT (sizeof(s_scenes) / sizeof(s_scenes[0]))

// 状态 -> 场景下标
static const uint8_t s_map_disp[6] = {
    /* IDLE      */ 0,
    /* RECORDING */ 2,
    /* THINKING  */ 3,
    /* CONFIRMED */ 4,
    /* CANCELLED */ 5,
    /* ERROR     */ 6,
};

// ------------------------------------------------------------------
// LUT
// ------------------------------------------------------------------

static uint8_t s_falloff[FALL_N];    // 径向衰减（后 256 项恒 0）
static uint8_t s_scrim[RENDER_H];    // 底部压暗权重
// 分带累加器：每像素一个 32 位字，R/G/B 各占 10 位（每通道最大 765 < 1024，
// 不会跨字段进位）。相比三个 uint16 数组，内层循环从 3 读 3 写变成 1 读 1 写。
static uint32_t s_acc[BAND_H * RENDER_W];

void scene_init(void)
{
    // 径向衰减：255*(1-i/255)^2；超出半径的索引（256..511）保持 0
    for (int i = 0; i < 256; i++) {
        int v = 255 - i;
        s_falloff[i] = (uint8_t)((v * v + 127) / 255);
    }
    memset(s_falloff + 256, 0, FALL_N - 256);
    // 底部压暗：从 255 线性降到 SCRIM_MIN
    for (int y = 0; y < RENDER_H; y++) {
        if (y < SCRIM_TOP) {
            s_scrim[y] = 255;
        } else {
            int t = y - SCRIM_TOP;
            s_scrim[y] = (uint8_t)(255 - ((255 - SCRIM_MIN) * t + (SCRIM_SPAN - 1) / 2) / (SCRIM_SPAN - 1));
        }
    }
}

// ------------------------------------------------------------------
// 光场合成
// ------------------------------------------------------------------

/** @brief 按时间算出光斑的漂移后位置 */
static void blob_pos(const scene_blob_t *bl, int64_t t_ms, int *bx, int *by)
{
    // 对周期取模：保证 t 与 t+8000 严格相同（否则浮点误差会让两帧差 1px），
    // 也避免长时间运行后 sinf 的参数过大导致精度下降。
    t_ms %= DRIFT_PERIOD_MS;
    float w = 2.0f * M_PI / (float)DRIFT_PERIOD_MS;
    float ax = DRIFT_AMP_X * sinf(w * (float)t_ms + bl->phase);
    float ay = DRIFT_AMP_Y * cosf(w * (float)t_ms + bl->phase * 1.3f);
    *bx = bl->bx + (int)lroundf(ax);
    *by = bl->by + (int)lroundf(ay);
}

/**
 * @brief 把一带累加结果输出到帧缓冲（scrim + 抖动 + clamp + RGB565）
 *
 * 单独成函数（noinline）：和累加循环放一起时寄存器不够用，编译器会大量
 * 溢栈（实测多花 2ms）。
 */
static __attribute__((noinline)) void light_output_band(int band, int bh)
{
    uint8_t *fb = render_fb();
    for (int y = band; y < band + bh; y++) {
        int sw = s_scrim[y];
        uint8_t *p = fb + y * RENDER_W * 2;
        const uint32_t *a = &s_acc[(y - band) * RENDER_W];
        const uint8_t *brow = &render_bayer[(y & 3) << 2];
        // Bayer 模式每 4 像素重复一次：把 4 个抖动值提到行循环外，
        // 每 4 像素展开（省掉逐像素的取模与查表）。
        int d0 = (int)brow[0] - 8, d1 = (int)brow[1] - 8;
        int d2 = (int)brow[2] - 8, d3 = (int)brow[3] - 8;
#define OUT_PIXEL(D) do { \
            uint32_t v = *a; \
            int r = (int)(v & 0x3FF) + (D); \
            int g = (int)((v >> 10) & 0x3FF) + (D); \
            int b = (int)((v >> 20) & 0x3FF) + (D); \
            if (r < 0) r = 0; \
            if (g < 0) g = 0; \
            if (b < 0) b = 0; \
            r = (r * sw) >> 8; \
            g = (g * sw) >> 8; \
            b = (b * sw) >> 8; \
            if (r > 255) r = 255; \
            if (g > 255) g = 255; \
            if (b > 255) b = 255; \
            uint16_t c = RGB565(r, g, b); \
            p[0] = (uint8_t)(c >> 8); \
            p[1] = (uint8_t)(c & 0xFF); \
            a++; \
            p += 2; \
        } while (0)
        for (int x = 0; x < RENDER_W; x += 4) {
            OUT_PIXEL(d0);
            OUT_PIXEL(d1);
            OUT_PIXEL(d2);
            OUT_PIXEL(d3);
        }
#undef OUT_PIXEL
    }
}

/**
 * @brief 合成整屏光场背景（整数运算）
 *
 * 逐带累加：每个 16 行一带先把三个通道清零，把所有光斑的贡献累加进去，
 * 再统一施加 scrim、Bayer 抖动、clamp 并收成 RGB565 写进帧缓冲。
 */
#if VC_DISPLAY_PROF
static int64_t s_ld_acc_us = 0, s_ld_out_us = 0;
#endif

static __attribute__((noinline)) void light_field(const scene_def_t *sc, int64_t t_ms)
{
#if VC_DISPLAY_PROF
    s_ld_acc_us = 0; s_ld_out_us = 0;
#endif
    uint8_t cr = (uint8_t)((((sc->color >> 11) & 0x1F) << 3) | (((sc->color >> 11) & 0x1F) >> 2));
    uint8_t cg = (uint8_t)((((sc->color >> 5) & 0x3F) << 2) | (((sc->color >> 5) & 0x3F) >> 4));
    uint8_t cb = (uint8_t)(((sc->color & 0x1F) << 3) | ((sc->color & 0x1F) >> 2));

    for (int band = 0; band < RENDER_H; band += BAND_H) {
        int bh = (band + BAND_H <= RENDER_H) ? BAND_H : (RENDER_H - band);
        memset(s_acc, 0, bh * RENDER_W * sizeof(uint32_t));
#if VC_DISPLAY_PROF
        int64_t tb0 = esp_timer_get_time();
#endif

        for (int bi = 0; bi < sc->n_blobs; bi++) {
            const scene_blob_t *bl = &sc->blobs[bi];
            int bx, by;
            blob_pos(bl, t_ms, &bx, &by);

            uint32_t inv_r2 = (255u << 16) / (uint32_t)(bl->r * bl->r);
            int ir = (cr * bl->level) >> 8;
            int ig = (cg * bl->level) >> 8;
            int ib = (cb * bl->level) >> 8;

            int x0 = bx - bl->r; if (x0 < 0) x0 = 0;
            int x1 = bx + bl->r; if (x1 > RENDER_W - 1) x1 = RENDER_W - 1;
            int y0 = by - bl->r; if (y0 < band) y0 = band;
            int y1 = by + bl->r; if (y1 > band + bh - 1) y1 = band + bh - 1;
            if (x0 > x1 || y0 > y1) continue;

            int r2 = bl->r * bl->r;
            for (int y = y0; y <= y1; y++) {
                int dy = y - by;
                int rem = r2 - dy * dy;
                if (rem < 0) continue;
                // 只遍历圆内弦长：包围盒四角约 21.5% 的像素 d2 > r²，
                // 衰减索引落在全零区（idx ≥ 255 时恒 0），跳过不改变结果。
                int hw = (int)sqrtf((float)rem);
                int sx0 = bx - hw; if (sx0 < x0) sx0 = x0;
                int sx1 = bx + hw; if (sx1 > x1) sx1 = x1;
                if (sx0 > sx1) continue;
                int dx = sx0 - bx;
                int d2 = dx * dx + dy * dy;
                // (x+1-bx)^2 = (x-bx)^2 + 2*(x-bx) + 1，靠近中心时 d2 递减
                int step = 1 + 2 * dx;
                int row = (y - band) * RENDER_W;
                const uint8_t *fall = s_falloff;
                for (int x = sx0; x <= sx1; x++) {
                    // idx 最大约 510，LUT 有 512 项，无需 clamp
                    int a = fall[(d2 * inv_r2) >> 16];
                    // 三个通道各占 10 位打包进一个 32 位字：只做 1 次读改写。
                    uint32_t inc = (uint32_t)((ir * a) >> 8)
                                 | ((uint32_t)((ig * a) >> 8) << 10)
                                 | ((uint32_t)((ib * a) >> 8) << 20);
                    s_acc[row + x] += inc;
                    d2 += step;
                    step += 2;
                }
            }
        }

#if VC_DISPLAY_PROF
        int64_t tb1 = esp_timer_get_time();
        s_ld_acc_us += tb1 - tb0;
#endif

        light_output_band(band, bh);
#if VC_DISPLAY_PROF
        s_ld_out_us += esp_timer_get_time() - tb1;
#endif
    }
}

// ------------------------------------------------------------------
// 符号
// ------------------------------------------------------------------

#define SYM_CX 64
#define SYM_CY 50

/** @brief 亮核（符号中心） */
static void sym_core(int cx, int cy, float r, uint16_t c, int alpha)
{
    render_circle_aa(cx, cy, r, c, true, alpha / 255.0f);
}

static void symbol_record(int64_t t_ms, uint16_t fg)
{
    (void)t_ms;
    // 记录圆环 + 中心点：提示「按住说话」
    render_ring_aa(SYM_CX, SYM_CY, 17.0f, fg, 0.85f, 1.4f);
    sym_core(SYM_CX, SYM_CY, 4.0f, fg, 255);
}

static void symbol_breath(int64_t t_ms, uint16_t fg)
{
    // 同心环随呼吸起伏：周期 4 秒（光场周期的整数分频）
    float w = 2.0f * M_PI / 4000.0f;
    float s = 0.5f + 0.5f * sinf(w * (float)t_ms);
    float r1 = 13.0f + 2.5f * s;
    float r2 = 20.0f + 3.5f * s;
    render_ring_aa(SYM_CX, SYM_CY, r1, fg, 0.75f, 1.3f);
    render_ring_aa(SYM_CX, SYM_CY, r2, fg, 0.35f, 1.1f);
    sym_core(SYM_CX, SYM_CY, 4.0f + 1.2f * s, fg, 255);
}

static void symbol_orbit(int64_t t_ms, uint16_t fg)
{
    // 同心环 + 环绕光点：识别中表示「正在处理」
    render_ring_aa(SYM_CX, SYM_CY, 15.0f, fg, 0.45f, 1.1f);
    float w = 2.0f * M_PI / 2600.0f;
    for (int i = 0; i < 3; i++) {
        float a = w * (float)t_ms + (float)i * (M_PI * 2.0f / 3.0f);
        int sx = SYM_CX + (int)(22.0f * cosf(a));
        int sy = SYM_CY + (int)(22.0f * sinf(a));
        render_circle_aa(sx, sy, 2.6f, fg, true, 1.0f);
    }
    sym_core(SYM_CX, SYM_CY, 4.0f, fg, 255);
}

static void symbol_burst(int64_t t_ms, uint64_t state_since_ms, uint16_t fg)
{
    // 一次性扩散环 + 同心环：确认反馈
    float p = (float)(t_ms - (int64_t)state_since_ms) / 800.0f;
    if (p > 1.0f) p = 1.0f;
    if (p < 0.0f) p = 0.0f;
    render_ring_aa(SYM_CX, SYM_CY, 14.0f + p * 26.0f, fg, (1.0f - p) * 0.5f, 1.6f);
    render_ring_aa(SYM_CX, SYM_CY, 15.0f, fg, 0.7f, 1.3f);
    sym_core(SYM_CX, SYM_CY, 4.5f, fg, 255);
}

static void symbol_flash(int64_t t_ms, uint64_t state_since_ms, uint16_t fg)
{
    // 亮核闪一次：出错提示
    float p = (float)(t_ms - (int64_t)state_since_ms) / 800.0f;
    int alpha = 255;
    if (p < 0.25f) {
        alpha = (int)(255.0f * (1.0f - p / 0.25f));
    } else if (p > 0.5f && p < 0.75f) {
        alpha = (int)(255.0f * (1.0f - (p - 0.5f) / 0.25f));
    }
    render_ring_aa(SYM_CX, SYM_CY, 16.0f, fg, 0.5f, 1.2f);
    sym_core(SYM_CX, SYM_CY, 5.0f, fg, alpha);
}

// ------------------------------------------------------------------
// 入口
// ------------------------------------------------------------------

/** @brief 渲染一个场景定义（光场 + 符号 + 文字） */
static void render_scene_def(const scene_def_t *sc, int64_t t_ms, int64_t state_since_ms)
{
#if VC_DISPLAY_PROF
    int64_t t0 = esp_timer_get_time();
#endif
    light_field(sc, t_ms);
#if VC_DISPLAY_PROF
    int64_t t1 = esp_timer_get_time();
#endif

    // 符号与文字取同色系的高亮版本
    uint16_t fg = RGB565(0xF0, 0xF4, 0xFA);

#if VC_DISPLAY_PROF
    int64_t ts0 = esp_timer_get_time();
#endif
    if (sc->has_symbol) {
        switch (sc->symbol) {
        case SYM_RECORD: symbol_record(t_ms, fg); break;
        case SYM_BREATH: symbol_breath(t_ms, fg); break;
        case SYM_ORBIT:  symbol_orbit(t_ms, fg); break;
        case SYM_BURST:  symbol_burst(t_ms, state_since_ms, fg); break;
        case SYM_FLASH:  symbol_flash(t_ms, state_since_ms, fg); break;
        default: break;
        }
    }
#if VC_DISPLAY_PROF
    int64_t ts1 = esp_timer_get_time();
#endif

    render_text_centered(RENDER_W / 2, 96, sc->label, fg);
#if VC_DISPLAY_PROF
    int64_t t2 = esp_timer_get_time();
    static uint32_t s_dbg_cnt = 0;
    s_dbg_cnt++;
    // 30 帧一次：空闲 10fps 时 3 秒一条，变暗 3fps 时 10 秒一条 —— 间隔本身
    // 就是帧率的直接观测；120 帧的间隔在变暗窗口里根本凑不满一条。
    if (s_dbg_cnt <= 2 || (s_dbg_cnt % 30) == 0) {
        ESP_LOGI(TAG, "prof[%lu]: light=%lld us acc=%lld out=%lld sym=%lld text=%lld", (unsigned long)s_dbg_cnt,
                 (long long)(t1 - t0), (long long)s_ld_acc_us, (long long)s_ld_out_us,
                 (long long)(ts1 - ts0), (long long)(t2 - ts1));
    }
#endif
}

void scene_render(disp_state_t state, bool connected, int64_t t_ms, int64_t state_since_ms)
{
    uint8_t idx;
    if (state == DISP_STATE_IDLE && !connected) {
        idx = 1;   // 未连接
    } else {
        idx = s_map_disp[state];
    }

#if VC_DISPLAY_PROF
    int64_t t0 = esp_timer_get_time();
    render_scene_def(&s_scenes[idx], t_ms, state_since_ms);
    int64_t cost = esp_timer_get_time() - t0;
    if (cost > 5000) {   // 超预算才打印
        ESP_LOGI(TAG, "scene render SLOW %lld us", (long long)cost);
    }
#else
    render_scene_def(&s_scenes[idx], t_ms, state_since_ms);
#endif
}

int scene_count(void)
{
    return (int)SCENE_COUNT;
}

void scene_render_index(int idx, int64_t t_ms)
{
    if (idx < 0 || idx >= (int)SCENE_COUNT) return;
    render_scene_def(&s_scenes[idx], t_ms, t_ms);
}
