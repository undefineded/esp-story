# 语音唤醒对话升级规划（DeepSeek 直连版）

> 状态：规划稿 v7（2026-12-29），未开始实现。
> 沿革：v1 自建网关 → v2 改为 **API Key 存 EEPROM（AT24C512C @0x50）、设备直连 DeepSeek 官方 API** →
> v3 按 2026-12-29 拍板更新：唤醒词固定、TTS 先打通 DeepSeek、语音点播本地文件是主要功能、
> 童锁/超时只答本地固定音频不走大模型 → v4 按最新决定：**首版唤醒词用 esp-sr 随附的官方开放词
> 「你好小智」验证链路，后续再换「小安小安」等定制词**（不改业务代码）→ v5：**语音点播命中后直接进入对应
> 播放器页面并开始播放**（不播确认音、不留在语音页）→ v6（2026-12-29）：核实小智 v2.5.2 改词能力后，
> 唤醒词路线修订：首版 S3 模型名改 `wn9_nihaoxiaozhi_tts`；后续可优先用官方「你好小安」
> `wn9_nihaoxiaoan_tts2`（零成本），也可走 MultiNet 拼音自定义或定制模型（§6.7）→ v7：**确定首版
> 唤醒词直接用官方「你好小安」`wn9_nihaoxiaoan_tts2`**（免费、无周期、S3 可用），不再用「你好小智」过渡。
> 目标：在现有「小小故事盒」固件上复刻小智的语音唤醒对话体验，不复用小智固件/服务端。

## 1. 结论先行

- **无网关、无自建服务**：设备通过 `https://api.deepseek.com` 直接调用
  `ASR → deepseek-flash 流式对话 → TTS`，编排在设备内完成（`components/ai/`）。
- **密钥存 EEPROM**：新板 AT24C512C（64 KiB @0x50，WP 接地）双槽 A/B 记录保存
  API Key 及少量配置；**只允许写入，不允许读回明文**（BLE/USB 只回「已配置/未配置 + 尾号」）。
- **先按键、后唤醒词**：P2 用现有按键跑通端到端；P4 接 ESP-SR WakeNet，首版直接用随附的官方开放
  唤醒词 **「你好小安」**（`wn9_nihaoxiaoan_tts2`，WakeNet9，免费、立即可用）验证唤醒链路。
  后续换词走 §6.7 路径（预置 WakeNet 词 / MultiNet 拼音自定义 / 定制模型），本质都是
  **替换模型或资源包 + 改配置文本**（优先用现有 `assets` 3.9 MB 分区，不改分区表），业务层只订阅唤醒
  事件、不依赖具体词；不存在"任意文字零成本随时改"（边界见 §6.7）。
- **语音点播本地文件是主功能，P2 就要做**：ASR 文本先过**本地意图解析**（毫秒级、不花钱、不依赖模型），
  命中音乐/故事/视频后**直接进入对应播放器页面并开始播放**（语音页退出，不播确认音）；本地未命中才走
  LLM（P3 起带 tool calls 兜底）。点播与播放控制（暂停/下一首/音量/停止）都不进大模型。
- **家长门控在入口处硬拦截**：童锁或任何 `PolicyLock`（每日时长用完/就寝/远程锁定/时钟未同步）下，
  唤醒/按键**只播放本地固定提示音**，不录音、不联网、不显示语音页、不调 ASR/LLM/TTS；会话中途配额
  用尽同样立即中止并播固定音频。语音会话时长计入家长配额。
- **I2S 先单工**：录音 16 kHz 只开 RX，TTS/固定音频 16–24 kHz 只开 TX；全双工与 AEC 推到 P4 以后。
- **音频全程 PCM**：上行 16 kHz 单声道 WAV，下行 24 kHz 单声道 PCM；首版不引入 Opus。
- **TTS 先打通 DeepSeek**（`stella` 女声），`TtsBackend` 留抽象，后续可换模型/供应商。
- **真正的风险**：① EEPROM 无驱动、旧板 0x50 是 FRAM 别名（禁止写探测）；② 设备 TLS + 三段 HTTP
  的内部 RAM；③ Key 物理可读（用专用限额 Key 接受）；④ 点播必须强制过滤家长允许列表，不能成为绕过口；
  ⑤ 唤醒词若要「小安小安」原词（现用官方「你好小安」不涉及），需评估 MultiNet 拼音自定义或定制的资源/周期/误唤醒。

## 2. 现状盘点（与语音相关的部分）

| 项目 | 现状 | 对语音方案的含义 |
| --- | --- | --- |
| 主控 / 存储 | ESP32-S3 N16R8，16 MB Flash，8 MB PSRAM；镜像 2.70 MB | PSRAM 富裕（启动后约 7.7 MB 空闲），Flash 充足 |
| 麦克风 | ICS-43434，接 GPIO47，与 MAX98357A 共用 BCLK 16 / WS 17；功放 DOUT 18，SD_MODE 15 | 硬件已有，但**没有采集通路** |
| I2S 现状 | `Audio::PcmOutput` 独占 I2S_NUM_0 的 TX，16-bit 立体声；注释写明 RX 要等 AudioEngine 同时持有两个方向 | 需要可按需开 TX / RX 的 `Audio::Engine` |
| 音频服务 | `Audio::Playback` 独立任务独占 PcmOutput（MP3 44.1/48 kHz），`stopAndWait` + `allowPlayback` 做互斥 | 语音会话前先停播放/视频并交接 I2S |
| 编解码组件 | `espressif/esp_audio_codec` 已在依赖里（含 OPUS、MP3） | v3 首版仍用 PCM；Opus 留作 P3 弱网/存储优化备选 |
| EEPROM | 新板 **AT24C512C @0x50**（`board_profile.h` 已登记，**无驱动、未使用**）；旧板 `eeprom_address=0`，且 0x50 是 MB85RC16 FRAM 的 bank 别名 | 需要新写 `EepromDevice`；**必须按板型门控，绝不能在旧板写探测** |
| FRAM | 8 KB @0x51；`SettingsRecord` 16 B 已用满 | AI 密钥走 EEPROM，不挤 FRAM |
| Wi-Fi | `components/connectivity` 有 `WifiService`，但**从未启动**；无凭据存储、无配网 UI | 配网（SSID/密码）需要补，API Key 从 EEPROM 读 |
| BLE / USB | NimBLE 常开（行协议 1024 B，token 鉴权）；USB 有 `Host::attachRoutes` | 复用为密钥/唤醒词配置/测试通道 |
| HTTP 客户端 | 工程未引入 `esp_http_client` / TLS 证书配置 | P2 引入（IDF 自带）+ 固定 CA |
| 内部 RAM | 空闲约 187 KiB（待机）/ 130 KiB（视频播放中） | Wi-Fi + TLS + HTTP 是新增大头，需预算与实测 |
| 定时/循环 | `app.cpp` 应用任务 20 ms 一帧；页面为单例 `Page` | 语音状态机独立任务，UI 只读状态快照 |
| 主页 / 按键 | 主页 4 宫格；新板 8 键，主页未占用 `OkLong` | 语音入口：主页第 5 宫格「语音」+ 主页长按 OK |
| 媒体库 | `Media::Library`（`Catalog.tracks/stories/categories`，上限 2000 曲/1024 故事，PSRAM 快照）；`Media::Playlist::select/seekPath`；`App::playCurrent/openStory` | **语音点播直接复用这套索引与接口**，不需要另建媒体库 |
| 视频库 | `Video::LibraryCache`（`/video` 下 `Entry.path/title/group`，上限 512）；`App::setCurrentVideo` | 点播视频复用视频列表索引 |
| 家长控制 | `Persistence::ParentalPolicy`：`lock()` 返回 `None/DailyLimit/Bedtime/Remote/ClockRequired/Unavailable`；`childLocked()`；`storyAllowed()/categoryAllowed()`；`parentalTick(playing)` 按秒累计；`App::playbackAllowed()` 是统一播放门 | 语音入口、会话中段、点播候选都必须过同一套门；**固定提示音也必须在锁内可播** |
| 分区 | factory ~7.9 MB；OTA 双 6 MB + `assets` 3.9 MB（未挂载） | P4 模型用 `assets` 或新划 `model` 分区（见 §6.7） |
| 功耗 | `Power::loop` 管息屏/深睡；深睡受 `STORYBOX_POWER_CUTOFF_VERIFIED` 门控 | 新增 `voice_active` 输入；常开唤醒词与续航冲突需策略 |

