# firmware-power-management Specification

## Purpose

定义固件在空闲与待机状态下的省电行为：显示刷新降载、ES8311 音频 codec 待机断电、BLE 空闲连接间隔放宽、任务空闲唤醒收敛，以及默认不输出调试日志。

## Requirements

### Requirement: 变暗后降低刷新帧率

系统 SHALL 在背光处于变暗档且应用状态为空闲（IDLE）时以低于正常空闲帧率的帧率刷新屏幕（3fps）。背光恢复全亮、或进入活动状态时 SHALL 恢复原帧率。

#### Scenario: 变暗后降到 3fps

- **WHEN** 设备空闲且背光从全亮进入变暗档
- **THEN** 显示刷新帧率 SHALL 由 10fps 降到 3fps

#### Scenario: 唤醒后恢复 10fps

- **WHEN** 设备从变暗档被唤醒回到全亮
- **THEN** 显示刷新帧率 SHALL 回到 10fps

#### Scenario: 活动状态不受影响

- **WHEN** 设备处于录音中 / 识别中等活动状态
- **THEN** 帧率 SHALL 保持 12fps，不因背光档位变化而降低

### Requirement: 背光熄灭后停止唤醒

系统 SHALL 在背光熄灭且应用状态为空闲（IDLE）时让显示任务阻塞等待事件，不再周期性超时唤醒。任何唤醒事件（按键、连接变化、状态变化）SHALL 立即恢复处理。

#### Scenario: 熄灭后无周期唤醒

- **WHEN** 背光已熄灭且设备处于 IDLE
- **THEN** 显示任务 MUST NOT 周期性超时唤醒，MUST 阻塞等待事件

#### Scenario: 唤醒事件立即恢复

- **WHEN** 背光熄灭期间用户按下按键
- **THEN** 显示任务 SHALL 立即被事件唤醒并恢复渲染，画面 MUST NOT 花屏

### Requirement: ES8311 待机断电

系统 SHALL 在未录音时关闭 ES8311 的 ADC / 麦克风偏压；SHALL 在录音开始时先给 codec 上电并等待稳定后再开始采集。

#### Scenario: 不录音时断电

- **WHEN** 设备处于空闲（未在采集）
- **THEN** ES8311 的 ADC 与麦克风偏压 SHALL 处于关闭状态

#### Scenario: 录音前上电

- **WHEN** 用户按下按键开始录音
- **THEN** 系统 SHALL 先上电 ES8311（恢复 ADC / PGA / 麦偏压 / power on）并等待稳定后再允许采集

#### Scenario: 首帧音频有效

- **WHEN** 录音开始后采集第一批 PCM 样本
- **THEN** 首帧 PCM SHALL 非全零（麦克风信号已就绪），录音链路 MUST NOT 出现 Opus 编码错误

### Requirement: BLE 空闲连接间隔放宽

系统 SHALL 在 BLE 已连接且空闲 60 秒后请求把连接间隔放宽到 60–100ms，且 latency MUST 保持为 0、supervision timeout 保持不变。任何按键或状态离开空闲时 SHALL 立即恢复快速连接间隔（15–30ms）。广播参数 MUST NOT 被修改。

#### Scenario: 空闲 60s 后放宽

- **WHEN** BLE 已连接且设备空闲满 60 秒
- **THEN** 系统 SHALL 请求连接间隔 60–100ms（latency 0），MUST NOT 请求非零 latency

#### Scenario: 按键时恢复快速参数

- **WHEN** 用户按下按键开始录音（或状态离开空闲）
- **THEN** 系统 SHALL 立即请求恢复 15–30ms 的快速连接间隔

#### Scenario: 广播不变

- **WHEN** 设备未连接并广播
- **THEN** 广播间隔 SHALL 保持 100–125ms 快速广播，重连速度 MUST NOT 因本要求而变慢

#### Scenario: 断开重连后参数正确

- **WHEN** 连接断开并重新连接
- **THEN** 系统 SHALL 重新下发快速连接参数，重连后空闲计时 SHALL 重新开始

### Requirement: 空闲任务唤醒收敛

系统 SHALL 在未录音时让麦克风读任务阻塞等待通知，不再周期性轮询；录音开始时 SHALL 通过任务通知唤醒读任务。

#### Scenario: 读任务空闲阻塞

- **WHEN** 设备处于空闲且未录音
- **THEN** 麦克风读任务 MUST NOT 每 100ms 轮询唤醒，SHALL 阻塞等待通知

#### Scenario: 开始录音时唤醒

- **WHEN** 录音开始
- **THEN** 系统 SHALL 通知读任务立即进入采集

### Requirement: 默认关闭渲染剖面日志

系统 SHALL 默认不输出每帧渲染剖面日志（`prof` / `SLOW`）；只有在显式开启调试开关（`VC_DISPLAY_PROF` / `--prof`）时才输出。

#### Scenario: 默认固件无剖面日志

- **WHEN** 使用默认构建烧录固件并运行
- **THEN** 串口 MUST NOT 输出周期性的 `prof` 或 `SLOW` 日志

#### Scenario: 调试开关可开启

- **WHEN** 使用 `--prof` 构建并运行
- **THEN** 串口 SHALL 周期性输出渲染剖面日志
