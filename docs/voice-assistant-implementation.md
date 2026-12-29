# 语音唤醒对话实现说明（P1–P5，2026-12-29）

> 对应规划 [voice-assistant-plan.md](voice-assistant-plan.md) v7 与 [voice-assistant-handoff.md](voice-assistant-handoff.md)。
> 本文记录**已落地的代码结构、构建开关、配置通道、行为口径**以及**仍需真机/Key 验证的事项**。
> P0 接口实测数据见 [voice-api-notes.md](voice-api-notes.md)。

## 1. 已实现范围一览

| 阶段 | 交付 | 状态 |
| --- | --- | --- |
| P0 | `tools/voice_api_probe.py` + `docs/voice-api-notes.md` | 脚本/文档完成；TLS/未鉴权 401 已实测回填；带 Key 实测与 `stella` 提示音待补（见 §6） |
| P1 | `EepromDevice`、`eeprom_layout.h`、`AiConfig` 双槽（SBAI）、主机测试 | 代码 + 主机测试完成；真机 EEPROM/legacy 门控待验证 |
| P1 | `Audio::Engine`（I2S TX/RX 单一所有权）+ RX-only 录音诊断 | 代码完成；录音 5 s WAV 诊断构建待真机验证 |
| P2 | `components/ai`：配置/SSE/分句/本地意图/ASR/LLM/TTS/VoicePrompts/AiSession | 完成，编译通过 |
| P2 | `components/voice`：`MicInput`（VAD）、`TtsPlayer`、`WakeWord` | 完成（WakeWord 后端见 P4） |
| P2 | App：`pages_voice`、主页第 5 宫格/长按 OK、`voiceGate()`、`openPlayerFor` 路径、USB/BLE `ai` 路由、WiFi、设置页 AI 行、计费/电源 | 完成，编译通过 |
| P3 | 600 ms VAD、OK 打断、分句 TTS、候选澄清、拼音/模糊匹配、tool calls 兜底、重试、门控提示音 10 s 冷却 | 完成（keep-alive 复用/候选播报未做，见 §5） |
| P4 | `WakeNet「你好小安」` | esp-sr 2.6.2 + 真实 AFE/WakeNet 后端；**真机已验证**资源包 `srmodels.bin` 从 `assets` 分区加载、AFE 启动、麦克风数据流正常；唤醒词声学检测（真实人声距离/误唤醒/电流）待验证（§5） |
| P5 | `tools/set_ai_key.py`、`tools/embed_voice_prompts.py`、文档 | 完成；24 h 长稳/Key 轮换走查待真机 |

## 2. 组件与文件

### `components/board`
- `include/eeprom_layout.h`：AT24C512C 64 KiB / 128 B 页拆分纯逻辑（主机测试）。
- `include/eeprom_device.h`、`eeprom_device.cpp`：`EepromDevice::begin(I2cBus)`——`profile.eeprom_address==0`
  直接返回 `ESP_ERR_NOT_SUPPORTED`、**绝不碰 0x50**；`begin` 只做偏移 0 的**只读**探测，不做写探测；
  `read` 2 字节字地址随机读；`write` 按 128 B 页拆分 + `i2c_master_probe` ACK 轮询（最多 ~12 ms/页）。

### `components/ai`（`REQUIRES board audio voice connectivity settings json esp_http_client esp-tls mbedtls esp_timer nvs_flash esp_wifi`）
- `ai_config.{h,cpp}`：`AiBlob` 布局（magic `SBAI`/version/seq/payload_len/定长字段/CRC32，共 336 B），
  Slot A @0x0000 / Slot B @0x0400（各 1024 B）。写入另一槽 → 回读逐字节校验 → 生效；
  `clear()` 将两槽头部清零并校验失效 magic。`settings()` 才持有明文 Key；`keyTail()` 只给末 4 位。