结论：EEPROM、Wi-Fi、HTTP、麦克风采集四块**从零补**；页面框架、按键、播放器、媒体索引、家长策略、电源、
BLE/USB 协议可直接挂接。

## 3. 设计原则：学小智什么、不学什么

**借鉴**：
- 设备只做入口与编排，ASR/LLM/TTS 交给云端；
- 本地唤醒词 + 本地 VAD 结束录音；
- 流式 LLM → **分句** → 流式 TTS → 边合成边播放，首句优先；
- 打断（barge-in）与 abort 语义（停播 + 丢弃在途响应）。

**不照搬**：
- 不用小智固件、不用其官方服务器、不做激活码/OTA 引导流程；
- 不做 MQTT+UDP、不做自定义 WebSocket 协议（**直连官方 HTTPS 接口**）；
- 设备端不做 MCP Server：本地能力直接函数调用（P2 本地意图直通 + P3 tool calls 兜底）；
- 不做表情/情绪系统（首版文字 + 状态动画，贴合现有 320×240 主题）。

## 4. 总体架构（设备直连 DeepSeek 官方 API）

```text
┌──────────────────────────── 设备（ESP32-S3）─────────────────────────────┐
│  按键（P2）/ WakeNet「你好小安」（P4）                                    │
│      ▼                                                                    │
│  ① 家长门控 voiceGate()：锁/童锁 → 播本地固定提示音（不联网、不进语音页） │
│      ▼ 通过                                                               │
│  components/app   pages_voice（状态/文字/动画）← 只读快照，主循环 20 ms   │
│      ▼                                                                    │
│  components/ai                                                           │
│   ├─ AiConfig       EEPROM(SBAI 双槽)：key / base_url / model / voice /   │
│   │                 wake_word / flags                                     │
│   ├─ DeepSeekClient esp_http_client + TLS：ASR / LLM(SSE) / TTS(流式读)   │
│   ├─ LocalIntent    纯本地：ASR 文本 → 点播/控制意图 → 命中直接起播       │
│   ├─ AiSession      状态机：录音→VAD→ASR→[本地意图?起播 : LLM流→分句→TTS] │
│   ├─ VoicePrompts   内嵌固定音频（童锁/超时/无密钥等）→ 本地 PCM 播放     │
│   └─ 历史/提示词     系统提示词（Flash 常量）+ 最近 N 轮（PSRAM）         │
│      ▼                                                                    │
│  components/voice  MicInput（16k+VAD+预滚）/ TtsPlayer（PCM 抖动缓冲）    │
│                    WakeWord（P4：esp-sr AFE + WakeNet，只输出事件）       │
│      ▼                                                                    │
│  components/audio  Audio::Engine（I2S_NUM_0：按需 TX / RX）              │
│      ├─ Playback（MP3，现有）  ├─ 语音录音 16k  └─ TTS/提示音 16–24k      │
└───────────────────────────────────────────────────────────────────────────┘
                     │ Wi-Fi STA + HTTPS/TLS（443）
                     ▼
        api.deepseek.com
          POST /v1/tools/asr        （multipart: WAV → JSON text）
          POST /chat/completions    （stream=true，SSE，P3 起带 tool calls）
          POST /v1/tools/tts        （text+pcm → 响应体流式裸 PCM 24k）
```

### 4.1 一次交互的时序（含本地意图分叉与固定音频门控）

```text
唤醒（P2 按键 / P4 WakeNet「你好小安」）
   │
   ├─ voiceGate() != None ──▶ 播固定音频（童锁/超时…）→ 返回原界面（不录音、不联网、不扣配额）
   ├─ 未配置 API Key ──────▶ 屏显「请先配置 API Key」+ 可选固定提示音 → 返回
   ▼
VoicePage「聆听中」；MicInput 16 kHz + 300 ms 预滚 ──▶ 本地 VAD（尾静音 600 ms / 最长 15 s）
   │ 停止，封 WAV 放 PSRAM
   ▼
POST /v1/tools/asr ──▶ {"text": "..."}
   │ 空文本 → 提示没听清回待机
   ▼
LocalIntent 解析（<50 ms，纯本地）：
   ├─ 点播命中（音乐/故事/视频）──▶ 过滤家长允许列表 → 进入对应播放器页并起播（退出语音页、不播确认音）
   ├─ 控制命中（暂停/继续/停止/下一首/上一首/音量/回主页）──▶ 直接执行 → 回待机
   ├─ 被允许列表禁止 ──▶ 播固定音频/提示「这个现在不能听哦」→ 回待机
   ├─ 歧义/低分 ──▶ 屏显候选（P3 起可再问一句，或转 LLM tool call）
   └─ 未命中 ──▶ LLM 对话：
        POST /chat/completions（stream=true，messages=system+history+user）
          │ 逐行读 SSE，累积 delta.content；按句切分（。！？；\n，首句阈值更短）
          ├──▶ 每句 → TTS 队列 → POST /v1/tools/tts {format:"pcm"} → 流式 PCM 24k → 抖动缓冲 → 增益 → I2S
          └──▶ 同时按句更新页面文字
          │（P3 起：LLM 返回 tool_calls → 本地起播/控制 → 结果回填再取口语回复）
          │ LLM 结束 & TTS 播完 → 入历史 → 回待机（空闲 10 min 清历史）
          │
        ├─ 会话中段 voiceGate() 变为锁定 ──▶ abort HTTP、清队列、停 I2S → 播固定音频 → 退出语音页
        └─ 打断：OK 键（录音中→取消；播放中→abort）→ 关 HTTP、清队列与缓冲、停 I2S
```

### 4.2 直连官方 API 的取舍与安全边界

**收益**：少一个进程/服务器部署维护、无公网入口；少一跳 RTT；本地能力直接函数调用。

**代价与对策**：

