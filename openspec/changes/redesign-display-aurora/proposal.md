# Proposal

## Why

设备端 0.85" GC9107 屏幕的现有视觉语言（径向渐变底 + 纯色图标 + 1bpp 硬切边文字）呈现廉价感，与「专业语音输入设备」的定位不符；同时 `bg_radial()` 每帧对 16384 个像素做浮点除法，是显示任务最大的 CPU 开销，录音状态只能跑到 20fps，在录音期间（I2S 采集 + Opus 编码 + BLE 通知同时进行）与音频链路抢 CPU。

## What Changes

- 视觉语言整体替换为「流体光晕」：由单色系高斯光斑组成的动态背景 + 极简符号 + 文字标签
- 六个状态各配一套低饱和单色系（就绪冷蓝 / 未连接暗蓝去饱和 / 录音红洋红 / 识别琥珀金 / 已复制青绿 / 出错暗红 / 已取消中性灰）
- 背景改为**实时光场合成**：整数运算 + 256 级衰减 LUT + Bayer 抖动，取代每帧的浮点径向渐变
- 字模从 1bpp 改为 8bpp alpha，消除文字边缘硬锯齿
- 动效改为慢速流动（约 8 秒一循环），帧率相应从 20fps 降到 10–12fps —— 因为运动慢，视觉无差别但 CPU 占用显著下降
- 「未连接」状态不再显示符号（无符号语义，也避免误导用户以为可以开始说话）
- 固件显示代码按 驱动 / 渲染原语 / 场景 三层拆分
- `IDLE` 从「渲染一次即停刷」改为持续播放光场动画 —— 这是需求层面的行为变化，不再是纯视觉调整

不涉及：BLE 协议、固件状态机语义、桌面端。

## Capabilities

### New Capabilities

- `display-visual-design`: 屏幕的视觉语言 —— 光场背景、低饱和单色状态配色、极简符号语言、动效节奏、文字排版与抗锯齿

### Modified Capabilities

- `firmware-display-power`: 「状态到显示的映射」的配色语义由「高饱和渐变」改为「低饱和单色光场」；「空闲停止刷新」改为「空闲持续播放低帧率动画」；新增「动画渲染预算」约束帧率与单帧 CPU 上限

## Impact

**代码**

- `firmware/main/display.c` → 拆分为 `display.c`（SPI/GC9107 驱动、LP5562 背光、整屏 flush、对外 API）、`render.c`（帧缓冲、绘图原语、衰减 LUT、抖动）、`scene.c`（光场合成器、六个场景、动画相位）
- `firmware/main/font.c` / `font.h` / `font_data.h` → 字模改 8bpp alpha（新增约 6.9KB flash，app 分区 4MB 余量充足）
- `tools/gen_font.py` → 输出 8bpp alpha 字模
- `firmware/main/CMakeLists.txt` → 增加新源文件
- `firmware/main/main.c` → 显示层对外 API 保持不变，预期无需改动
- `docs/design/mockups/` → 保留已生成的风格示意图作为设计依据

**风险与约束**

- GC9107 只支持整屏刷新（部分窗口刷新会破坏 GRAM 状态并导致不可恢复的花屏），新管线 MUST 保持整屏刷新
- 背光熄灭后的唤醒需要 SLPOUT + 120ms 等待才能安全写入，唤醒路径的行为 MUST NOT 改变
- 单帧 CPU 预算须在录音场景下实测验证（录音时 Opus 编码与 BLE 通知已占用相当 CPU）
