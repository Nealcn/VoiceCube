# Tasks

## 1. 显示/背光空闲降载

- [x] 1.1 `display.c`：新增 `FPS_IDLE_DIM 3`；`anim()` 按 `s_bl` 选帧率（全亮空闲 10 / 变暗 3 / 活动 12）；`BL_OFF && state==IDLE` 时 `xEventGroupWaitBits` 阻塞 `portMAX_DELAY`。验证：`--prof` 构建读串口，prof 间隔在空闲/变暗之间从 3s 变 10s，熄灭后停止输出
- [x] 1.2 `board_config.h`：`DISPLAY_BRIGHTNESS_DEFAULT 31→20`、`DISPLAY_DIM_BRIGHTNESS 10→5`。验证：实机目视亮度可接受
- [x] 1.3 唤醒回归：熄灭期间按键（或模拟唤醒）→ 恢复 10fps 且无花屏。验证：串口 prof 恢复输出、画面正常

## 2. 日志与任务唤醒收敛

- [x] 2.1 `scene.c` 的 prof/SLOW 日志与计时包进 `#if VC_DISPLAY_PROF`；`CMakeLists.txt` 加 `VC_DISPLAY_PROF` 选项；`build_fw.py`/`flash_fw.py` 加 `--prof`。验证：默认构建串口无 prof 输出，`--prof` 构建有输出
- [x] 2.2 `es8311_mic.c`：读任务空闲改为 `ulTaskNotifyTake(portMAX_DELAY)`，`es8311_mic_start()` 通知唤醒。验证：模拟录音时读任务被唤醒、录音正常

## 3. ES8311 待机断电

- [x] 3.1 `es8311_audio.c`：static 设备句柄；实现 `start_capture`（上电 + 30ms 等待）与 `stop_capture`（关麦偏压/ADC 电源）；init 末尾待机。验证：编译通过、上电后不录音时待机
- [x] 3.2 录音集成实测：临时按键模拟 + PCM 电平调试，10 次录音无崩溃 / 无 Opus 错误，首帧 PCM 非零。验证：串口日志

## 4. BLE 空闲连接放宽

- [x] 4.1 `main.c`：60s 空闲 `esp_timer`、`set_state` 钩子（进 IDLE 启动 / 离开恢复快速）、`on_ble_connect` 接入。验证：串口出现 "BLE idle ... relax" 与恢复日志
- [x] 4.2 `ble_service.c`：连接处理器走 `ble_service_update_conn_params(12,24,0)`；断开时重置 `s_params_set`。验证：断开重连后参数正常
- [x] 4.3 BLE 实测：bleak 连接等 70s 连接仍在；模拟按键录音连接不断；断开重连时间与改前一致。验证：连接不丢、音频链路恢复

## 5. 回归与收尾

- [x] 5.1 7 场景对拍 `compare.py` 仍逐像素一致；`openspec validate --all` 通过
- [x] 5.2 临时测试代码（按键模拟 / PCM 电平调试）已还原；`main.c` 仅保留真实改动
- [x] 5.3 文档更新（README 省电特性 / board_config 注释）；归档 `reduce-idle-power`