| 代价 | 说明 | 对策 |
| --- | --- | --- |
| API Key 在设备上 | AT24C512C 明文；物理接触即可通过 I2C/编程器读出；Flash 加密保护不了外部 EEPROM | **专用 Key** + 控制台额度上限/监控/吊销；不写日志；BLE/USB 只写不读；后续可灌胶 |
| 设备跑 TLS + 三段 HTTP | 代码量、RAM、握手耗时 | 固定 DeepSeek 根 CA（不用整包 bundle）；复用 HTTP 客户端/连接；大缓冲落 PSRAM |
| 安全/内容策略在设备上 | 无网关可做审核/限流/审计 | 固定提示词 + 开启 DeepSeek 内容安全参数 + 家长策略；提示词改动需 OTA |
| 换模型/改提示词要改配置或 OTA | 无服务端灰度 | `AiConfig` 留 `model`/`voice`/`wake_word`/`flags`；提示词首版固件常量 |
| 网络/云端故障直接影响体验 | 无本地降级 | 错误态清晰 + 自动回本地播放器；**点播确认/门控提示音全部本地，不依赖网络** |

## 5. DeepSeek 接口直连细节（2026-12 核对）

| 能力 | 接口 | 关键约束 | 设备端用法 |
| --- | --- | --- | --- |
| LLM | `POST https://api.deepseek.com/chat/completions`，OpenAI 兼容；`deepseek-flash` | 流式、tool calls；**关 thinking** | `stream:true`；system 放 Flash 常量 + PSRAM 历史 + 本轮文本；`max_tokens` 约 200；P3 起带 `tools` |
| ASR | `POST https://api.deepseek.com/v1/tools/asr`，`multipart/form-data` 字段 `file` | WAV(16-bit PCM，8k–48k，只识别左声道) 或 Ogg Opus；≤8 MiB、≤120 s；**非流式**；50 并发 | 16 kHz 单声道 WAV 上传；录音上限 15 s（≈480 KB）；响应取 `text` |
| TTS（REST，主用） | `POST https://api.deepseek.com/v1/tools/tts`，JSON `{text, voice_id, format:"pcm"}` | 响应体**流式**裸 PCM（16-bit 单声道 24 kHz）；≤10,000 计费字符且 ≤64 KiB；`filter_markdown` 默认 true | **按句请求**，边读边播；**先打通此路径** |
| TTS（WS，可选） | `wss://api.deepseek.com/v1/tools/tts?voice_id=stella&format=pcm` | 文本分片 + `finish_text`；二进制即 PCM；60 s 无文本断开 | 首版不用；REST 首音不达标再评估 |
| 音色 | `stella`（女声，默认）、`tide`（男声）；不支持语速 | — | 首版 `stella`；`AiConfig.voice` 可换；**`TtsBackend` 抽象，后续换其他模型/供应商** |
| 内容安全 | Chat 接口安全参数（可开关） | 儿童产品建议开 | P2 验证延迟/拒答影响后定默认 |
| 证书 | `api.deepseek.com` 根 CA | `esp-tls` 校验 | P0 确认哪张根证书；嵌入单证书省 ~64 KB Flash；**不关闭校验** |

**计费参考（2026-12 限时五折价）**：ASR $0.058/小时（按秒）；TTS $0.225/万计费字符（汉字×2）；
LLM 输出 $0.6/百万 token（谷时）。粗估每天 10 轮、每轮说 4 s、答 40 汉字：ASR < $0.001、
TTS ≈ $0.018、LLM 可忽略，约 **$0.02–0.04/天**；点播与控制走本地意图，**不产生 LLM/TTS 费用**。

**延迟预期（P0/P2 实测回填）**：

| 阶段 | 预估 | 说明 |
| --- | --- | --- |
| 尾静音判定（VAD） | 0.5–0.8 s | 可调；太短会截断 |
| 上行 5 s WAV（160 KB）+ ASR | 0.9–2.3 s | 非流式，无法边说边识别 |
| 本地意图点播 | **< 0.05 s** | 仅一次 ASR，不等 LLM/TTS |
| LLM 首字 | 0.3–0.8 s | 关 thinking、短系统提示；首次 TLS 握手另加 0.2–0.4 s |
| TTS 首帧 | 0.2–0.6 s | 首句短（提示词约束「先回答，再解释」） |
| **说完 → 第一声（对话）** | **约 2–4 s** | 直连；想再快只能换流式 ASR |
| **说完 → 点播起播** | **约 1–2.5 s** | 省掉 LLM+TTS 两跳 |

**错误处理（统一映射）**：`400`（格式/空文本/内容风险）、`413`（>8 MiB）、`429`（退避 0.5–1 s 重试 1 次）、
`503/504`（重试 1 次后报「服务忙」）、TLS/DNS/超时（报「网络不可用」）。超时：连接 5 s；ASR 总 20 s；
LLM 首字节 10 s、空闲 15 s；TTS 首字节 5 s、空闲 10 s。TTS 响应体中途截断：已播不回滚，未播句提示错误。

## 6. 设备端改造

### 6.1 音频：I2S 模式与所有权（P1 验证硬件）

- 新增 `Audio::Engine`（或把 `PcmOutput` 改为受管端口），按需三种模式：
  - **RX-only 16 kHz**：`i2s_new_channel(&cfg, nullptr, &rx)`，ESP32-S3 主模式出 BCLK/WS，DIN=47；
    功放 `SD_MODE` 保持低；ICS-43434 为 24-bit 数据，用 **32-bit slot（左声道）**，读到后右移转
    16-bit 单声道 + 去直流/轻量高通；
  - **TX-only 16/24 kHz**：TTS（24k）与固定提示音（16k 或 24k），16-bit 单声道复制到 L/R；功放
    时序沿用现有「先配通道再开功放、先停写再关功放」防 POP；
  - **全双工 16 kHz**（P4 以后才可能用到）：同一对句柄广播 BCLK/WS；TX 需与 RX 共用 32-bit slot，
    MAX98357A 兼容性在 P4 前验证。
- **P1 只验证 RX-only 16 kHz 录音**，最小风险路径。
- 交接：语音会话前 `App::stopPlayback()`、停视频，等 `PlaybackState::Stopped` 且 `Video::busy()==false`；
  `Audio::Engine` 串行所有权（Playback / 录音 / TTS & 提示音 三者互斥）；会话期间拒绝 NFC/BLE 播放指令；
  会话结束释放 I2S，Playback 下次 `play()` 重开。
- 固定提示音走与 TTS 相同的 TX 通路但不经过网络。

### 6.2 EEPROM 驱动与 AI 配置记录（P1，新增）

**硬件事实**：AT24C512C，I2C 0x50，64 KiB，2 字节字地址，**128 字节页写**，写周期 ~5 ms；
E0–E2 与 WP 接地；全片未使用。

**驱动**（`components/board/include/eeprom_device.h` + `eeprom_device.cpp`，仿 `FramDevice`）：
- `begin(i2c_master_bus_handle_t)`：仅当 `profile.eeprom_address != 0` 允许；**不做全片写探测**
  （旧板 0x50 是 FRAM bank 别名，profile 为零直接返回不可用）；
- `read(offset, data, size)` 随机读跨页；`write()` 按 128 B 页边界拆分 + ACK 轮询（最坏 8 页×5 ms≈40 ms），
  边界检查；全部走 `Board::sharedI2c()`，写只在配置命令时发生，不在主循环里写。