- `ai_status.{h,cpp}`：错误枚举、HTTP 状态映射、中文用户提示（不含 Key/服务端原文）。
- `sse_parser.{h,cpp}`：完整行缓冲，跨 TCP 块/UTF-8 拆分安全；只发 `data:` 负载，识别 `[DONE]`。
- `sentence_split.{h,cpp}`：`。！？!?；;…\n` 分句；长句在软分隔处切；首句阈值 24 码点、后续 48 码点。
- `local_intent.{h,cpp}`：归一化（全角/标点/语气词）、控制语句、点播动词/类型词/数量词剥离、
  标题/分类/分组精确+包含+编辑距离+拼音首字母打分、歧义候选、序号点播（第 N 首/集）、
  **允许列表强制过滤**（唯一匹配被禁 → `Blocked`，不呈现被禁标题）。
- `prompt.cpp`：系统提示词（含 P3 工具说明）。
- `http_client.{h,cpp}`：基于 `esp_http_client_open/write/fetch_headers/read` 的 HTTPS 流式客户端，
  `cert_pem = DigiCert Global Root G2`、不跳过主机名校验、不跟随重定向；首字节/空闲超时、取消轮询、
  错误包 `{"error":{message,type,param,code}}` 解析（message 只取短文本，不落 Key）。
- `deepseek_asr.cpp`：WAV(44 B) + multipart `file`，请求体放 PSRAM（≤~480 KB）；响应取 `text/duration_ms`；
  429/503/504/超时/网络类错误自动重试 1 次（700 ms）。
- `deepseek_llm.cpp`：`stream:true`、`thinking:{"type":"disabled"}`、`safety_check:{"level":"low"}`、
  `max_tokens=200`；SSE 增量解析（忽略 `reasoning_content`）、累计 `tool_calls`、usage 字段；
  未输出任何内容前对可重试错误重试 1 次；P3 带 4 个工具（`play_local/media_control/set_volume/go_home`）。
- `deepseek_tts.{h,cpp}` + `tts_backend.h`：`TtsBackend` 接口与 `DeepSeekTts` 实现
  （`voice_id` 由 `AiConfig.voice` 决定，`format:"pcm"`,`filter_markdown:true`）；响应体按块转
  16-bit 单声道 24 kHz PCM 回调；`expect_exact_length` 检测截断为 `Truncated`；取消由 sink 返回 false。
- `voice_prompts.{h,cpp}` + `voice_prompts_data.cpp`：4 条内嵌 24 kHz PCM（当前为 SAPI 临时素材，
  见 `voice-api-notes.md` §7）。`playVoicePrompt()` 经 `Voice::TtsPlayer` 播放。
- `ai_session.{h,cpp}`：独立 worker 任务（PSRAM 16 KB 栈）+ TTS 任务（8 KB）：
  录音→VAD→ASR→LocalIntent（命中直接输出结果，不调 LLM/TTS）→LLM SSE→分句队列（深度 3）→TTS→
  jitter 播放；历史 6 轮 / ≤4000 字节 / 空闲 10 min 清空；OK 打断/取消原子量贯穿 HTTP/录音/TTS；
  工具调用经互斥邮箱交回 **UI 任务** 执行（3 s 等待），会话结束再执行延迟播放/导航。

### `components/voice`
- `mic_input.{h,cpp}`：`Audio::Engine` RX 16 kHz；20 ms 帧能量 VAD（前 400 ms 静音校准噪声底，
  2 帧连续超阈值起说，尾静音 600 ms 结束，最长 15 s，最少 300 ms），保留前 300 ms 预滚，
  支持 `cancel`（门控/错误）与 `stop`（OK 结束录音）。
- `tts_player.{h,cpp}`：48 KB PSRAM 环形缓冲（24000 帧 ≈ 1 s）、独立出流任务、`Audio::applyGain`
  同一音量曲线、TPM 满时 `push` 阻塞形成对 HTTP 的背压、`finish()` 等排空、`stop()` 立即停声。
- `wake_word.{h,cpp}`：`WakeWord` 接口（`begin/end/poll`，只出事件），esp-sr 实现待 P4。

### `components/app`
- `voice_app.cpp`：AI 子系统控制（仅 `CONFIG_STORYBOX_AI` 生效，否则全部返回安全空值）：
  EEPROM+`AiConfig` 加载、WiFi 服务 + NVS 凭据（`storybox_ai/wifi_ssid`,`wifi_pass`）、`AiSession` 钩子、
  `voiceGate()`、提示音冷却（同提示 10 s）、候选状态、延迟意图、tool 邮箱、`ai` 路由处理、
  唤醒门控时退出语音页并播提示、`Power::Inputs.voice_active` 所需的忙碌状态。
