# ⚠️ 这里才是开发现场，别去主仓库改文件 ⚠️

**你（Claude）现在在 worktree `.worktrees/stackchan-demo/`，分支 `feature/m5stack-stackchan`。这是对的位置。**

主仓库 `/Users/liangzheng/Desktop/esp32s3-20260523/` 那边只是 snapshot 参考，**不要去那里改任何源码**。如果 session_start 显示 `Current branch: main`，那是主仓库视角，**实际工作目录是这个 worktree**。判别方式：

- 当前目录跑 `git log --oneline -5` 应该看到 `898333e`、`8a2f344`、`6dd6c81` 等开发 commit
- 主仓库 `git log --oneline -5` 只有 2 个 snapshot commit

**另外这份 CLAUDE.md 内容严重过期**（"选型阶段、还没写代码"），但实际仓库已经到 demo 二阶段优化。代码里 `main/agora/`、`main/boards/m5stack-stackchan/` 已经写完，**不要按下面"阶段 1：方案选型"指引行动**。以代码 + git log + memory 为准。

实际目标板：`m5stack-stackchan`（从 m5stack-core-s3 fork 出来，commit `f8013ee`），用 CoreS3AudioCodec（ES8311 + ES7210 + AW88298），AEC 走 software_ref(common) 路径。

---

> 下面是原始交接稿（保留供历史参考，但内容已过期，不要按此行动）：

# 项目：在 M5Stack Stack-chan 上跑 Agora Conversational AI

> 这份文档是 claude.ai 上前期方案讨论的交接稿。读完后你应当掌握：
> 我要做什么、硬件是什么、有哪些参考工程、当前要做的下一步。

---

## 1. 终极目标

把 **Agora Conversational AI 方案** 移植到 **M5Stack Stack-chan（K151 / CoreS3 版）** 上，
**替换它出厂的 xiaozhi-esp32（小智）固件**，让 Stack-chan 通过 Agora RTC 链路与云端 AI Agent
做实时语音对话（ASR → LLM → TTS 全在云端，端侧只做音频采集/播放 + RTC 传输）。

最终形态：一个会说话、会做表情、会动头的桌面 AI 机器人，对话由 Agora Convo AI 驱动。

---

## 2. 当前阶段

**阶段 = 方案对比与选型。** 还没开始写代码。

我手上有 4 个参考工程，需要你帮我做横向对比，选出最适合移植到 Stack-chan 的"骨架方案"。
选型确定后，下一阶段才进入 vibe coding。

**重要：现在不要写任何代码、不要改任何文件，只做分析和方案推荐。**

---

## 3. 目标硬件：Stack-chan（CoreS3 版，K151）

### 3.1 主控
- ESP32-S3，双核 240 MHz
- **16MB Flash，8MB PSRAM**（这点比 Cardputer 强很多）
- Wi-Fi + BLE

### 3.2 音频硬件（重点，前期分析的核心结论）
- **音频 ADC：ES7210**，4 通道，**自带硬件 AEC**
- **Codec/DAC：ES8311**
- **功放：AW88298**
- **麦克风：双麦**（不是单麦）
- ES7210 典型用法：通道 1+2 = 双麦，通道 3 或 4 = 喇叭回采 reference（用于硬件 AEC）

> 关键洞察：Stack-chan 的音频硬件**比 Cardputer 强一档**。Cardputer 只有 ES8311 + 单 MEMS 麦，无硬件 AEC。移植时要充分利用 ES7210 的硬件 AEC，不要降级成 Cardputer 那种"无 AEC 凑合用"。

### 3.3 其他外设（机器人身体）
- 2.0" 触摸屏（FT6336U 触摸 IC）
- 0.3 MP 摄像头
- 9 轴 IMU
- microSD 卡槽
- **2 个 SCS 系列串口舵机**（X 轴 360° + Y 轴 90°）
- **12 颗 RGB LED**（两排）
- IR 收发
- 3 区触摸板
- NFC 模块
- 550 mAh 电池

### 3.4 出厂固件
- 基于 **xiaozhi-esp32**（小智 AI）的 fork
- 仓库：https://github.com/m5stack/StackChan
- 即将被我们替换；**烧录前用 M5Burner dump 一份原厂固件备份**

---

## 4. 前期已确认的关键技术结论

这些是前面在 claude.ai 上反复确认过的，可以直接当作前提：

### 4.1 关于音频框架
- **Stack-chan 出厂固件用的是 ESP-SR（不是 ESP-ADF）**
  - AFE（含 AEC/NS/VAD）、WakeNet 唤醒都来自 ESP-SR
  - 音频流水线和 codec 驱动是自己写的，不用 ADF
- **移植后预计仍然不用 ADF**，Agora RTSA-Lite 自己有完整音频链路，ADF 反而碍事

### 4.2 关于 Agora SDK
- 我们要用的是 **Agora RTSA-Lite（IoT SDK）**，不是 Agora 通用 SDK
- RTSA-Lite 以静态库形式提供：`librtsa.a`、`libahpl.a`、`libagora-cjson.a` 等
- ESP32-S3 上有验证过的二进制库，从 Cardputer 项目可以直接复用
- **生产环境需要 License**（联系 iot@agora.io），开发期有试用额度