**记录布局（双槽 A/B 防掉电）**：
```text
区域 0x0000–0x07FF（2 KiB）：Slot A @0x0000，Slot B @0x0400，每槽 1024 B
  struct AiBlob {
    char     magic[4];      // "SBAI"
    uint8_t  version;       // 1
    uint32_t seq;           // 递增序号
    uint16_t payload_len;
    uint8_t  payload[];     // 定长字段，避免解析歧义
      api_key[160]          // "sk-..."，≤159 字节，NUL 结尾
      base_url[96]          // 默认 "https://api.deepseek.com"
      model[32]             // 默认 "deepseek-flash"
      voice[8]              // 默认 "stella"
      wake_word[24]         // 默认 "你好小安"（仅显示/配置文本，模型在 assets 资源包/model 分区）
      uint8_t flags         // bit0 安全过滤, bit1 允许语音, bit2 唤醒词开关
    uint32_t crc32;         // 覆盖 magic..payload
  }
```
- 启动/配置变更读两槽，选 CRC 合法且 `seq` 最大；写入写**另一槽** → 读回校验 → 成功才生效。
- Key 只在内存中使用，**不上日志**；`ai status` 只回 `configured` + 掩码尾 4 位；无读回命令；
  清除时写失效 magic 并清 RAM。开发期**不设编译期内置 Key**。

### 6.3 新增 `components/ai/`（直连官方 API、本地意图与编排）

| 文件 | 职责 |
| --- | --- |
| `ai_config.{h,cpp}` | EEPROM `AiBlob` 读写/校验/双槽/掩码；依赖 `eeprom_device` |
| `http_tls.{h,cpp}` | 公共 HTTP 封装：固定 CA 校验、超时、keep-alive 复用、错误映射 |
| `sse_parser.{h,cpp}` + `deepseek_llm.cpp` | LLM 请求与 SSE 逐行解析（纯逻辑可主机测试）；忽略 `reasoning_content`；P3 起解析 `tool_calls` |
| `deepseek_asr.cpp` | multipart + WAV 头构造（PSRAM）；POST；解析 `text`/`duration_ms` |
| `deepseek_tts.cpp` | 按句 POST、响应体流式 PCM、取消/错误码；实现 `TtsBackend`（§6.4） |
| `sentence_split.{h,cpp}` | 分句与首句阈值：`。！？；\n` 优先，超 N 字强制切；纯逻辑可测 |
| `local_intent.{h,cpp}` | **本地意图解析**：ASR 文本 → 点播（音乐/故事/视频）/ 控制（暂停/继续/停止/切曲/音量/主页）/ 未命中；归一化、打分、歧义判断；纯逻辑可测（§6.8） |
| `voice_prompts.{h,cpp}` | **本地固定提示音**：内嵌 PCM 数组 + 播放（§6.9） |
| `ai_session.{h,cpp}` | 状态机：`Idle→Connecting→Listening→Recognizing→(PlayingLocal)→Thinking→Speaking→Idle/Error`；录音上限、超时、abort、重试、历史、**每步门控** |
| `prompt.cpp` | 系统提示词：儿童故事盒角色、短句口语、不用 Markdown/表情、1–3 句、不知道就说不知道、拒答不适宜内容、先给结论、P3 起给出 tool 用法 |

编排要点：
- **ASR**：录音结束 POST 一次；上传体 = WAV 44 B + PCM（PSRAM）；响应 `text`。
- **LLM**：`stream:true`，按 `\n` 切行再 `cJSON_Parse`，不跨 TCP 块切 UTF-8；`delta.content` 追加到
  显示缓冲并送分句器；`finish_reason` 或 `data: [DONE]` 结束。
- **TTS**：分句入队（深度 2–3），单 worker 保序；`esp_http_client_read` 读 1–2 KB 进 PSRAM 抖动缓冲
  （目标 0.8–1.5 s 余量），24 kHz 写 I2S；`abort` 关句柄并清队列。
- **历史**：PSRAM 保存最近 6 轮（≤4 KB 字符预算）；退出语音页或空闲 10 min 清空。
- **音量**：TTS/提示音走现有 `applyGain()` 曲线，且受 `App::clampVolume()` 限制。

### 6.4 TTS 先打通 DeepSeek，后端留抽象

- P2 只实现 `DeepSeekTts : TtsBackend`（`synth(sentence, onPcm) → ok/cancel/error`）。
- `TtsBackend` 是 `components/ai` 内的一个小接口（相当于函数表）：请求组帧、流式 PCM/音频块、取消、
  错误映射由实现负责；`AiSession` 与播放器只依赖接口。
- 换模型/换供应商时只新增一个后端实现 + `AiConfig` 选择字段（或编译期宏）；播放器若遇到非 24 kHz PCM
  由后端统一重采样/转码到 24 kHz 输出，上层无感。
- 后续候选（仅记录，不实现）：其他中文 TTS API、本地轻量 TTS、自建网关 TTS；DeepSeek 的 `tide` 男声
  也只需要改 `AiConfig.voice`。

### 6.5 应用层集成（`components/app`）

- 新页面 `pages_voice.cpp`（`createVoicePage()`）：状态区（待机/在听/识别中/思考中/回答中/网络错误/
  未配置密钥）、识别文本一行、回复按句滚动（点播命中即离开语音页进入对应播放器）；`Ok` 开始/结束/打断，
  `OkLong` 退出；`Home` 回主页（`HomeLong` 强制退出）；音量± 全局生效。
- 入口：主页第 5 宫格「语音」+ 主页长按 `Ok`；P4 唤醒词从任意页唤起并返回原页。
- `App::start()`：按 `CONFIG_STORYBOX_AI` 启动 `AiConfig`（读 EEPROM）与 `AiSession`；未配置密钥时
  不阻塞启动与本地播放。
- 会话前停播放/视频并等 I2S 释放；会话中 `Power::Inputs.voice_active=true`（不息屏、不深睡）；
  结束恢复。
- **统一门控**：新增 `App::voiceGate()`，唤醒/按键/点播/会话循环全部调用它（§6.9）。

### 6.6 网络与密钥下发

- 启动 `WifiService`（补 `esp_netif_init`/事件循环/DHCP 重试）；STA 凭据存 FRAM 新记录或 NVS
  （不塞进已满的 `SettingsRecord` 16 B）。
- 两条带外通道共用同一配置逻辑：
  - **USB `hostlink`** `ai` 路由：`{"cmd":"ai","action":"status"}` → `{configured, key_tail, base_url,
    model, voice, wake_word}`；`key` → 写 EEPROM；`clear`；`test` → 轻量 HTTPS 验证网络+Key；
    `wake_word` → 写 `AiConfig.wake_word` 显示文本（模型文件另走分区写入）。
  - **BLE** 命令白名单增加 `ai`（沿用 token 鉴权，行 1024 B 足够）；小程序加「AI 设置」入口。
  - 设置页只读显示「AI 密钥：已配置（…a1b2）/ 未配置」与语音开关，不提供输入。
- 证书：启用 `CONFIG_MBEDTLS_CERTIFICATE_BUNDLE=y` 或仅嵌入 DeepSeek 根 CA；`crt_bundle_attach`
  或固定证书校验，**不关闭校验**（避免中间人窃取 Key）。

### 6.7 唤醒词：首版「你好小安」，后续如何换词（P4）

**先回答"小智是否支持改唤醒词"**：小智 v2.5.2 确实支持换词，但有三条路径，**都不是在设置页输入文字就即时生效**：
1. **预置 WakeNet 词**：`menuconfig` 选择（需重新编译烧录）；或打成一个 `assets.bin` 写进 `assets` 分区，
   换文件即可换词、不改应用代码（要求分区表带 `assets` 分区）。