- `pages_voice.cpp`：语音页（状态行/用户文本/回复滚动 4 行/候选 3 行上下选择 OK 确认/提示）；
  OK=开始/结束录音/打断，长按 OK 返回上一页，HOME 回主页；`leave()` 取消对话并清候选。
- `app.cpp`：`hostRoute` 新增 `ai` 命令；`Ble::Hooks.ai_request` 接入同一处理函数；
  BLE 播放指令与 NFC 自动播放在语音会话期间忽略；`parentalTick(playing || video || voiceSessionActive())`；
  主循环调用 `voiceAppInit()/voiceAppLoop(now)`；`currentPage()` 辅助；USB 特性位加 `ai`。
- `pages_home.cpp`：5 宫格（音乐/故事/视频/设置/语音）+ 主页长按 OK/SetLong 直接进语音。
- `pages_settings.cpp`：新增 `AI 密钥`（只读摘要：已配置(…尾号)/未配置/无 EEPROM）与 `语音功能` 开关。
- `pages_video.cpp`：暴露 `refreshVideoCatalog()/openVideoAt()` 供语音点播进入视频播放器。

### 音频与电源
- `components/audio/audio_engine.h/.cpp`：I2S_NUM_0 单一所有权：`openTx/writeTx/closeTx`（沿用原
  `PcmOutput` 行为）与 `openRx/readRx/closeRx`（16 kHz，32-bit 左声道，`>>16` 转 16-bit，
  alpha=0.995 一阶高通去直流）。`PcmOutput` 改为委托 `Engine`，接口不变。
- `main/voice_record_probe.{h,cpp}` + Kconfig `STORYBOX_VOICE_RECORD_DIAG`：诊断构建开机录 5 s
  16 kHz WAV 到 `/sdcard/voice_probe_16k.wav`，打印峰值/RMS/削波/堆。
- `components/power/include/power_policy.h`：`Inputs.voice_active`（会话/提示音期间保持亮屏、不深睡）。
- 新 Kconfig：`STORYBOX_AI`（默认 n）、`STORYBOX_AI_WAKE_WORD`（默认 n，依赖前者）。

## 3. 构建

```powershell
# 新板 + AI（build-nb/sdkconfig 已含 CONFIG_STORYBOX_AI=y；也可用 sdkconfig.voice 片段）
pwsh -File tools/idf/idf.ps1 -B build-nb -D SDKCONFIG=build-nb/sdkconfig build
# 或本机辅助脚本（gitignored，自动带 SDKCONFIG 与代理）：
pwsh -File tools/idf/idf_nb.ps1 build
```

- `sdkconfig.voice`：`CONFIG_STORYBOX_AI=y`（新增片段，供全新构建目录选用：
  `-D "SDKCONFIG_DEFAULTS=sdkconfig.defaults;sdkconfig.board-rev20261126;sdkconfig.voice"`）。
  启用离线唤醒词再追加 `CONFIG_STORYBOX_AI_WAKE_WORD=y` 与 `CONFIG_SR_WN_WN9_NIHAOXIAOAN_TTS2=y`
  （esp-sr 依赖在 `main/idf_component.yml`，已下载到 `managed_components/espressif__esp-sr`）。
  `sdkconfig.voice` 还启用了 `CONFIG_SPIRAM_TRY_ALLOCATE_WIFI_LWIP=y`（Wi-Fi 缓冲进 PSRAM）。
  含唤醒词后的镜像约 4.57 MB（固件原 2.7 MB + 内嵌提示音 ~1.03 MB + esp-sr ~0.39 MB），仍小于 OTA
  6 MB 槽位（余量 ~1.4 MB，后续再加模型资源包不会进 app 镜像）。
- **legacy 检查**：`build-legacy-check` 不能启用 `STORYBOX_AI`（legacy 无 EEPROM，语音页面显示
  “语音功能未启用”，主页仍有第 5 格）。共享代码（Engine/PcmOutput/BLE/power_policy/app）保持可编译。
