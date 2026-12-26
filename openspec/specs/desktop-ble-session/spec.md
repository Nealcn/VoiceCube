# desktop-ble-session Specification

## Purpose

定义 Windows 桌面端的 BLE 会话管理：设备扫描与配对、连接建立与订阅、断连后的自动重连，以及多设备切换行为。

## Requirements

### Requirement: 扫描与设备识别

系统 SHALL 提供 BLE 扫描能力，返回每个发现设备的地址、名称、RSSI 以及厂商数据等信息；配对界面 SHALL 只将名称以 `VS-` 或 `VC-` 开头的设备识别为语音设备。

#### Scenario: 配对列表过滤

- **WHEN** 扫描到多个 BLE 设备
- **THEN** 配对界面 SHALL 以 `VS-`/`VC-` 前缀标识语音设备，并提示已找到的设备数量

#### Scenario: 按关键词过滤

- **WHEN** 用户在配对界面输入搜索关键词
- **THEN** 列表 SHALL 只保留匹配的设备，且 MUST NOT 丢失此前的扫描结果

### Requirement: 连接建立与特征订阅

系统 SHALL 在连接成功后枚举 GATT 服务与特征，订阅 `audio_tx` 与 `state_tx` 两个通知特征，并校验三个必需特征齐备后才进入可用状态。

#### Scenario: 连接成功

- **WHEN** 连接建立且三个特征均被发现
- **THEN** 系统 SHALL 订阅两个通知特征并触发一次「已连接」回调

#### Scenario: 连接失败不残留状态

- **WHEN** 连接超时或抛异常
- **THEN** 系统 SHALL 清理客户端引用与特征句柄，MUST NOT 残留半连接状态

#### Scenario: 服务发现不完整

- **WHEN** 服务枚举过程中缺少任一必需特征
- **THEN** 系统 SHALL 断开连接、报告缺失的特征名，且 MUST NOT 触发「已连接」回调

### Requirement: 并发连接保护

系统 SHALL 使用互斥锁保证同一时刻最多只有一个连接尝试；SHALL 在获得锁后二次检查连接状态，避免重复连接。

#### Scenario: 重复连接请求

- **WHEN** 连接请求在已有连接进行中时到达
- **THEN** 系统 SHALL 直接跳过该次请求，MUST NOT 并发创建第二个客户端

### Requirement: 过期断开回调不误判

系统 SHALL 只信任「当前客户端且已完成连接通知」的断开回调，SHALL 忽略旧连接或未就绪连接迟到的断开事件。

#### Scenario: 重连后旧连接的迟到回调

- **WHEN** 新连接已成功建立，而旧连接的断开回调此时才到达
- **THEN** 系统 MUST NOT 将新连接误判为断开，MUST NOT 因此触发一次多余的掉线重连流程

### Requirement: 断连后自动重连

系统 SHALL 在连接断开后进入持续重连循环：先以 2 秒超时尝试直连上次地址，随后转为事件驱动扫描（发现即连，最长等待 60 秒），连接超时 8 秒；每轮之间 SHALL 退避等待。

#### Scenario: 设备离场后回归

- **WHEN** 设备因关机或远离而断开连接，随后重新上电广播
- **THEN** 桌面端 SHALL 在扫描发现设备后自动重新连接，MUST NOT 需要用户手动干预

#### Scenario: 扫描异常不中断重连

- **WHEN** 某一轮重连中扫描抛出异常
- **THEN** 系统 SHALL 记录警告并继续下一轮重试，MUST NOT 因单轮异常而永久停止重连

#### Scenario: 无可连设备时退出

- **WHEN** 既没有上次连接地址也没有已配对设备 ID
- **THEN** 重连循环 SHALL 退出，MUST NOT 进入空转忙循环

### Requirement: 取消与切换安全

系统 SHALL 在切换设备或主动断开时取消进行中的重连任务，并清理陈旧的会话状态，使新设备的连接 MUST NOT 被旧设备的迟到事件干扰。

#### Scenario: 切换到另一台设备

- **WHEN** 用户在配对界面选择另一台设备
- **THEN** 系统 SHALL 断开当前设备、取消旧的重连循环，并以新设备为目标重新建立连接

### Requirement: 单实例保护

系统 SHALL 保证同一台电脑上最多运行一个桌面端实例；第二个实例启动时 SHALL 快速退出并提示用户，而不抢占蓝牙或创建第二个悬浮球。

#### Scenario: 重复启动

- **WHEN** 用户在已有实例运行时再次启动桌面端
- **THEN** 第二个进程 SHALL 快速退出并提示「已在运行」，MUST NOT 进入主应用
