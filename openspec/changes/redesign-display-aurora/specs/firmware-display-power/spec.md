# Spec Delta

## MODIFIED Requirements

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

## REMOVED Requirements

### Requirement: 空闲停止刷新

**Reason**: 流体光场背景需要持续动画才能呈现流动效果，空闲时停止刷新会让背景冻结在某一帧，与新的视觉语言相悖。

**Migration**: 空闲状态改为持续播放低帧率动画（见新增的「空闲时的动画刷新」）；背光分级节能（30 秒变暗、60 秒熄灭）继续承担省电职责，熄灭后屏幕内容保留。

## ADDED Requirements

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