- 诊断录音构建：在诊断配置上追加 `CONFIG_STORYBOX_VOICE_RECORD_DIAG=y`。

## 4. `ai` 配置路由（USB hostlink 与 BLE 共用逻辑）

USB：`{"v":1,"id":N,"cmd":"ai","action":"...",...}`；BLE：先 `hello` + `bind/auth`，再
`{"v":1,"id":N,"cmd":"ai","action":"...",...}`（BLE 需配对 token/PIN 鉴权；`tools/set_ai_key.py` 已封装）。

| action | 字段 | 行为 / 返回 |
| --- | --- | --- |
| `status`（默认） | — | `configured, key_tail, base_url, model, voice, wake_word, voice_enabled, safety_check, wake_word_enabled, eeprom_ready, wifi_ssid, wifi_state, wifi_online, wifi_retries`；**无明文 Key** |
| `key` | `key`（8–159 字节） | 写另一槽 → 回读校验 → 生效；失败 `NO_EEPROM`/`SAVE_FAILED`；不打印 Key |
| `clear` | — | 两槽失效 magic + 清 RAM → 默认配置 |
| `test` | — | 以 `GET {base_url}/models` 做轻量 HTTPS+Key 校验，返回 `{ok,status,http_status,error_code,total_ms}` |
| `wake_word` | `wake_word`（1–23 字节） | 更新显示文本（模型文件另走资源包） |
| `flags` | `voice_enabled`/`safety_check`/`wake_word_enabled`（布尔，至少一个） | 更新 `AiConfig.flags` |
| `wifi` | `ssid`（≤32，空串清除）、`password`（≤63） | NVS 保存并 `WifiService::apply(sta)`；清除时停 STA |

错误码：`BAD_ARG/BAD_ACT/BAD_KEY/BAD_WAKE_WORD/NO_EEPROM/SAVE_FAILED/NO_KEY/WIFI_UNAVAILABLE/WIFI_FAILED/NOT_SUPPORTED`。

## 5. 行为口径与已知限制

- **门控**：`voiceGate()` 依次判断 `!parentalReady()`/`child_locked`/flags(0x20) → ChildLock；
  `parentalLock()!=None` → TimeLimit；`!configured` 或 flags 关闭语音 → NoKey。入口/录音完成/ASR 前/
  会话中每帧都会检查；门控命中只播内嵌固定 PCM、不录音不联网不进语音页不扣配额；会话中锁定会
  abort、清队列、播提示、退出语音页；固定提示音同一原因 10 s 冷却（会话中触发的提示不走冷却）。
- **点播**：LocalIntent 命中 → `executeVoiceIntent` 直接 `pop` 语音页 + 进入对应播放器并起播
  （音乐 `playCurrent(true)`、故事 `openStory`、视频 `openVideoAt`）；歧义时留在语音页显示候选并自动
  再听一轮（可说“第一个/第二个”或上下键+OK）；被禁匹配播 `prompt_forbidden_content`。
  **限制**：会话前会停掉播放并释放 I2S，因此「暂停/继续」在语音会话中作用有限（无播放时为空操作），
  而「下一首/上一首/音量/回主页」在会话结束后生效；这是 I2S 先单工（RX/TX 共用 BCLS/WS）的取舍。
- **tool calls（P3）**：LLM 返回工具调用后在 UI 任务执行；`play_local`、`next/prev`、`go_home` 记入延迟
  队列，待本句回复播完后执行（避免与 TTS 抢占 I2S）；`set_volume`/`pause`/`stop` 立即执行；工具结果
  字符串回填模型再取最终口语回复。
