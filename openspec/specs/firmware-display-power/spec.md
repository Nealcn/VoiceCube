# firmware-display-power Specification

## Purpose

定义设备端 0.85" GC9107 LCD 的显示契约：各状态的颜色与图形语义，以及为延长 USB 供电设备的续航而采用的刷新与背光节能策略。

## Requirements

### Requirement: 状态到显示的映射

系统 SHALL 为每个应用状态提供确定的显示呈现：就绪为蓝色渐变，未连接为暗色按钮的蓝色渐变，录音中为红色渐变，识别中为黄色渐变，已确认为绿色渐变，出错为红色提示。

#### Scenario: 就绪与未连接的区分

- **WHEN** 设备已连接且处于 `IDLE`
- **THEN** 屏幕 SHALL 呈蓝色渐变并显示绿色录音按钮
- **WHEN** 设备未连接
- **THEN** 屏幕 SHALL 呈蓝色渐变但按钮为暗色，并显示「未连接」

#### Scenario: 录音中显示声波

- **WHEN** 设备处于 `RECORDING`
- **THEN** 屏幕 SHALL 呈红色渐变，并显示麦克风、声波环、EQ 与计时

#### Scenario: 识别中与已确认

- **WHEN** 设备处于 `WAITING_ASR`
- **THEN** 屏幕 SHALL 呈黄色渐变并显示旋转轨道点
- **WHEN** 设备处于 `COMPLETE`
- **THEN** 屏幕 SHALL 呈绿色渐变并显示对勾

### Requirement: 仅整屏刷新

系统 SHALL 只进行整屏刷新，MUST NOT 使用部分窗口刷新（CASET/RASET 窗口 + 局部 RAMWR）。

#### Scenario: 局部刷新导致花屏

- **WHEN** 系统尝试只刷新屏幕的一部分区域
- **THEN** 该刷新方式 MUST NOT 被使用，因为 GC9107 的 GRAM 状态会被破坏且坏状态跨帧残留，导致整屏花屏且后续整屏刷新无法恢复

#### Scenario: 动画逐帧整屏刷新

- **WHEN** 设备渲染动画（录音声波、识别中旋转点）
- **THEN** 系统 SHALL 每帧渲染完整帧缓冲后整屏刷新

### Requirement: 空闲停止刷新

系统 SHALL 在设备空闲（`IDLE`）时只渲染一次画面后停止刷新循环，以此替代局部刷新来实现省电。

#### Scenario: 待机不刷屏

- **WHEN** 设备处于 `IDLE` 且无状态变化
- **THEN** 系统 MUST NOT 继续逐帧刷新屏幕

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
