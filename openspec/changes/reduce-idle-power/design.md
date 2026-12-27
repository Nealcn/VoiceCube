# Design

## Context

动机与范围见 proposal.md。约束（用户确认）：保持语音准确性、保持快速连接。
- 不启用 DFS（历史上 `CONFIG_PM_DFS_INIT_AUTO` 导致 ES8311 PLL 失锁、麦无声）
- 不改广播间隔（100–125ms 快速广播用于快速重连）
- BLE 连接参数只改 interval，latency 始终为 0（踩坑 #21：`latency=4` 让 Windows 断连）

当前实现状态（`firmware/main/`）：`display.c` 里 `anim()` 空闲 10fps / 活动 12fps，背光熄灭后仍每 100ms 超时醒；`es8311_audio.c` 的 `start_capture`/`stop_capture` 是空实现、codec 开机即上电；`es8311_mic.c` 读任务空闲 100ms 轮询；`ble_service.c` 已有 `ble_service_update_conn_params`（含 dedupe），但从未被调用，连接建立时直接 `ble_gap_update_params(12,24,0)`。

## Goals / Non-Goals

**Goals:** 空闲功耗在不动拍卖/语音路径的前提下明显下降；所有改动可回退、可验证。

**Non-Goals:** 不改 DFS、不改广播、不改 BLE 协议、不改桌面端；不改 `scene.c`/`render.c` 的渲染结果（对拍应继续逐像素一致）。

## Decisions

### D1：变暗后 3fps，熄灭后阻塞等事件
`display.c`：新增 `FPS_IDLE_DIM 3`；`anim()` 按 `s_bl` 选择帧率（全亮空闲 10、变暗 3、活动 12 不变）。
`BL_OFF && state==IDLE` 时 `xEventGroupWaitBits` 用 `portMAX_DELAY`（`display_wake`/`display_set_state` 都会设 `EVT_SCENE` 唤醒）。
去掉原来 `tmo > 100ms` 的封顶（变暗 3fps 需要 333ms 超时）；`backlight_tick` 仍在每帧调用，变暗→熄灭的切换最多晚 ~333ms，可忽略。
亮度：`DISPLAY_BRIGHTNESS_DEFAULT 31→20`、`DISPLAY_DIM_BRIGHTNESS 10→5`（`board_config.h`）。

### D2：ES8311 待机断电
`es8311_audio.c` 把 i2c 设备句柄存为 static；实现 `start_capture` → 写 `0x0D=0x01 / 0x0E=0x02 / 0x15=0x40 / 0x00=0x80` 后 `vTaskDelay(30ms)` 等稳定；`stop_capture` → 写 `0x15=0x00 / 0x0E=0x00 / 0x0D=0x00` 并短延时。
`es8311_audio_init` 末尾 `es8311_power_down()`（开机即待机）。
`main.c` 的 `start_recording()` 在 pcm 锁内调 `es8311_mic_start()`，30ms 等待持锁可接受。
风险：PLL / 偏压重新稳定时间不够会丢首帧——由录音实测（首帧 PCM 电平检查）确认，必要时调等待时间。
`i2s_stop/i2s_start` 停 BCLK 本次不做。

### D3：读任务空闲阻塞
`es8311_mic.c`：任务入口记录 `xTaskGetCurrentTaskHandle()`；空闲分支 `ulTaskNotifyTake(pdTRUE, portMAX_DELAY)`；`es8311_mic_start()` 在 `s_capturing=true` 后 `xTaskNotifyGive()`。

### D4：BLE 空闲放宽连接间隔
- `main.c`：新增 60s 一次性 `esp_timer`（`s_ble_idle_timer`）。`set_state()` 里：进入 `IDLE` → `ble_idle_restart()`；离开 `IDLE` → `ble_idle_cancel_and_fast()`（恢复 `12,24,0`）。
- `on_ble_connect(true)` → `ble_idle_restart()`（连接时状态可能仍是 `ADVERTISING`，`ble_idle_eligible()` 把 `IDLE || ADVERTISING` 且已连接都算空闲）；断开 → 停表。
- 放宽参数：`ble_service_update_conn_params(48, 80, 0)`（60–100ms，latency 0）。
- `ble_service.c`：连接处理器改为调用 `ble_service_update_conn_params(12,24,0)`（让 dedupe 记录正确的「上次下发参数」）；断开时 `s_params_set = false`。
- 广播、supervision timeout 不动。
- 失败回滚：若实测 Windows 在参数更新时断开，则只回退本项（`main.c` 调用 + `ble_service.c` 改动）。

### D5：剖面日志编译期开关
`scene.c` 中 `prof` / `SLOW` 日志与 `esp_timer_get_time()` 计时全部包进 `#if VC_DISPLAY_PROF`（默认 0，`TAG` 声明也包住）；`CMakeLists.txt` 加 `VC_DISPLAY_PROF` 选项；`build_fw.py` / `flash_fw.py` 加 `--prof`。开启时 prof 改为每 30 帧一条（10fps→3s，3fps→10s），间隔本身可观测帧率。

## Risks / Trade-offs

- **[BLE 参数更新被 Windows 拒绝或断连]** → 只改 interval、latency 保持 0；若实测断开则回滚 D4（其它三项保留）。
- **[ES8311 上电等待不够导致首帧静音]** → 30ms 起始，用 PCM 电平验证；不足则加大。
- **[变暗后 3fps 让动效顿挫]** → 变暗时屏幕几乎不可见，可接受；如观感不佳改回 5fps。
- **[亮度调低影响可读性]** → 两常量在 `board_config.h`，按实机观感回调。
- **[无法直接测电流]** → 以可观测行为验证：帧间隔日志、唤醒块阻塞、首帧 PCM、连接存活与重连时间。

## Verification

1. `python build_fw.py --no-clean` / `python flash_fw.py --port COM5 --no-clean`
2. `--prof` 构建：串口 prof 间隔 空闲 10fps → 30s 后变暗 3fps → 60s 后无输出；按键/模拟唤醒后恢复 10fps 且无花屏
3. ES8311：临时按键模拟 + PCM 电平调试输出，10 次录音无崩溃/无 Opus 错误，首帧非零
4. BLE：bleak 连接 → 等 70s 连接仍在 → 模拟按键录音连接不断 → 断开重连时间与改前一致
5. 回归：7 场景对拍 `compare.py` 逐像素一致；`openspec validate --all` 通过
