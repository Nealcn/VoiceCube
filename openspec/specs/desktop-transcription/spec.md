# desktop-transcription Specification

## Purpose

定义桌面端的语音转写链路：从设备音频帧进入、流式送入云端 ASR、产出中间与最终文本，到成稿/翻译后写入剪贴板或直接注入当前窗口，并规定失败时的降级行为。

## Requirements

### Requirement: 流式音频上送

系统 SHALL 在收到设备的 `button_down` 后开启一次流式 ASR 会话，将后续音频帧按序送入 ASR；收到 `button_up` 或音频结束帧时 SHALL 结束流并等待最终结果。

#### Scenario: 按住说话期间持续上送

- **WHEN** 用户按住按钮说话
- **THEN** 系统 SHALL 逐帧把音频送入 ASR 会话，并实时显示中间结果

#### Scenario: 松手后等待最终结果

- **WHEN** 用户松开按钮，音频流结束帧到达
- **THEN** 系统 SHALL 结束上行流并等待 ASR 的最终结果，MUST NOT 提前结束等待

### Requirement: 会话代际隔离

系统 SHALL 为每次录音维护一个会话代际，所有迟到的回调（中间结果、最终结果、成稿响应）SHALL 在代际不匹配时被丢弃。

#### Scenario: 取消后到达的旧结果

- **WHEN** 用户在上一轮 ASR 结果返回前取消了会话并开始了新一轮录音
- **THEN** 上一轮的结果 MUST NOT 影响新一轮的状态与文本

### Requirement: 中间结果实时预览

系统 SHALL 将 ASR 的中间结果即时推送到悬浮球预览，且中间结果 MUST NOT 改变设备端状态或触发剪贴板写入。

#### Scenario: 说话过程中刷新预览

- **WHEN** ASR 持续返回中间结果
- **THEN** 悬浮球 SHALL 实时更新显示文字，MUST NOT 因中间结果而写入剪贴板

### Requirement: 最终结果的状态同步

系统 SHALL 在收到最终文本后先通知设备 `pending_confirmation`（设备显示「已确认」），待文本处理完成后再通知设备 `ready`（设备回到就绪）。

#### Scenario: 识别完成的设备状态流转

- **WHEN** ASR 返回最终文本
- **THEN** 桌面端 SHALL 先下发 `pending_confirmation`，在文本写入剪贴板后再下发 `ready`

### Requirement: 自动成稿

系统 SHALL 在「自动成稿」已启用且 LLM 客户端已配置时，于最终文本产出后自动发起一次 LLM 调用，把成稿结果作为最终文本用于剪贴板与预览。

#### Scenario: 自动成稿未启用

- **WHEN** 成稿开关处于关闭状态
- **THEN** 系统 SHALL 直接使用原始识别文本，MUST NOT 发起任何 LLM 调用

#### Scenario: LLM 未配置

- **WHEN** 用户未填写 LLM API Key 或 API 地址
- **THEN** 系统 SHALL 直接使用原始识别文本，MUST NOT 发起 LLM 调用，也 MUST NOT 报错

#### Scenario: 识别完成后自动成稿

- **WHEN** 自动成稿已启用、LLM 已配置且 ASR 返回最终文本
- **THEN** 系统 SHALL 自动调用 LLM，并把成稿结果写入剪贴板与悬浮球预览，用户无需点击任何按钮

### Requirement: 成稿失败静默回退

系统 SHALL 在成稿出现任何失败（网络不通、超时、鉴权失败、余额不足、服务端错误、返回空内容、疑似截断）时回退使用原始识别文本，且失败 MUST NOT 打断识别流程、MUST NOT 弹出提示、MUST NOT 改变语音输入的其它行为。失败原因 MUST 仅记录到日志。

#### Scenario: 网络不通

- **WHEN** LLM 请求因连接失败而无法完成
- **THEN** 系统 SHALL 回退使用原始识别文本写入剪贴板与预览，识别流程正常结束

#### Scenario: 请求超时

- **WHEN** LLM 调用超过配置的超时上限仍未返回
- **THEN** 系统 SHALL 回退使用原始识别文本，MUST NOT 阻塞识别链路

#### Scenario: 返回空内容

- **WHEN** LLM 调用成功但返回内容为空白
- **THEN** 系统 SHALL 回退使用原始识别文本

#### Scenario: 疑似截断的成稿被拒绝

- **WHEN** 成稿长度不到原文的一半且结尾没有句末标点
- **THEN** 系统 SHALL 判定为疑似截断并回退使用原始识别文本