### 4.3 关于云端
- **ASR / LLM / TTS 全在云端**，端侧不跑任何 AI 模型
- Agora 把这套打包成 **Conversational AI Engine + Agent**
- 调试期跑本地 quickstart server（`agent-quickstart-python`），生产期可上 Agora 云

### 4.4 关于音频参数
- Cardputer 案例用 G.711 μ-law @ 8kHz（偷懒方案）
- **Stack-chan 应该用 16kHz**（Opus 或 G.711），因为：
  - ES7210 在 16kHz 才能发挥 AEC 效果
  - 云端 ASR 在 16kHz 准确率明显更高
  - ESP32-S3 + 8MB PSRAM 完全跑得动 Opus 16kHz

---

## 5. 参考工程清单

按目录结构，假设它们都在你当前工作目录下：

| 目录 | 来源 | 用途 |
|---|---|---|
| `./agent-with-cardputer-adv/` | Agora 官方 Cardputer 移植 | **主参考骨架**，架构干净 |
| `./vocat-demo/` | 同事做的 VoCat 方案 | **重点分析对象**（M5Stack 桌面 AI 猫，硬件接近 Stack-chan）|
| `./watcher-demo/` | 同事做的 Watcher 方案 | **重点分析对象**（Seeed XIAO 视觉 AI）|
| `./StackChan/` | M5 官方 Stack-chan 出厂固件源码 | 抄硬件初始化、舵机、表情、触摸代码 |
| `./StackChan-BSP/` | M5 官方 Stack-chan BSP（Arduino）| 抄 ES7210/ES8311 寄存器配置 |
| `./xiaozhi-esp32/` | 小智上游 | 看 board 抽象层、application 状态机 |

> 如果其中某个目录还没 clone，先提示我，不要自己去 clone。

---

## 6. 此前在 claude.ai 上做过的 Cardputer 案例分析（精华）

### 6.1 Cardputer 项目架构

```
Cardputer (ESP32-S3)            PC (本地)              Agora 云
─────────────                   ──────                 ────────
按 k 键
  ↓
HTTP → http://PC:8000/start  → agent-quickstart-python
                                   ↓
                              调 Agora REST API
                              启动云端 Convo AI Agent
                                   ↓
                              返回 channel + token
  ←──────────────────────────────
  ↓
RTSA-Lite joinChannel
  ↓
I2S 麦 → G.711 μ-law 8kHz → publish ─────→ Agora SD-RTN
                                                ↓
                                       云端 Convo AI Agent
                                       (ASR → LLM → TTS)
                                                ↓
喇叭 ← I2S ← G.711 解码 ← subscribe ←──── Agora SD-RTN
```

### 6.2 Cardputer 项目的关键决策（我可能要改的）
- 框架：**ESP-IDF**（不是 Arduino），PlatformIO 配置 `framework = espidf`
- Board：`esp32-s3-devkitc-1`
- 触发方式：物理键 `k`（Stack-chan 没有键盘，要改成触摸或语音唤醒）
- 音频：G.711 μ-law @ 8kHz，单声道（Stack-chan 建议升 16kHz）
- AEC：依赖云端 + 距离近凑合（Stack-chan 必须用 ES7210 硬件 AEC）
- 无唤醒词、无 VAD、无 ESP-SR

### 6.3 Cardputer → Stack-chan 工作量估计（之前讨论的）

| 模块 | 是否要改 | 工作量 |
|---|---|---|
| Agora RTSA-Lite SDK 库 | 不改 | 0 |
| Wi-Fi + HTTP token 拉取 | 不改 | 0.5 天 |
| I2S 初始化（ES8311 → ES7210+ES8311+AW88298）| 重写 | 2-3 天 |
| 音频采集（单麦 PDM → 4 通道 I2S）| 重写 | 1-2 天 |
| 音频播放（NS4150B → AW88298）| 重写 | 1 天 |
| 触发方式（键盘 → 触摸/语音）| 改 | 0.5-2 天 |
| UI（屏幕状态/表情）| 改 | 1-2 天 |
| 舵机表情/动作（新增）| 新写 | 2-3 天 |
| LED/IR/触摸/NFC 等 | 视需求 | 可选 |

---

## 7. 之前讨论过的三条移植路线

### 路线 A：完整移植（推荐）
保留 Cardputer 项目作为骨架（PlatformIO + ESP-IDF + RTSA-Lite），把所有硬件相关代码换成 Stack-chan 的。
**优点**：架构最干净。**缺点**：机器人外设（舵机/表情）从零写。

### 路线 B：基于 xiaozhi-esp32 改
fork 小智上游，加 Stack-chan board 定义，把 WebSocket/MQTT 协议层换成 RTSA-Lite。
**优点**：保留机器人外设代码。**缺点**：要重写整个 Application 状态机，**实际上比路线 A 难**。

