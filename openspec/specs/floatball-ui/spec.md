# floatball-ui Specification

## Purpose

定义桌面端悬浮球（floatball）界面的交互契约：功能按钮的可见性与行为、识别文字的就地编辑、拖拽与贴边停靠，以及状态配色与主题。

## Requirements

### Requirement: 功能按钮集合

系统 SHALL 在悬浮球上提供五个功能按钮：清除、复制、成稿、翻译、保存。「成稿」与「翻译」按钮 SHALL 仅在对应功能已启用时显示。

#### Scenario: 未启用的功能不展示

- **WHEN** 成稿开关或翻译开关处于关闭状态
- **THEN** 悬浮球 SHALL 不展示对应按钮，用户无法触发该功能

#### Scenario: 复制到剪贴板

- **WHEN** 用户点击「复制」
- **THEN** 系统 SHALL 将当前识别文本写入系统剪贴板并给出反馈

#### Scenario: 保存到 notes.md

- **WHEN** 用户点击「保存」
- **THEN** 系统 SHALL 将当前文本追加保存到工作目录下的 `notes.md`，并提示保存位置

#### Scenario: 清除当前结果

- **WHEN** 用户点击「清除」
- **THEN** 系统 SHALL 清空当前识别结果，并同步取消在途的识别与成稿流程，同时通知设备回到待机状态

### Requirement: 识别文字就地编辑

系统 SHALL 允许用户直接点击悬浮球中的识别文字进行编辑，编辑后的文本 SHALL 用于后续的复制、成稿与翻译。

#### Scenario: 编辑后使用

- **WHEN** 用户点击文字修改内容并确认
- **THEN** 悬浮球 SHALL 显示编辑后的文本，且「复制」等后续操作 SHALL 基于该文本

#### Scenario: 编辑不影响后续状态

- **WHEN** 用户在识别完成后进行就地编辑
- **THEN** 系统 MUST NOT 因编辑动作而重启录音会话或改变设备端状态

### Requirement: 贴边停靠

系统 SHALL 支持把悬浮球拖到屏幕任一边缘并吸附成窄条停靠，停靠位置 SHALL 被持久化，重启后 SHALL 恢复到上次停靠的边缘与坐标。

#### Scenario: 拖到边缘吸附

- **WHEN** 用户拖动悬浮球靠近屏幕边缘并释放
- **THEN** 悬浮球 SHALL 吸附为该边缘的窄条形态，并沿边缘保持可滑动

#### Scenario: 停靠位置持久化

- **WHEN** 用户停靠悬浮球后关闭并重新启动桌面端
- **THEN** 悬浮球 SHALL 恢复到上次停靠的边缘与坐标

#### Scenario: 停靠状态对旧配置向后兼容

- **WHEN** 配置文件中不存在停靠相关字段
- **THEN** 悬浮球 SHALL 视为未停靠，MUST NOT 因缺少字段而报错

### Requirement: 状态配色

系统 SHALL 按语义为悬浮球着色：就绪、识别中、成稿中、已复制、未连接各自对应确定的视觉状态。

#### Scenario: 未连接与就绪区分

- **WHEN** 设备未连接
- **THEN** 悬浮球 SHALL 呈现离线的雾面外观与待机呼吸动画
- **WHEN** 设备已连接且空闲
- **THEN** 悬浮球 SHALL 呈现就绪状态，其呼吸幅度 SHALL 与离线态保持同一量级，MUST NOT 因离线而显得「更死」

#### Scenario: 忙碌态不闪烁

- **WHEN** 系统处于识别中或成稿中
- **THEN** 悬浮球 SHALL 呈语义忙碌色，且 MUST NOT 以高频闪烁表现忙碌

### Requirement: 主题色系

系统 SHALL 提供四套色系（冰蓝、薄荷、樱花粉、琥珀），其配色 SHALL 联动悬浮球本体、贴边窄条与功能按钮，并在设置中即时生效。

#### Scenario: 切换色系

- **WHEN** 用户在设置中选择某套色系并保存
- **THEN** 悬浮球、窄条与按钮 SHALL 立即呈现该色系，无需重启应用

#### Scenario: 非法色系值回退

- **WHEN** 配置中存储了不存在的色系值
- **THEN** 设置界面 SHALL 回退到默认色系，MUST NOT 导致界面无法渲染

### Requirement: 窗口置顶

系统 SHALL 保证悬浮球始终位于其它窗口之上，并以约 2 秒为周期检查并恢复置顶状态。

#### Scenario: 置顶被系统抢占

- **WHEN** 其它应用的窗口使悬浮球失去置顶
- **THEN** 桌面端 SHALL 在下一次检查周期内恢复置顶，MUST NOT 使悬浮球被永久遮挡