- **唤醒词（P4）**：已引入 `espressif/esp-sr ~2.6.2`（`main/idf_component.yml`），`wake_word.cpp` 为真实
  AFE+WakeNet 后端：先 `esp_srmodel_init("model")`，没有 `model` 分区时尝试把 `assets` 分区当 SPIFFS
  资源包 `srmodel_spiffs_init()`；过滤 `wn9_nihaoxiaoan_tts2`，AFE 以 `M` 单麦输入 `LOW_COST`/`DET_MODE_90`
  建实例，feed/fetch 两个任务经 `Audio::Engine` RX 16 kHz 喂流，检测到唤醒后自动释放 I2S 并在
  `poll()` 返回 `Detected`；`App::openVoiceEntry()` 仍走 `voiceGate()`（童锁下只播固定音频、不进语音页）。
  功耗策略：仅当 `flags & kFlagWakeWord` 且（充电中 或 电量>30% 或 屏幕亮着）且引擎空闲/无会话/无提示音时
  才启动，否则 `end()`。模型来源改为：存在 `model` 分区则 `esp_srmodel_init("model")`；否则若 `assets`
  分区首 4 字节是合法的打包模型数（避免空分区解析崩溃）则 `esp_srmodel_init("assets")` 直接 mmap 原始
  `srmodels.bin`。`partitions.csv` 已追加与 OTA 表一致的 `assets` 行（0xC20000/0x3E0000，参数地址表 16MB
  对齐，不改动任何已有分区），`partitions.ota.csv` 不变。
  打包工具：`python tools/pack_wake_model.py --build build-nb`（内部调 esp-sr `movemodel.py`，产物
  `build-nb/srmodels/srmodels.bin` 291,068 B），烧写：`esptool --chip esp32s3 -p COM3 write_flash 0xC20000
  build-nb/srmodels/srmodels.bin`。**真机已验证**：`Successfully load srmodels` → `AFE Pipeline:
  [input] -> |WakeNet(wn9_nihaoxiaoan_tts2,)| -> [output]`，chunksize=512，麦克风 RMS 约 20–117（安静
  环境），AFE 生命周期内无复位。PC 扬声器播 SAPI「你好小安」未触发检测（RMS 无抬升，声学路径限制），
  真实人声唤醒率/误唤醒/电流与门控下唤醒待验证。
- **未做**：HTTP keep-alive 连接复用（当前每请求新建 TLS 连接，设备端首音会比规划略慢）；
  候选语音播报（只屏幕列候选 + 再听一轮）；固定提示音仍在固件内嵌（未挪到 `assets` 分区）。

## 6. 验证清单（按“验证放最后”整理）

**本轮已执行（2026-12-29，纯 PC）**
- 新主机测试全部通过：`eeprom_layout_test`、`ai_config_test`、`sse_parser_test`、`sentence_split_test`、
  `local_intent_test`；`power_policy_test` 通过（新增字段默认值兼容）。
- `tools/test_host.sh` 全量在 Windows/MinGW 下有两处**与本次无关**的既有失败（`file_reader_test` 第 70 行、
  `upload_transaction_test` 第 25 行，相关源文件未改动）；其余已逐一跑过。
- `build-nb`（新板，`CONFIG_STORYBOX_AI=y` + `CONFIG_STORYBOX_AI_WAKE_WORD=y` + `CONFIG_SR_WN_WN9_NIHAOXIAOAN_TTS2=y`）
  构建成功：`storybox.bin` = 0x492bb0（≈4.57 MB，含提示音 1.03 MB + esp-sr 链接），factory 7.9 MB 余 42%。
- `build-legacy-check`（legacy，AI 关闭）构建成功：`storybox.bin` = 0x294de0（≈2.64 MB），
  确认共享代码与新增组件在旧板配置可编译。
- 诊断录音构建（`CONFIG_STORYBOX_VOICE_RECORD_DIAG`）未单独配置编译（代码已随 main 组件参与编译，条件分支未实例化）。

**真机验证（2026-12-29，新板 rev_20261126 + COM3 USB-JTAG，固件 = build-nb AI+wake）**
- 烧录 `partitions.csv`（含新增 `assets`）+ `build-nb/storybox.bin` + `srmodels.bin@0xC20000`，启动正常。
- 启动日志：`eeprom: AT24C512C online at 0x50 (64 KiB)`；`AI config: empty/default slot=0 seq=0 configured=0`；
  `voice stack ready (build AI=1, session=idle)`；空闲内部 RAM `internal=66643`（启用 Wi-Fi PSRAM 分配后，
  满足待机 ≥60 KiB；未启用时 58.5 KiB），PSRAM 余 ~7.1 MB。