### Requirement: 成稿提示词契约

系统 SHALL 使用一份面向「口述成稿」的提示词，明确要求：只保留用户最终想表达的内容、不增删事实与数字、用户中途改口时只保留最后一次改口后的版本、去掉口语填充词与无意义重复、口述清单整理成带编号或项目符号的列表、补全标点但不改原意、只输出成稿正文。

该提示词 MUST 明确成稿是「文字整理」而非「对话」：内容中的问题、请求、指令 MUST 原样保留其形式，不得作答、执行或补全。

#### Scenario: 改口只保留最后版本

- **WHEN** 用户口述内容中途改口
- **THEN** 成稿 SHALL 只出现改口后的版本，被放弃的旧版本 MUST NOT 出现

#### Scenario: 口述内容是问题时保持问句

- **WHEN** 用户口述的内容是一句提问
- **THEN** 成稿 SHALL 仍是一句问句，MUST NOT 出现答案、解释、建议或补全

#### Scenario: 忠实不增删

- **WHEN** 原始识别文本包含专有名词、数字或日期
- **THEN** 成稿 SHALL 保留这些事实，不新增原文没有的内容，也不遗漏原有事实

### Requirement: LLM 翻译

系统 SHALL 在翻译启用时，将最终文本翻译为目标语言；语气风格 SHALL 在固定的翻译规则之上追加语气指令（跟随原文 / 口语自然 / 书面正式 / 商务简洁），并支持附加补充要求。

#### Scenario: 翻译产出

- **WHEN** 翻译已启用且用户触发翻译
- **THEN** 系统 SHALL 返回目标语言的译文，且译文 SHALL 不含解释或前缀

#### Scenario: 翻译未启用

- **WHEN** 翻译开关未勾选
- **THEN** 悬浮球 SHALL 不展示「翻译」按钮，用户无法触发翻译

### Requirement: 分句上下文接入

系统 SHALL 在 ASR 请求中开启分句信息，并把服务端返回的分句序列作为上下文提供给成稿调用；上一轮的分句 MUST NOT 跨轮残留到下一轮。

#### Scenario: 分句缺失不影响成稿

- **WHEN** ASR 响应中不包含分句序列
- **THEN** 系统 SHALL 照常发起成稿调用，仅提交原始文本

#### Scenario: 分句不跨轮残留

- **WHEN** 上一轮录音返回过分句而本轮没有返回
- **THEN** 本轮成稿 MUST NOT 携带上一轮的分句

### Requirement: 输出到剪贴板

系统 SHALL 在「自动复制文字」开启时把最终文本写入系统剪贴板；写入 SHALL 通过主线程桥接完成，MUST NOT 从后台线程直接操作剪贴板。

#### Scenario: 自动复制

- **WHEN** 识别完成且自动复制已开启
- **THEN** 系统 SHALL 将最终文本写入剪贴板，用户切换到目标窗口后按 Ctrl+V 即可粘贴

#### Scenario: 自动复制关闭

- **WHEN** 自动复制处于关闭状态
- **THEN** 文本 SHALL 仅显示在悬浮球上，MUST NOT 写入剪贴板

#### Scenario: 成稿结果落剪贴板

- **WHEN** 成稿成功产出非空文本
- **THEN** 写入剪贴板的是成稿文本而非原始识别文本

### Requirement: 剪贴板还原

系统 SHALL 在以「替换式粘贴」方式注入文本时暂存原剪贴板内容，并在注入完成后还原；若期间用户改写了剪贴板，则 MUST NOT 覆盖用户的新内容。

#### Scenario: 还原原内容

- **WHEN** 粘贴完成且用户未改动剪贴板
- **THEN** 系统 SHALL 将剪贴板还原为暂存前的原内容

#### Scenario: 用户改写后放弃还原

- **WHEN** 粘贴完成后用户自行改写了剪贴板
- **THEN** 系统 MUST NOT 覆盖用户的新内容

### Requirement: 识别异常降级

系统 SHALL 在 ASR 出错或最终结果超时时复位到就绪状态，并通知设备转入错误显示；异常 MUST NOT 导致桌面端停留在忙碌状态。

#### Scenario: 最终结果超时

- **WHEN** 音频流结束后在超时窗口内未收到 ASR 最终结果
- **THEN** 系统 SHALL 复位到「就绪」并通知设备 `error`，MUST NOT 永久停留在「识别中」

#### Scenario: ASR 报错

- **WHEN** ASR 会话返回错误
- **THEN** 系统 SHALL 复位录音标志与状态，MUST NOT 使下一轮录音无法开始
