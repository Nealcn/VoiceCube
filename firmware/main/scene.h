#pragma once

#include <stdint.h>
#include <stdbool.h>

#include "display.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 场景层 —— 流体光场视觉语言。
 *
 * 每个应用状态对应一套低饱和单色系配色与一组高斯光斑，光斑按 8 秒周期
 * 缓慢漂移形成流动背景；其上叠加极简符号与状态文字。
 *
 * 渲染全程整数运算（径向衰减查 256 级 LUT），不使用逐像素浮点除法。
 * 本层不碰 SPI，也不认识 BLE —— 只负责往帧缓冲里画。
 */

/** @brief 初始化 LUT 等一次性资源 */
void scene_init(void);

/**
 * @brief 渲染一帧
 * @param state          当前应用状态
 * @param connected      BLE 是否已连接（决定就绪态显示记录圆环还是「未连接」）
 * @param t_ms           动画相位（毫秒，单调递增，用于光场漂移）
 * @param state_since_ms 进入当前状态的时刻（毫秒，用于一次性动画）
 */
void scene_render(disp_state_t state, bool connected, int64_t t_ms, int64_t state_since_ms);

/** @brief 场景总数（调试导出用） */
int scene_count(void);

/** @brief 按下标渲染场景 0..scene_count()-1（调试导出用） */
void scene_render_index(int idx, int64_t t_ms);

/** @brief 光场循环周期（毫秒） */
#define SCENE_DRIFT_PERIOD_MS 8000

#ifdef __cplusplus
}
#endif
