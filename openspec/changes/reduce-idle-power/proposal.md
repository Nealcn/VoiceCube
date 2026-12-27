# Proposal

## Why

设备 USB 供电但长时间待机。在保持「语音准确性」与「快速连接」两个前提（不启用 DFS、不调慢广播、BLE latency 保持 0）下，空闲时仍有可观的功耗浪费：连接后全程 15–30ms 的连接间隔让射频每秒唤醒 40–60 次；ES8311 的 ADC / 麦克风偏压从开机起一直上电；背光变暗后仍以 10fps 刷整屏（每次 SPI 32KB ≈ 13.1ms）；背光熄灭后动画任务仍每 100ms 超时醒一次；读任务空闲 100ms 轮询；周期性渲染剖面日志每帧都在写串口。

## What Changes

- 显示：背光变暗（30s）后帧率 10fps → 3fps；背光熄灭且空闲时动画任务阻塞等事件（不再 100ms 空转）；默认亮度 31%→20%、变暗 10%→5%
- 音频：不录音时关闭 ES8311 ADC / 麦克风偏压（`start_capture` / `stop_capture` 从空实现改为真正的上/下电，上电后等稳定）；读任务空闲由 100ms 轮询改为任务通知阻塞
- BLE：连接后空闲 60s 请求放宽连接间隔到 60–100ms（latency 保持 0，supervision 8s 不变）；任何按键/状态离开空闲时立即恢复 15–30ms；广播参数不动
- 调试：渲染剖面日志 `prof`/`SLOW` 改为编译期开关 `VC_DISPLAY_PROF`（默认关）；构建脚本加 `--prof`

## Capabilities

### New Capabilities

- `firmware-power-management`: 固件空闲功耗策略 —— 背光变暗/熄灭时的刷新降载、ES8311 待机断电、BLE 空闲连接间隔放宽

### Modified Capabilities

（无：`firmware-display-power` 中「空闲时的动画刷新」「背光分级节能」的既有要求继续成立，变暗后降帧率与熄灭后阻塞是新增的省电行为，归入新能力）

## Impact

- 固件：`firmware/main/display.c`、`firmware/main/board_config.h`、`firmware/main/es8311_audio.c`、`firmware/main/es8311_mic.c`、`firmware/main/ble_service.c`、`firmware/main/scene.c`、`firmware/main/main.c`、`firmware/main/CMakeLists.txt`
- 工具：`build_fw.py`、`flash_fw.py` 增加 `--prof`
- 不改：BLE 广播参数、supervision timeout、BLE 协议、桌面端、DFS（保持关闭）