### 路线 C：最小可行（推荐先做）
**先不管机器人身体**，在裸 CoreS3 上跑通 Agora 对话，验证 ES7210 硬件 AEC 跑得通后再加机器人功能。
**优点**：风险最低。**缺点**：要做两次集成。

---

## 8. 当前要做的：方案选型分析

**这是你（Claude Code）现在要做的事。**

### 8.1 第一步：摸清楚每个 demo

读 4 个工程的源码，回答以下问题：

1. **框架与构建系统**
   - 各自用 ESP-IDF 还是 Arduino？版本是多少？
   - 用 PlatformIO 还是 idf.py 原生？
   - 第三方库依赖列表（重点看是否引入了 Agora、ESP-SR、ESP-ADF）

2. **Agora 集成方式**
   - 在哪里调用 `agora_rtc_*` 或 `agora_iot_*` API？
   - SDK 库文件放在哪？头文件接口是什么版本？
   - 是否做了 token 管理？token 从哪里来？
   - 音频上下行的数据格式（采样率、声道、编码格式）

3. **音频硬件初始化**
   - 用了什么 codec？管脚映射在哪个文件？
   - I2S 配置（master/slave、bclk/ws/dout/din 引脚、采样率、bit width）
   - 如果有 ES7210，硬件 AEC 是怎么配置的？哪几个通道是麦、哪个是 ref？
   - 音频任务划分（FreeRTOS task 个数、优先级、栈大小、buffer 大小）

4. **触发与状态机**
   - 怎么开启对话？（按键 / 唤醒词 / 常开）
   - 怎么结束对话？（VAD / 手动 / 超时）
   - 设备状态如何管理（idle / listening / speaking / error）

5. **VoCat 和 Watcher 特有的**
   - VoCat：是否有舵机/表情/LED 代码？怎么实现的？
   - Watcher：是否涉及摄像头/视觉？跟 Stack-chan 无关的可以略过

### 8.2 第二步：输出对比表

用 markdown 表格对比 4 个工程在以下维度的差异：

| 维度 | Cardputer | VoCat | Watcher | Stack-chan 出厂（小智）|
|---|---|---|---|---|
| 框架 | ESP-IDF | ? | ? | ESP-IDF |
| Agora SDK | RTSA-Lite | ? | ? | 无（用 WebSocket）|
| 音频 codec | ES8311 单麦 | ? | ? | ES7210+ES8311 双麦 |
| 硬件 AEC | 无 | ? | ? | 有（ES7210）|
| 采样率/编码 | 8kHz G.711 | ? | ? | 16kHz Opus |
| 触发方式 | 键盘 'k' | ? | ? | WakeNet 唤醒词 |
| 协议 | RTSA + HTTP | ? | ? | WebSocket/MQTT |
| 机器人外设 | 无 | ? | ? | 舵机+表情+LED |

### 8.3 第三步：推荐方案

基于对比结果，回答我下面这个问题：

> **如果以 Stack-chan 为目标，"Cardputer / VoCat / Watcher / 小智 fork"四个工程中哪个最适合做骨架？为什么？**

考虑维度（按权重排序）：
1. **硬件相似度**（音频 codec、AEC、麦克风数量是否接近 Stack-chan）
2. **Agora 集成成熟度**（是否已经验证过 RTSA-Lite 在 ESP32-S3 上跑得通）
3. **可复用代码量**（多少模块可以直接抄、多少要改）
4. **机器人外设支持**（是否已有舵机/表情/LED 代码）
5. **代码质量**（结构清晰程度、注释、文档）

**输出格式要求**：
- 给出明确的推荐（不要含糊地说"都可以"）
- 列出推荐方案的优劣
- 列出预估的"哪些模块直接抄、哪些要改、哪些要重写"的清单
- 估算总工作量（按天）
- 列出 2-3 个最大的技术风险点

---

## 9. 输出风格要求

- **中文回答**
- 引用代码时**贴文件路径和行号**，例如 `vocat-demo/main/audio_task.c:42`
- 涉及硬件寄存器、I2S 时序时**贴具体寄存器值**，不要含糊
- 涉及推断时说明依据，例如"我看到 `Wire.beginTransmission(0x40)`，所以推断这是 ES7210 的 I2C 地址"
- **不写代码、不改文件**，本阶段只做分析
- 如果某个工程不存在或为空，**直接告诉我，不要瞎猜**
- 输出表格时用 markdown 格式

---

## 10. 后续阶段预告（让你心里有数）

完成方案选型后，会按以下顺序推进：

1. **阶段 1（当前）**：方案选型，输出技术报告
2. **阶段 2**：在裸 CoreS3 上跑通最小 Agora 对话（路线 C），验证 ES7210 AEC
3. **阶段 3**：把代码移到完整 Stack-chan，加触摸/屏幕状态显示
4. **阶段 4**：加机器人外设（舵机表情、LED、嘴型同步）
5. **阶段 5**：调优、稳定性测试

每个阶段开始前，我会更新这份 CLAUDE.md。