- BLE `tools/set_ai_key.py --status` 正常返回（未绑定自动绑定、`legacy rule` 无 PIN 场景）；`--key` 写
  dummy Key 首次暴露**真机 bug**：`EepromDevice::waitWriteCycle()` 用 `i2c_master_probe()` 一直超时 →
  已改为用设备句柄做 1 字节随机读 ACK 轮询；修复后 `--key` 成功，状态 `configured=true key_tail=abcd`，
  复位重启后日志 `AI config: valid slot=0 seq=1 configured=1 tail=abcd`（EEPROM 掉电持久化验证通过）。
- `--flags wake_word_enabled=on,voice_enabled=off,safety_check=on` 写入 slot B seq=2；重启后日志
  `AI config: valid slot=1 seq=2 ...`，`srmodels` 从 `assets` 成功 mmap，`wake model:
  wn9_nihaoxiaoan_tts2`，AFE 1MIC 管线启动，`WakeWord` chunksize=512/channels=1，`wake word started`；
  唤醒监听期间内部 RAM `internal=27359`/largest=9728（28KB 空闲，仅够监听态，播放/会话前会先停 AFE）；
  麦克风数据流正常（原始样本 1374,1370…，安静环境 RMS 20–117），期间无崩溃/复位。
- 测试完成后已 `--clear` 清空 EEPROM 配置并 `unbind` 恢复未绑定状态；设备当前保留 AI+wake 固件、
  `assets` 分区已写入模型，重启日志回到 `empty/default` 且 wake 关闭（功耗策略未启动 AFE）。
- 发现并修复：`voiceAppInit()` 曾无条件 `wake.begin()` 导致未开开关时也启动 AFE/拉低 RAM——已移除，
  仅由 `updateWakeStrategy()` 按开关+功耗+引擎空闲按需启动；`PcmOutput::begin()` 在引擎被 wake RX
  占用时最多等待 500 ms 重试（等 UI 下一帧停止 AFE）。

1. **主机测试**：`tools/test_host.sh`（新增 `eeprom_layout_test`/`ai_config_test`/`sse_parser_test`/
   `sentence_split_test`/`local_intent_test`）。
2. **编译**：`build-nb`（`CONFIG_STORYBOX_AI=y`）与 `build-legacy-check` 均需通过；诊断录音构建需编过。
3. **P0 带 Key（本机无环境变量时待办）**：`python tools/voice_api_probe.py all/thinking/bench/errors/prompts`，
   回填 `voice-api-notes.md` §4.2/§8，并用 `prompts` 产出替换当前 SAPI 占位提示音。
4. **P1 真机**：烧诊断录音构建 → 取 `/sdcard/voice_probe_16k.wav` → DeepSeek ASR 听写验收（无爆音/
   不吞首字/增益/3 m）；新板 `ai key` → 重启 → `ai status` 掩码；legacy 板确认 0x50 无访问。
5. **P2 真机**：`ai wifi` 配网 → `ai key/test` → 主页第 5 格/长按 OK 对话；说歌名/故事/视频名直进
   播放器；四种锁定态只播固定音频且不扣配额；20 轮无泄漏；RAM 门限。
6. **P4 真机**：引入 esp-sr 与「你好小安」资源包（优先 `assets` 分区），验唤醒率/误唤醒/童锁唤醒只播
   固定音频且屏幕不变/电流/门控策略。
7. **P4 模型资源**：`CONFIG_SR_WN_WN9_NIHAOXIAOAN_TTS2=y` 后，esp-sr 只有在分区表存在 `model` 分区时才会
   生成 `build-nb/srmodels/srmodels.bin` 并随 `idf.py flash` 烧写（参考 `managed_components/espressif__esp-sr/CMakeLists.txt`）；
   或在 `assets` 分区放入同为 SPIFFS 布局（models 文件在根）的资源包，`WakeWord::begin` 会在
   `model` 不存在时回退 `srmodel_spiffs_init(assets)`。改分区表前先备份并做整片烧录验证（规划红线 8）。
8. **P5**：24 h 长稳、Key 轮换（`ai key` 写新 Key→`ai test`→`ai clear`→重写）走查。
