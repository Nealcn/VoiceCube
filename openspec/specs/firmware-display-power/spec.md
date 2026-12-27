# firmware-display-power Specification

## Purpose

定义设备端 0.85" GC9107 LCD 的显示契约：各状态的颜色与图形语义，以及为延长 USB 供电设备的续航而采用的刷新与背光节能策略。

## Requirements

### Requirement: 状态到显示的映射

系统 SHALL 为每个应用状态提供确定的显示呈现：每个状态使用一套低饱和单色系配色，背景为该色系的流体光场，符号与文字取自同一色系；未连接状态只显示背景与文字，不显示符号。

#### Scenario: 就绪与未连接的区分

- **WHEN** 设备已连接且处于 `IDLE`
- **THEN** 屏幕 SHALL 呈就绪色系的光场背景，并显示记录圆环与「就绪」
- **WHEN** 设备未连接
- **THEN** 屏幕 SHALL 呈未连接色系的光场背景，显示「未连接」且 MUST NOT 显示任何符号

#### Scenario: 录音中显示声波

- **WHEN** 设备处于 `RECORDING`
- **THEN** 屏幕 SHALL 呈录音色系的光场背景，并显示随呼吸起伏的同心环符号（声波）与「录音中」文字，MUST NOT 包含音频电平条、麦克风图形或时长计时

#### Scenario: 识别中与已确认

- **WHEN** 设备处于 `WAITING_ASR`
- **THEN** 屏幕 SHALL 呈识别色系的光场背景，并显示识别符号与「识别中」
- **WHEN** 设备处于 `COMPLETE`
- **THEN** 屏幕 SHALL 呈已复制色系的光场背景，并显示确认符号与「已复制」

### Requirement: 仅整屏刷新

系统 SHALL 只进行整屏刷新，MUST NOT 使用部分窗口刷新（CASET/RASET 窗口 + 局部 RAMWR）。

#### Scenario: 局部刷新导致花屏

- **WHEN** 系统尝试只刷新屏幕的一部分区域
- **THEN** 该刷新方式 MUST NOT 被使用，因为 GC9107 的 GRAM 状态会被破坏且坏状态跨帧残留，导致整屏花屏且后续整屏刷新无法恢复

#### Scenario: 动画逐帧整屏刷新

- **WHEN** 设备渲染动画（录音声波、识别中旋转点）
- **THEN** 系统 SHALL 每帧渲染完整帧缓冲后整屏刷新

### Requirement: 背光分级节能

系统 SHALL 在无操作时分级降低背光亮度：30 秒无操作降至 10%，60 秒后完全熄灭但保留画面内容；任意按键、连接状态变化或收到真实控制消息 SHALL 立即唤醒。

#### Scenario: 背光熄灭后被唤醒

- **WHEN** 背光已熄灭且用户按下按钮
- **THEN** 设备 SHALL 立即恢复背光并重绘当前状态的完整画面，画面 MUST NOT 出现花屏

#### Scenario: 保活消息不唤醒

- **WHEN** 桌面端周期性地发送保活探测消息且设备处于背光熄灭状态
- **THEN** 设备 MUST NOT 因此唤醒背光

### Requirement: 音频时钟稳定性

系统 SHALL 关闭动态频率缩放（DFS），使 APB 时钟保持恒定，以避免以 BCLK 作为时钟源的 ES8311 codec PLL 失锁。

#### Scenario: 空闲降频导致麦克风静音

- **WHEN** 系统启用 DFS 使空闲时 APB 降到 40MHz
- **THEN** ES8311 的 BCLK 频率随之变化导致 PLL 失锁，ADC 持续输出数字零，识别永远返回空文本；因此系统 MUST 保持 CPU 固定 240MHz

#### Scenario: 录音期间保持主频

- **WHEN** 设备处于 `RECORDING`
- **THEN** 系统 SHALL 持有电源管理锁以阻止降频与轻睡眠，MUST NOT 因省电策略导致采集异常

### Requirement: 空闲时的动画刷新

系统 SHALL 在设备空闲（`IDLE`）时以低帧率持续播放光场动画，该帧率 SHALL 明显低于活动状态的帧率。任何状态变化 SHALL 立即切换到新状态对应的场景与帧率。

#### Scenario: 待机持续播放低帧率动画

- **WHEN** 设备处于 `IDLE` 且无状态变化
- **THEN** 系统 SHALL 以低帧率持续重绘并整屏刷新，刷新频率 MUST 低于录音与识别状态的帧率

#### Scenario: 状态变化立即切换

- **WHEN** 设备从 `IDLE` 切换到 `RECORDING`
- **THEN** 系统 SHALL 立即按活动状态的帧率渲染新场景，MUST NOT 等到下一次空闲刷新周期

#### Scenario: 背光熄灭时停止刷新

- **WHEN** 背光已熄灭且设备处于 `IDLE`
- **THEN** 系统 MUST NOT 继续向屏幕推送帧，MUST 等待唤醒事件后再恢复刷新

### Requirement: 动画渲染预算

显示任务的单帧渲染与刷新耗时 SHALL 保持在可预期范围内，使显示任务在录音期间的 CPU 占用明显低于改造前。显示任务的帧率 SHALL 随应用状态调整，且 MUST NOT 影响音频采集与 Opus 编码的实时性。

#### Scenario: 录音期间不抢占音频链路

- **WHEN** 设备处于 `RECORDING` 且同时进行 I2S 采集与 Opus 编码
- **THEN** 显示任务 MUST NOT 导致音频丢帧、编码异常或设备复位

#### Scenario: 帧率随状态调整

- **WHEN** 设备从 `RECORDING` 回到 `IDLE`
- **THEN** 刷新帧率 SHALL 相应降低

#### Scenario: 渲染耗时可预期

- **WHEN** 显示任务连续渲染光场背景
- **THEN** 单帧渲染 SHALL 主要由整数运算构成，MUST NOT 出现逐像素浮点除法等高开销操作
