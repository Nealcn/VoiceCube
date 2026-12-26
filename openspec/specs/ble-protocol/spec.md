# ble-protocol Specification

## Purpose

定义设备固件与 Windows 桌面端之间的 BLE GATT 契约：服务与特征 UUID、音频帧二进制格式、状态事件 JSON、控制命令 JSON、设备命名规则。本项目的固件（VoiceCube / AtomS3R）与 StopWatch 项目的固件（M5StopWatch）实现同一套协议，因此同一个桌面端客户端能够同时驱动两种设备。

## Requirements

### Requirement: GATT 服务与特征定义

系统 SHALL 暴露一个自定义 GATT 服务 `8f2f0b84-6e6f-4b23-88f7-3a3ceafc5100`，其下包含三个特征：`audio_tx`（`…5101`，notify，设备 → 桌面端）、`state_tx`（`…5102`，notify，设备 → 桌面端）、`control_rx`（`…5103`，write without response，桌面端 → 设备）。

#### Scenario: 桌面端发现服务

- **WHEN** 桌面端连接设备并枚举 GATT 服务
- **THEN** 系统提供上述三个特征，且设备名以 `VS-` 开头

#### Scenario: 特征缺失时拒绝连接

- **WHEN** 三个必需特征中有任意一个未被发现
- **THEN** 桌面端 SHALL 断开连接并向用户报告缺失的特征名，MUST NOT 进入可用状态

### Requirement: 音频帧格式

系统 SHALL 以小端序打包音频帧，头部固定 16 字节，字段依次为 `version`（恒为 1）、`type`（音频恒为 0x01）、`header_len`（恒为 16）、`session_id`、`seq`、`flags`、`reserved`、`payload_len`，其后紧跟 `payload_len` 字节的 Opus 数据。

`flags` 的 bit0 表示会话首帧、bit1 表示会话末帧。音频参数 SHALL 为 16kHz / 16-bit 单声道、60ms 一帧（960 采样点）、约 28 kbps VBR。

#### Scenario: 首帧与末帧标记

- **WHEN** 设备开始一次录音会话
- **THEN** 该会话的第一帧 `flags` 的 bit0 SHALL 置 1，且 `seq` 从 0 开始
- **WHEN** 设备结束一次录音会话
- **THEN** 系统 SHALL 发送一个 `payload_len` 为 0 且 `flags` 的 bit1 置 1 的结束帧

#### Scenario: 桌面端拒绝非法帧

- **WHEN** 收到的字节数少于 16，或 `version` 不为 1，或 `type` 不为 0x01
- **THEN** 桌面端 SHALL 丢弃该帧并记录日志，MUST NOT 将其计入会话

### Requirement: 状态事件上行

系统 SHALL 通过 `state_tx` 以 JSON 形式上报按键事件，格式为 `{"event":"button_down"|"button_up","button":"primary"|"secondary","session_id":N}`，其中 `button_up` 额外携带 `duration_ms`。

#### Scenario: 录音起止事件

- **WHEN** 用户按下按钮开始录音
- **THEN** 设备 SHALL 上报 `button_down` 且 `button` 为 `primary`
- **WHEN** 用户松开按钮结束录音
- **THEN** 设备 SHALL 上报 `button_up` 且携带本次录音的墙钟时长 `duration_ms`

#### Scenario: 取消会话事件

- **WHEN** 设备取消当前会话
- **THEN** 设备 SHALL 上报一对 `button_down`/`button_up`，其 `button` 为 `secondary` 且 `session_id` 为 0

### Requirement: 控制命令下行

系统 SHALL 支持桌面端通过 `control_rx` 下发 JSON 控制命令，其中 `ui_state` 命令用于同步识别状态，`state` 取值 SHALL 至少支持 `ready`、`pending_confirmation`、`error`。

#### Scenario: 桌面端通知识别完成

- **WHEN** 桌面端下发 `{"event":"ui_state","state":"pending_confirmation"}`
- **THEN** 设备 SHALL 从「识别中」转入「已确认」显示状态
- **WHEN** 桌面端下发 `{"event":"ui_state","state":"ready"}`
- **THEN** 设备 SHALL 停止 ASR 等待计时器并回到「就绪」状态

#### Scenario: 空格容忍的状态匹配

- **WHEN** 桌面端下发经 `json.dumps` 序列化、冒号后含空格的 JSON（如 `{"event": "ui_state", "state": "ready"}`）
- **THEN** 设备 SHALL 正确识别该状态，MUST NOT 因格式差异而匹配失败

#### Scenario: 保活探测不唤醒屏幕

- **WHEN** 桌面端下发 `{"event":"ping"}` 保活消息
- **THEN** 设备 MUST NOT 因此唤醒背光，仅真实控制消息才唤醒

### Requirement: 协议兼容性

系统 SHALL 使 VoiceCube 固件与 StopWatch 固件在协议层完全一致（相同 UUID、相同帧格式、相同事件与命令语义），从而使同一个桌面端二进制无需按设备类型分支即可驱动两者。

#### Scenario: 同一客户端驱动两种设备

- **WHEN** 桌面端连接到任一固件实现的设备
- **THEN** 桌面端 SHALL 使用同一套解析与连接逻辑，MUST NOT 需要设备专属分支

#### Scenario: 双方新增能力的降级

- **WHEN** 桌面端下发某设备固件尚未实现的可选命令（如 `cancel_session`）
- **THEN** 该设备 MUST NOT 因无法识别的命令而崩溃或进入异常状态