2. **MultiNet 自定义唤醒词（ESP32-S3）**：`Wake Word Implementation Type = Multinet model (Custom Wake Word)`，
   `CUSTOM_WAKE_WORD` 用空格分隔拼音（如 `xiao an xiao an`）、`CUSTOM_WAKE_WORD_DISPLAY` 显示文本、
   `CUSTOM_WAKE_WORD_THRESHOLD`（1–99，越小越灵敏）；也可打进 `assets.bin` 的 `multinet` 字段。
   好处：不用等乐鑫定制；代价：这是"命令词识别当唤醒词"，常驻资源高于 WakeNet，误唤醒/长期稳定性
   要压测，需调阈值。
3. **定制 WakeNet 模型**（乐鑫 TTS 样本定制，2–3 周、一次性费用）做任意词。

**esp-sr 官方词库里的现成词（2026-11 列表，S3 用 WakeNet9）**：本项目选定的 **「你好小安」
`wn9_nihaoxiaoan_tts2`**（4 音节，免费、无周期、WakeNet9 支持 S3）；同类还有「你好小智」
`wn9_nihaoxiaozhi_tts`，以及叠词模型 `wn9_xiao3feng1xiao3feng1_tts3`（小峰小峰）、
`wn9_xiaolongxiaolong_tts`（小龙小龙）、`wn9_xiaoluxiaolu_tts2`（小鹿小鹿）等；官方词库没有「小安小安」原词。

- **首版（P4）**：`wn9_nihaoxiaoan_tts2`「你好小安」（WakeNet9，S3 支持，官方开放词，免费），
  `AiConfig.wake_word` 默认 `"你好小安"`。先跑通 AFE + WakeNet、唤醒率/误唤醒、功耗、门控与
  "唤醒→录音→ASR"全链路，无需定制、无等待周期。
- **后续换词（按成本从低到高）**：
  1. **换官方预置词**（如「你好小智」`wn9_nihaoxiaozhi_tts` 或列表中其他词）：换模型文件/资源包 +
     改 `AiConfig.wake_word` 显示文本 → 重启，**零定制成本、无周期**；
  2. **MultiNet 拼音自定义**（若要「小安小安」原词）：`xiao an xiao an`，阈值可调，无需定制，但必须压测
     资源/误唤醒/稳定性，作为备选；
  3. **定制 WakeNet**「小安小安」：向乐鑫申请（TTS 样本路线 2–3 周、一次性费用；叠词建议带 1–2 个
     备份候选，单模型最多 5 词），效果/资源最稳。
- **模型放哪**：优先利用现有 **`assets` 3.9 MB 分区（未挂载）**做资源包，参考小智 v2.5.2 的 `assets.bin`
  思路，把唤醒词模型（+ P5 的固定提示音等）打包，换文件即可换词、**不用改分区表**；实现时核实 esp-sr
  从自定义分区/PSRAM 加载模型的写法。若加载受限，则退回 esp-sr 标准 `model` 分区（`partitions.csv`
  与 `partitions.ota.csv` 同步新增，≥1 MB），⚠️ 改分区表需记录恢复步骤并先做整片烧录验证。
- **能力边界**：WakeNet 不支持运行期输入任意文字即时生效；`AiConfig.wake_word` 只是显示文本。
  若将来要"手机小程序里改词"，只有 MultiNet + assets 资源包路径可能做到（仍受词表/资源/稳定性约束），留 P5 评估。
- 实现要点：`components/voice` 新增 `wake_word.{h,cpp}`，只做 AFE + WakeNet/MultiNet 输入 → 输出事件
  （`WakeDetected / Error`），不输出文本；空闲态 RX 16 kHz 常开，播放期间关闭监听（无 AEC）；
  唤醒→开始录音 <300 ms；功耗策略与设置开关见 §6.11（充电中/电量>30%/亮屏后 60 s 内才常开，默认可关）。

### 6.8 语音点播本地内容（主功能，P2 起）

**为什么走本地意图**：点播是高频主功能，必须**快、准、不花钱、不依赖 LLM 是否听话**；ASR 文本出来后
先本地判定，命中直接起播，未命中才交给大模型。同时避免 LLM 乱选内容或绕过家长允许列表。

**意图集合（首版）**：

| 类别 | 例（ASR 文本） | 动作 | 复用接口 |
| --- | --- | --- | --- |
| 点播音乐 | 「播放小星星」「我想听儿歌」「来首虫儿飞」 | 选分类/按曲名定位并起播 | `App::catalog()`、`Media::Playlist::select/seekPath`、`App::playCurrent` |
| 点播故事 | 「讲个小猪佩奇的故事」「播放xx故事」「听故事」 | 打开故事播放器 | 故事索引 → `App::openStory(index)` |
| 点播视频 | 「我要看小猪佩奇」「看动画片」 | 打开视频播放页 | `Video::LibraryCache` 快照 → `App::setCurrentVideo(index)` + 进入视频页 |
| 播放控制 | 「暂停」「继续」「停止」「下一首」「上一首」「大声点」「小声点」「回主页」 | 直接执行 | `App::pausePlayback/playCurrent/stopPlayback`、音量键逻辑、返回主页 |
| 禁止内容 | 命中但被允许列表禁止 | 固定提示音「这个现在不能听哦」 | `storyAllowed/categoryAllowed/playbackAllowed` |

**解析流程**（`local_intent.cpp`，纯逻辑、无 IO、可主机测试）：
1. 归一化：去空白/标点/语气词（"吧/呀/啊/哦/呢/嘛/一下"），繁简/全半角统一，数字与「第几首」；
2. 抽取触发意图：点播动词（播放/放/听/看/讲/来/我要/我想听…）+ 类型词（故事/儿歌/音乐/歌曲/视频/动画片）
   + 关键词（去掉动词/类型词/量词后的剩余文本）；
3. 候选打分（每个媒体库条目，上限扫描 2000+1024+512 条，纯字符串比较约 ms 级）：
   - 精确匹配标题 = 100；标题包含关键词 = 70 + 长度比；关键词包含标题（短标题）= 50；
   - 分类/目录/分组名命中 = 按该分类选第一个可用条目；
   - 可选的拼音首字母/全拼匹配（`nameId` 已有哈希思路，首版可只做子串，P3 按实测再加拼音）；
   - 类型词给对应库加权：说"故事"优先故事库，说"看"优先视频库；
4. 置信度决策：`top1 ≥ 阈值 且 top1 - top2 ≥ 间隔` → 直接起播；否则若 top1 在候选列表内 → 屏显候选
   （P3 起可播报「找到几个，你想听哪一个」并把候选编号显示，再听一轮选择）；无候选 → 未命中；
5. **强制过滤**：候选先过 `App::playbackAllowed()`（全局锁）、故事过 `storyAllowed(index)`、音乐过
   `categoryAllowed(category)`，视频若未来纳入允许列表同样过滤；被禁内容不呈现、不播报、不播放；
6. **命中点播后：直接进入对应播放器页面并开始播放**（音乐→音乐播放页；故事→故事播放页；视频→
   视频播放页），不留在语音页、不播确认音、不请求 LLM/TTS。页面用**替换**方式（语音页出栈，返回键
   回到进入语音前所在的页面/主页），避免按返回又回到语音页；复用现有「从列表进入播放器」的同一路径
   （`App::playCurrent` / `App::openStory` / 视频打开函数），组装成 `App::openPlayerFor(Intent)` 统一入口。
   I2S 先由语音会话交还 Playback/视频通道，再跳转起播。若来自唤醒词入口（当前不在语音页），同样
   直接落到对应播放器页面，不在语音页停留。

