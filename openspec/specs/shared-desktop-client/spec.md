# shared-desktop-client Specification

## Purpose

定义 VoiceCube（yuyin-fixed）与 StopWatch 两个项目共用同一套桌面端的约定：唯一主副本的位置、同步机制、镜像边界，以及固件与桌面端的兼容前提。

## Requirements

### Requirement: 唯一主副本

系统 SHALL 将 `d:\yuyin-fixed\desktop\python` 作为桌面端的唯一主副本；StopWatch 项目的 `desktop/` SHALL 为其镜像，MUST NOT 成为独立的第二份实现。

#### Scenario: 桌面端代码只有一处权威

- **WHEN** 需要修改桌面端行为
- **THEN** 修改 SHALL 发生在主副本，再经同步工具传播，MUST NOT 直接在镜像中改出分叉

### Requirement: 同步工具

系统 SHALL 提供 `tools/sync_desktop.py`，支持两种模式：`--check` 只比对差异并在存在差异时以非零退出码结束；默认模式执行镜像式同步。

#### Scenario: 比对模式用于校验

- **WHEN** 在主副本执行 `python tools/sync_desktop.py --check` 且两处一致
- **THEN** 工具 SHALL 报告一致的文件数量并以退出码 0 结束

#### Scenario: 检测到漂移

- **WHEN** 镜像中的某个文件与主副本不同
- **THEN** `--check` SHALL 列出该文件并以非零退出码结束

#### Scenario: 镜像式同步

- **WHEN** 在主副本执行不带 `--check` 的同步
- **THEN** 工具 SHALL 把主副本的文件覆盖到目标目录，并删除目标中主副本已不存在的多余文件

### Requirement: 镜像边界

系统 SHALL 在同步时排除运行时产物与本项目私有的记忆文件：`__pycache__/`、`*.pyc`、`crash.log`、`t1.log`、`notes.md`、`CLAUDE.md`、`.memory/`。

#### Scenario: 运行时日志不被复制

- **WHEN** 目标目录存在 `crash.log`
- **THEN** 同步 MUST NOT 删除或覆盖该文件

#### Scenario: 主副本私有文件不被复制

- **WHEN** 主副本包含 `CLAUDE.md` 与 `.memory/`
- **THEN** 同步 MUST NOT 将其传播到目标目录

### Requirement: 固件协议兼容前提

系统 SHALL 保证两个项目的固件实现同一套 BLE 协议，从而使共用的桌面端无需按设备类型分支即可驱动两者。

#### Scenario: 协议漂移的检测

- **WHEN** 任一项目的固件修改了 UUID、音频帧格式或事件语义
- **THEN** 该变更 MUST 被视为协议变更而非纯固件改动，桌面端兼容性 MUST NOT 被默认成立

### Requirement: 桌面端启动脚本纳入版本管理

系统 SHALL 跟踪桌面端的启动脚本（`启动桌面端.bat`、`run.bat`、`run_debug.bat`）与 `tools/` 下的辅助脚本；仓库的通配忽略规则 MUST NOT 覆盖这些路径。

#### Scenario: 启动脚本可被提交

- **WHEN** 检查 `desktop/python` 下的 `.bat` 文件的忽略状态
- **THEN** 这些文件 SHALL 不被忽略，可正常纳入版本管理
