idf_component_register(
    SRCS
        "main.c"
        "es8311_mic.c"
        "opus_encoder.c"
        "ble_service.c"
        "display.c"
        "render.c"
        "scene.c"
        "font.c"
        "button.c"
        "es8311_audio.c"
    INCLUDE_DIRS
        "."
    REQUIRES
        driver
        esp_timer
        nvs_flash
        bt
        opus
        esp_codec_dev
        esp_driver_usb_serial_jtag
)

# 调试开关：开机把每个场景导出一次为 PPM（走 USB Serial/JTAG）。
# 用于与 docs/design/mockups/lightfield_ref.py 的参考渲染做逐像素对拍。
# 正常固件保持 0 —— 导出会往串口写约 340KB 数据。
set(VC_DISPLAY_PPM_DUMP 0 CACHE STRING "dump scenes as PPM at boot (debug)")
target_compile_definitions(${COMPONENT_LIB} PRIVATE VC_DISPLAY_PPM_DUMP=${VC_DISPLAY_PPM_DUMP})

# 渲染耗时剖面日志（prof[N]: light=... acc=...）。默认关：正常固件不往串口
# 写周期日志，也省掉每帧的 esp_timer 计时；排查性能时设为 1。
set(VC_DISPLAY_PROF 0 CACHE STRING "log per-frame render profile (debug)")
target_compile_definitions(${COMPONENT_LIB} PRIVATE VC_DISPLAY_PROF=${VC_DISPLAY_PROF})

# 显示热路径单独用 -O2：整工程是 -Os（省体积），但光场合成的内层循环
# 每帧要跑约 2.8 万次，-Os 下实测 8.4ms，-O2 能压到目标以内。
set_source_files_properties(scene.c render.c PROPERTIES COMPILE_OPTIONS "-O2")