**命中失败/歧义时才走 LLM**：P2 仅做本地未命中 → 直接进 LLM 问答（不带 tools）；P3 给 LLM 带
`tools`（`play_local(query, type)`、`media_control(action)`、`set_volume(delta)`、`go_home`），模型调用
→ 走**同一套 LocalIntent 执行函数**（含允许列表过滤）→ 结果回填 `role:"tool"` 得到口语回复。
P5 不提前，P3 完成即可。

**离线场景**：点播仍需联网 ASR（除非未来做离线命令词）；网络不可用时提示「网络不可用，可以用按键选择」，
本地播放与控制不受影响。

### 6.9 家长门控与本地固定音频（P2 起）

**目标**：童锁或 `PolicyLock != None`（`DailyLimit` 用完 / `Bedtime` / `Remote` / `ClockRequired`）
时，语音**只回答固定音频**，不进入大模型链路（不录音、不传云端、不调用 ASR/LLM/TTS、不显示语音
对话页、不扣配额）。

**固定音频资源**（`components/ai/voice_prompts.cpp`）：
- 16-bit 单声道 PCM 内嵌 `const` 数组（首版采样率 24 kHz 与 TTS 同通路；3–5 s ≈ 144–240 KB/条，
  3 条 ≈ 0.5 MB，OTA 槽 ~6 MB 可容纳；P5 可改放 `assets` 分区用 `esp_partition` 直读）。
- 用 DeepSeek TTS（P0 阶段用 `stella`）生成后固化为 PCM 数组入库；**文案与音频同 commit**；
  后续换音色/文案需重新生成。播放经 `Audio::Engine` TX-only，**不联网、不依赖 API Key**，
  音量受 `clampVolume()` 限制。
- 首版清单：

| 资源 | 触发 | 文案（建议） | 时长 |
| --- | --- | --- | --- |
| `prompt_child_lock` | `childLocked()`（童锁）或 `!parentalReady()` | 「小朋友，语音功能现在被锁住了，请找爸爸妈妈帮忙打开吧。」 | ≈5 s |
| `prompt_time_limit` | `PolicyLock::DailyLimit / Bedtime / Remote / ClockRequired` | 「今天的使用时间到啦，明天再来和我聊天吧。」 | ≈3.5 s |
| `prompt_forbidden_content` | 点播被允许列表禁止 | 「这个现在不能听哦，换一个吧。」 | ≈2 s |
| `prompt_no_key`（可选） | 未配置 API Key 且用户触发语音 | 「语音功能还没有开通，请找爸爸妈妈设置一下。」 | ≈3 s |
| `prompt_beep`（可选） | 唤醒确认（点播已定为直接进播放器、不播确认音） | 短提示音（可省略） | <0.5 s |

**门控检查点（必须全部走 `App::voiceGate()`，新入口不得绕过）**：
1. **入口**（按键/主页长按/唤醒词）：`voiceGate() != None` → 不进语音页、不改屏、不初始化 I2S RX；
   直接播放对应固定音频（若正在播放本地音乐则先淡出/暂停再播，或直接叠播——按实测决定，默认先暂停）；
   记日志（无隐私内容）。冷却：同一门控原因 10 s 内重复触发只播一次（P3 加，防小孩连环唤醒）。
2. **ASR 请求前**：`voiceGate()` 复查（防止入口通过后童锁被家长远程加上/配额刚到）。
3. **点播/控制执行前**：复用门控；被禁内容播 `prompt_forbidden_content`。
4. **会话循环每轮**（LLM 流式/TTS 播放中）：发现锁定 → `AiSession.abort()` 关 HTTP、清队列、停 I2S
   → 播 `prompt_time_limit`（若与入口原因不同用对应音频）→ 退出语音页 → 回调用前页面。
5. **计费**：语音会话（Listening 起到回待机）期间，`App` 主循环调用 `parentalTick(true)`
   （把现有 `playing || voiceActive` 合并，按秒累计）；点播起播后按正常播放计费；播固定音频
   不计费且不累计（避免"被锁→播提示→又消耗时间"的悖论）。
6. **唤醒词（P4）**：WakeNet 事件必须在锁屏/门控下同样触发 `voiceGate()`，不能从锁屏唤起对话页。

**与锁屏的关系**：按键正常情况下到不了语音入口（锁屏已拦住），此处是**兜底**；唤醒词则直接暴露
在锁屏之上，所以第 1/6 点尤其关键；P4 验收需专门测「童锁下唤醒词触发 → 只有固定音频、屏幕不变」。

### 6.10 资源预算（P2 起每次实测记录）

| 资源 | 现状 | 预计增量 | 措施 / 门限 |
| --- | --- | --- | --- |
| 内部 RAM | ~187 KiB 待机 / ~130 KiB 视频 | Wi-Fi+lwIP 30–60 KiB；TLS 每连接 10–20 KiB 内部 + 大缓冲 PSRAM；HTTP 栈 6–8 KiB | `CONFIG_SPIRAM_TRY_ALLOCATE_WIFI_LWIP=y`；降 Wi-Fi 缓冲；语音前停视频；必要时会话中暂停 BLE 广播（释放 ~46 KiB）；**门限：待机+Wi-Fi ≥60 KiB；ASR/LLM/TTS 各阶段 ≥25 KiB** |
| PSRAM | 8 MB，约 7.7 MB 空闲 | WAV ≤480 KiB；TTS 抖动缓冲 ~96 KiB；历史 ≤4 KiB；异步本地意图临时缓冲 | 全走 PSRAM；`logHeap` 增各阶段输出 |
| Flash | 镜像 2.70 MB；OTA 槽 6 MB | ai 组件 + HTTP/TLS +80–200 KB；单 CA ~2 KB；**固定音频 ~0.5 MB**；唤醒词模型资源包 ~1–1.5 MB（优先放 `assets`，否则 `model` 分区） | 放 `assets` 时不动分区表；放 `model` 时独立核算 |
| 启动 | 现有启动日志 | 读 EEPROM 几 ms（不阻塞）；无启动网络请求 | 启动不做唤醒词加载之外的额外工作 |
| 延迟 | — | 见 §5 | 每轮记录 VAD / ASR / 本地意图 / LLM 首字 / TTS 首帧 / 首音，写验收日志 |

### 6.11 功耗与唤醒策略（P4）

- 常开唤醒词要 I2S + CPU + WakeNet 持续运行，是续航最大变量：
  - 默认策略：仅「充电中 或 电量 > 30% 或 屏幕亮起后 60 s 内」开唤醒词，其余仅按键唤起；
  - 设置页/EEPROM 加「语音唤醒」开关（`AiConfig.flags`），默认按上述策略自动；
  - 空闲可保持 `WIFI_PS_MIN_MODEM` 降首句延迟，或断开来省电，P4 实测再定；
  - P4 必须记录待机/监听/会话三种电流；会话（联网+TLS+播放）功耗计入整机续航预算。

## 7. 分阶段路线图

### P0 官方 API 验证与基线（纯 PC）
- 调通 DeepSeek 三个接口：ASR 传 16 kHz WAV；LLM SSE（确认关 thinking 参数、安全参数）；TTS REST
  `format:"pcm"`（确认 16-bit 单声道 24 kHz；试听 `stella`/`tide`）。
