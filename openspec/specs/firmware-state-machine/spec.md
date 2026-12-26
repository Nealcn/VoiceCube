# firmware-state-machine Specification

## Purpose

定义 VoiceCube 固件的状态机与按键语义：从上电广播、待机、录音、等待识别到完成确认的完整流转，以及取消、断连与超时等异常路径的收敛行为。

## Requirements

### Requirement: 状态集合与流转

系统 SHALL 维护五个应用状态：`ADVERTISING`（广播中，未连接）、`IDLE`（已连接就绪）、`RECORDING`（录音中）、`WAITING_ASR`（音频已发出，等待识别结果）、`COMPLETE`（已收到识别结果，等待桌面端确认）。

#### Scenario: 正常录音流程

- **WHEN** 设备处于 `IDLE` 且用户按下按钮
- **THEN** 设备 SHALL 转入 `RECORDING` 并开始采集与编码
- **WHEN** 用户松开按钮
- **THEN** 设备 SHALL 转入 `WAITING_ASR`，等待桌面端回报识别结果

#### Scenario: 完成确认

- **WHEN** 设备处于 `WAITING_ASR` 且收到桌面端的 `pending_confirmation`
- **THEN** 设备 SHALL 转入 `COMPLETE`
- **WHEN** 设备处于 `WAITING_ASR` 或 `COMPLETE` 且收到桌面端的 `ready`
- **THEN** 设备 SHALL 转入 `IDLE`

### Requirement: 按住说话语义

系统 SHALL 实现「按住说话」：按下开始录音，松开结束录音。任何一次按下 SHALL 都能启动录音，系统 MUST NOT 通过双击检测吞掉快速连按中的第二次按键。

#### Scenario: 识别中按下即丢弃并重录

- **WHEN** 设备处于 `WAITING_ASR` 或 `COMPLETE` 且用户按下按钮
- **THEN** 设备 SHALL 丢弃当前待定的识别结果并立即开始新一轮录音

#### Scenario: 快速连按不丢失

- **WHEN** 用户在短时间内连续按下并松开按钮两次
- **THEN** 设备 SHALL 两次都启动录音会话，MUST NOT 因第二次按键被判定为双击而卡在上一轮状态

### Requirement: 识别等待超时

系统 SHALL 在进入 `WAITING_ASR` 时启动 15 秒的一次性计时器；若期间未收到桌面端的 `ready`、`pending_confirmation` 或 `error`，设备 SHALL 自行回到 `IDLE`。

#### Scenario: 桌面端无响应时自愈

- **WHEN** 设备处于 `WAITING_ASR` 满 15 秒且未收到任何状态回报
- **THEN** 设备 SHALL 停止计时器并回到 `IDLE`，MUST NOT 永久停留在「识别中」

### Requirement: 未连接时不等待识别

系统 SHALL 在结束录音时检查 BLE 连接状态；若桌面端未连接，则 MUST NOT 进入 `WAITING_ASR`，而 SHALL 直接回到 `IDLE`。

#### Scenario: 离线录音

- **WHEN** 用户在桌面端未连接时完成一次录音
- **THEN** 设备 SHALL 直接回到 `IDLE`，不显示「识别中」

### Requirement: 断连即时收敛

系统 SHALL 在 BLE 连接断开时立即中止录音或等待状态，回到 `IDLE`，并同步屏幕上的连接指示。

#### Scenario: 录音中断连

- **WHEN** 设备处于 `RECORDING` 时 BLE 连接断开
- **THEN** 设备 SHALL 停止麦克风采集、清空待发音频并转入 `IDLE`

#### Scenario: 等待中断连

- **WHEN** 设备处于 `WAITING_ASR` 时 BLE 连接断开
- **THEN** 设备 SHALL 停止 ASR 计时器并转入 `IDLE`

### Requirement: 音频与编码器的并发安全

系统 SHALL 使用同一把互斥锁串行化 PCM 缓冲区的读写与 Opus 编码器的重置、编码操作，使录音起停与取消路径 MUST NOT 与进行中的编码并发。

#### Scenario: 快速按键不崩溃

- **WHEN** 编码器重置与正在进行的 Opus 编码在时间上重叠
- **THEN** 互斥锁 SHALL 保证两者互斥执行，设备 MUST NOT 出现 Guru Meditation 或重启

### Requirement: 连接参数保持恒定

系统 SHALL 在整个连接生命周期内保持连接建立时的快速连接参数，MUST NOT 在录音结束时请求切换到空闲参数。

#### Scenario: 松手不断连

- **WHEN** 用户松开按钮使设备从 `RECORDING` 转入 `WAITING_ASR`
- **THEN** 设备 MUST NOT 发起连接参数更新请求，以避免 Windows 中心设备主动断开连接
