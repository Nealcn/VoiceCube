# Voice Cube BLE 协议

与 [78/voicestick](https://github.com/78/voicestick/blob/main/docs/protocol.md) 协议兼容。

> **本协议由两个项目共用**：VoiceCube（本仓库）与 StopWatch（`D:\StopWatchNew\StopWatch`）
> 的固件实现完全一致的协议，因此同一个桌面端客户端无需按设备类型分支即可驱动两者。
> 改动任一侧的协议都视为**协议变更**，需同步另一侧与桌面端。

## BLE GATT

设备名：`VS-XXXX`（基于 MAC 地址后 2 字节）

| Service/Char | UUID | 方向 | 属性 |
|---|---|---|---|
| Voice Stick Service | `8f2f0b84-6e6f-4b23-88f7-3a3ceafc5100` | — | — |
| audio_tx | `...5101` | AtomS3R → Windows | notify |
| state_tx | `...5102` | AtomS3R → Windows | notify |
| control_rx | `...5103` | Windows → AtomS3R | write without response |

协议栈：**NimBLE**（ESP-IDF v5.5 内置）

## 音频帧

小端序打包结构：

```c
struct AudioBleFrame {
  uint8_t  version;    // 1
  uint8_t  type;       // 0x01
  uint16_t header_len; // 16
  uint32_t session_id;
  uint32_t seq;
  uint8_t  flags;      // bit0=start, bit1=end
  uint8_t  reserved;
  uint16_t payload_len;
  uint8_t  payload[];  // Opus packet
}
```

- 60ms Opus 帧，16kHz / 16-bit 单声道（960 采样点）
- 码率：28 kbps VBR（`OPUS_SET_BITRATE(28000)`）
- 编码器：`OPUS_APPLICATION_AUDIO`，复杂度 **3**，`OPUS_SIGNAL_VOICE`
- 关闭 inband FEC 与丢包隐藏

## 状态事件（JSON，通过 state_tx）

按键事件。设备只有一个实体按键，映射为 `primary`；`secondary` 仅在**取消会话**时上报
（用于通知桌面端丢弃当前轮次）：

```json
{"event":"button_down","button":"primary","session_id":1234}
{"event":"button_up","button":"primary","duration_ms":620,"session_id":1234}
{"event":"button_down","button":"secondary","session_id":0}
{"event":"button_up","button":"secondary","duration_ms":90,"session_id":0}
```

> 设备**不做双击检测**。取消语义是「处于识别中/已确认时按下 = 丢弃当前结果并立即重录」，
> 任何一次按下都能启动录音。早期版本的双击检测会吞掉快速连按的第二次按键，导致卡在「识别中」。

## 控制命令（JSON，从 Windows 通过 control_rx 写入）

```json
{"event":"ui_state","state":"ready","text":""}
{"event":"ui_state","state":"pending_confirmation","text":"final text"}
{"event":"ui_state","state":"error","text":"ASR timeout"}
```

固件实际处理 `ready` / `pending_confirmation` / `error` 三种状态：

| 状态 | 固件行为 |
|---|---|
| `ready` | 停止 ASR 等待计时器，从「识别中」/「已确认」回到「就绪」 |
| `pending_confirmation` | 从「识别中」转入「已确认」（绿色对勾） |
| `error` | 显示错误提示并回到「就绪」 |

另有保活消息 `{"event":"ping"}`，固件**不会**因它唤醒背光。

桌面端还可以下发 `{"event":"cancel_session"}`；本固件未实现该命令，会安全忽略
（StopWatch 固件已实现），见 `openspec/specs/ble-protocol/spec.md`。

## 与原始 voicestick 的差异

| 项目 | StickS3（原始） | AtomS3R（本实现） |
|------|----------------|-------------------|
| 主控 | ESP32-S3 | ESP32-S3-PICO |
| PSRAM | 无 | **8MB** |
| 音频输入 | ES8311 I2S 编解码器 | **ES8311** I2S codec + Atomic Echo Base 驻极体麦克风（板载 PDM 麦克风 MSM381A3729H9BPC 已弃用） |
| 显示 | ST7789 LCD 240×135 | **GC9107** 128×128 彩色 IPS LCD |
| 背光 | GPIO 直控 | **LP5562** I²C 驱动 |
| 按键 | 正面+侧面 2 个 | **单按键**（无双击；识别中按下即丢弃重录） |
| 电池 | AXP2101 PMIC | USB 供电（无电池） |
| BLE 协议栈 | Bluedroid | **NimBLE** |
| OTA | 支持 | 未实现 |