- 草拟儿童故事盒系统提示词；确认根 CA 证书、Key 额度设置；**顺手合成 §6.9 的固定提示音原始音频**。
- 记录 5 个典型问题各阶段耗时与首音延迟、成本量级；写入 `docs/` 供实现照抄字段清单。
- 完成标志：实测数据与字段清单入库；固定提示音 PCM 素材生成。

### P1 设备硬件基础验证件（不联网，可并行）
- **音频**：RX-only 16 kHz 最小验证（诊断构建）：录 5 s WAV 存 SD → PC → DeepSeek ASR 听写；
  确认 ICS-43434 32-bit slot、增益、底噪、削波、3 m 识别率（含儿童音色样本）。
- **EEPROM**：`EepromDevice` + 双槽 `AiBlob` 读写/掉电测试；写 Key → 重启读回 → `ai status` 掩码；
  **legacy 板确认门控生效（不碰 0x50）**。
- （可选）后续扩展准备：官方词库还有其他 WakeNet9 词可直接换（如「你好小智」`wn9_nihaoxiaozhi_tts`）；
  若将来想要「小安小安」原词，再评估 MultiNet 拼音自定义或向乐鑫定制（2–3 周）。
- 完成标志：录音识别短句正确率 ≥95%；EEPROM 稳定、旧板无副作用；写入 `docs/changes/`。

### P2 按键端到端：对话 + 语音点播 + 家长固定音频（核心里程碑）
- 内容：
  1. `Audio::Engine`（RX 16k / TX 24k 切换 + 16k 提示音），`Playback` 交接 I2S；
  2. 启动 `WifiService` + 凭据存储；`esp_http_client` + 固定 CA；
  3. `components/ai`：`AiConfig`、ASR、LLM SSE、TTS REST（`TtsBackend`）、`AiSession`、提示词与历史；
  4. `components/voice`：`MicInput`（环形缓冲/预滚/手动或简单 VAD 结束）、`TtsPlayer`；
  5. **`LocalIntent` + 点播执行**：音乐/故事/视频点播（命中即跳对应播放器页并起播）、播放控制、歧义候选显示、允许列表过滤；
  6. **`VoicePrompts` + `App::voiceGate()`**：入口/每条请求前/会话中段门控，固定音频播放与计费口径；
  7. `pages_voice.cpp` + 主页第 5 宫格 + 长按 OK + `Power::Inputs.voice_active`；
  8. USB/BLE `ai` 配置路由 + `tools/set_ai_key.py`。
- 完成标志：
  - 对话：按 OK 说一句话，2–4 s 内听到 `stella` 中文回答，文字同步；播放中进入能干净停播；
  - 点播：说「播放小星星」「讲个小猪佩奇的故事」「我要看小猪佩奇」能由本地意图直接**进入对应播放器页面并起播**（<2.5 s，返回键回主页/原页而非语音页），
    说「暂停」「下一首」「大声点」立即生效，**不产生 LLM 请求**；被禁内容不播、只播提示音；
  - 门控：童锁/每日时长用完/就寝/远程锁定 4 种状态下，按键与长按 OK 均只播固定音频（无 HTTPS 请求、
    不进语音页、配额不增加）；会话中途置超时能中止并播提示音；
  - 连续 20 轮无内存下降/死锁；内部 RAM 达门限；断网/超时/429/空识别/未配置 Key 均有明确提示；
    Key 不出现在任何日志与状态回包；
  - 构建：`CONFIG_STORYBOX_AI` + 独立构建目录；legacy 可编译。

### P3 体验与稳健性
- 本地 VAD 自动端点（噪声底自适应、尾静音 600 ms、最短/最长录音）；首句优先与分句阈值调优；
- OK 打断（关 HTTP、清队列、停 I2S）；TTS 抖动缓冲与 underrun 处理；keep-alive 连接复用；
- 点播增强：拼音/模糊匹配、候选播报与二轮选择、门控提示音 10 s 冷却；
- LLM **tool calls 兜底**（`play_local/media_control/set_volume/go_home` → 复用同一执行函数与过滤）；
- 语音页动画文案、自动回原页、错误重试与降级；弱网测试（限速 200 kbps、丢包 2%）。
- 完成标志：不说话 1.5 s 自动提交；打断 300 ms 内停声；目标词点播 Top1 命中率（自建 50 条测试集）
  ≥90%，误播率 0；歧义能澄清；弱网不卡死。

### P4 离线唤醒词「你好小安」（首版；后续可换词）
- 内容：引入 `espressif/esp-sr`；优先走 **`assets` 资源包**（不改分区表；加载受限再退回 `model` 分区，两套
  分区表同步改并记录恢复步骤）；pack 入官方开放词「你好小安」`wn9_nihaoxiaoan_tts2`；
  `components/voice/wake_word.{h,cpp}`：AFE + WakeNet 只输出事件；
  空闲 RX 16 kHz 常开，唤醒后直接进 Listening；唤醒→录音 <300 ms；功耗策略与「语音唤醒」开关；
  **门控下唤醒词只播固定音频**（§6.9 第 6 条）；`AiConfig.wake_word` 显示「你好小安」。
- 完成标志：「你好小安」在 1–3 m、安静/电视噪声/儿童声线下唤醒率与误唤醒率达标（记录每小时误唤醒次数）；
  待机/监听/会话电流记录；童锁下触发只播固定音频且屏幕不变；唤醒→录音→ASR 端到端跑通。
  不达标则调阈值/检测模式，仍不达标保留按键入口、唤醒词默认关闭。
- 后续换词（本轮不做）：按 §6.7，换官方 WakeNet 词（替换模型/资源包 → 改 `wake_word` 文本 → 重启复测）；
  若要「小安小安」原词再评估 MultiNet 拼音自定义或定制。

### P5 产品化与长稳
- 点播覆盖与音色/提示音打磨（固定音频移 `assets` 分区可选）；用量/错误本地统计；家长策略口径定稿；
  可选：换官方/定制唤醒词（替换 assets 资源包或 model 分区，如「你好小安」换其他官方词）、
  唤醒词经 USB hostlink/OTA 下发、MultiNet 自选词（做进设置页）+ microWakeWord 路线评估；
  README/验收文档更新；连续 24 h 待机 + 日常使用长稳。
- 完成标志：24 h 无重启/泄漏；Key 掩码/清除/轮换流程走通；全量验收清单通过。

## 8. 风险与对策

| # | 风险 | 影响 | 对策 / 验证点 |
| --- | --- | --- | --- |
| 1 | API Key 明文在 EEPROM，物理接触可读出 | 盗用额度 | 专用 Key + 控制台限额/告警/轮换；不日志；BLE/USB 只写不读；接受物理边界 |
| 2 | 共用 BCLK/WS 的 ICS-43434 录音不成立/串扰 | 阻塞方案 | P1 先 RX-only 验证；32-bit slot 备选；全双工推迟到 P4 前再验 |
| 3 | TLS + Wi-Fi + BLE 挤爆内部 RAM | 播放回归/崩溃 | 6.10 措施 + 每次记 heap 门限；必要时会话中暂停 BLE 广播 |
| 4 | ASR 非流式首音慢 | 体验等待 | 缩短 VAD 尾音、首句短、分句 TTS、连接复用；点播/控制走本地意图不等 LLM；P0 实测不达标再评估流式 ASR |
| 5 | 点播误匹配/播错内容 | 体验差 | 阈值 + 分数间隔 + 候选澄清；50 条测试集；类型词加权；P3 拼音匹配 |
| 6 | 点播/工具调用绕过家长允许列表 | 儿童可听被禁内容 | 候选先过 `storyAllowed/categoryAllowed/playbackAllowed`；执行函数唯一入口强制过滤；测试用例覆盖 |
| 7 | 童锁/超时被唤醒词或新入口绕过 | 违反家长策略 | 所有入口/请求前/会话中统一 `voiceGate()`；固定音频不联网；P4 专门验收「童锁+唤醒词」 |
| 8 | 换词/定制唤醒词（如需「小安小安」原词） | 换词延期/误唤醒 | 首版直接用官方「你好小安」`wn9_nihaoxiaoan_tts2`（免费、无周期）；换其他官方词只换模型+改文本；要「小安小安」原词可选 MultiNet 拼音（免定制，需压测资源与误唤醒）或定制 WakeNet（2–3 周）；阈值可调，不达标保留「你好小安」或按键 |
| 9 | 改唤醒词预期错位（以为能随时改任意词） | 需求冲突 | 文档明确"换模型"边界；P5 再评估 MultiNet/microWakeWord；`wake_word` 文本与模型分离 |
| 10 | 无服务端，内容安全全靠提示词/参数 | 儿童看到不适宜内容 | 提示词强约束 + DeepSeek 安全参数 + `max_tokens` + 家长可关闭语音；必要时设备侧关键词拦截 |
| 11 | TTS 音色单一、无儿童音色、不可调语速 | 听感单一 | `TtsBackend` 抽象 + `voice` 配置；P0 试听后再定；后续换模型只换后端 |
| 12 | 常开唤醒词耗电/误唤醒；无 AEC 自触发 | 续航/夜里乱答 | 默认按键；唤醒词按电量/充电策略且可关；播放期间关监听；P4 实测 |
| 13 | 云端故障/限流无缓冲 | 语音不可用 | 错误态 + 本地播放不受影响；点播失败提示按键操作；429/503 重试 1 次 |
| 14 | 证书/域名变更、TLS 内存峰值 | 请求失败/崩溃 | 固定 CA 在 P0 确认；单测覆盖超时/证书失败；监控最大连续块 |
| 15 | 改分区表（如需 `model` 分区）破坏回滚 | 变砖风险 | 优先用现有 `assets` 分区；若必须新增 `model` 分区，P4 前做整片烧录验证并记录恢复步骤；两套分区表同步；先备份 flash |

## 9. 决策记录（已拍板 + 剩余待确认）

**已拍板（2026-12-29）**：

| # | 决策 | 结论 |
| --- | --- | --- |
| 1 | 语音入口顺序 | 先按键（P2），后离线唤醒词（P4） |
| 2 | 唤醒词 | 首版用 esp-sr 随附官方词「你好小安」`wn9_nihaoxiaoan_tts2`（WakeNet9，免费、无周期）；后续换词 = 替换模型/资源包 + 改 `wake_word` 文本；若要「小安小安」原词再选 MultiNet 拼音自定义或定制 WakeNet |
| 3 | TTS | 先打通 DeepSeek（`stella`）；`TtsBackend` 抽象，后续再考虑其他模型/供应商 |
| 4 | 语音点播本地文件 | **主功能**：P2 本地意图直通，命中即直接进入对应播放器页面并起播（不播确认音）+ 播放控制；P3 加 LLM tool calls 兜底 |
| 5 | 童锁/超时 | 只回答本地固定音频，不录音、不联网、不走大模型；会话中达限同样中止并播固定音频 |
| 6 | 密钥下发通道 | USB `hostlink` + BLE `ai` 路由共用同一配置逻辑；小程序入口后补 |
| 7 | 默认 LLM | `deepseek-flash`（关 thinking） |
| 8 | 内容安全参数 | 开启（P2 实测后定默认） |
| 9 | Key 物理安全 | 接受明文存 EEPROM + 专用限额 Key |

**仍需你确认（不阻塞 P0/P1）**：
1. §6.9 固定提示音文案是否用建议稿？需要改成更童趣的说法吗（改文案需重新合成 PCM）？
2. P4 验收后是否还要回到「小安小安」原词？若需要，届时再选 MultiNet 拼音自定义（免定制、需压测）或向乐鑫定制（2–3 周、一次性费用）。

## 10. 与现有代码的衔接清单（实现时逐项勾）

- `components/board/`：新增 `eeprom_device.{h,cpp}`（AT24C512C，128 B 页写/ACK 轮询，按 profile 门控）；
  `board_profile.h` 已有 `eeprom_address`，建议加 `eeprom_capacity`。
- `components/audio/`：`pcm_output.{h,cpp}` 改为/包装 `Audio::Engine`（RX-only/TX-only）；`playback.cpp` 适配释放/重开。
- `components/voice/`（新建）：`mic_input`、`tts_player`、`wake_word`（P4）。
- `components/ai/`（新建）：`ai_config`、`http_tls`、`deepseek_asr`、`deepseek_llm`、`sse_parser`、
  `deepseek_tts`（+ `tts_backend.h`）、`sentence_split`、`local_intent`、`voice_prompts`、`ai_session`、`prompt`。
- `components/connectivity/`：真正启动 `WifiService`、凭据存储/重连/状态上报。
- `components/settings/`：Wi-Fi 凭据与语音开关（新 FRAM 记录或 NVS，不动 MPL6 16 B 旧记录）。
- `components/app/`：`pages_voice.cpp`、`app_page.h` 声明、`app_services.h` 语音/点播/门控接口、
  `app.cpp` 启动/主循环（`voice_active`、`parentalTick` 并入语音）/门控/按键/唤醒入口/家长策略、
  `pages_home.cpp` 第 5 宫格或长按 OK、`App::openPlayerFor` 点播跳转（替换语音页 + 起播）。
- `components/ble/` 与 `components/hostlink/`：`ai` 路由（status/key/clear/test/wake_word），BLE 走 token 鉴权；
  `app.cpp` 的 `hostRoute` 与 `makeBleHooks` 挂接。
- `components/power/`：`Power::Inputs` 增 `voice_active`。
- `main/Kconfig.projbuild`：`STORYBOX_AI`、默认 `base_url/model/voice/wake_word`、调试开关；
  `main/idf_component.yml`：不需新增三方组件（HTTP/TLS/mbedtls 属 IDF；P4 加 `espressif/esp-sr`）；
  `sdkconfig.ai` + `sdkconfig.defaults` 补证书配置。
- `partitions.csv` / `partitions.ota.csv`：唤醒词模型优先打包进现有 `assets` 3.9 MB 分区（不改分区表）；
  仅当 esp-sr 加载受限时再新增 `model` 分区并保持 factory/OTA 两套一致。
- `test/`：`ai_record_test`（双槽/CRC/seq）、`sse_parser_test`、`sentence_split_test`、
  `local_intent_test`（点播/控制/歧义/允许列表过滤/误匹配表）、`voice_gate_test`（童锁/超时组合）、
  `eeprom_layout_test`；`tools/set_ai_key.py`；`tools/voice_api_probe.py`（P0）；`tools/test_host.sh` 登记。
- `docs/`：`docs/README.md` 索引已登记；各阶段实测写入 `docs/changes/`。
