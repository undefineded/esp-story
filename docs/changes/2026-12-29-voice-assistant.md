# 2026-12-29：语音唤醒对话（DeepSeek 直连）P1–P5 实现

## 背景
按 `docs/voice-assistant-plan.md` v7 与 `docs/voice-assistant-handoff.md`，在 P0 探针/文档之后实现设备端
完整语音链路、EEPROM 密钥存储、本地意图点播、家长门控与配置通道。本轮不烧录真机；平台/Key 验证留到最后。

## 主要改动
- **EEPROM / AiConfig**：新增 `Board::EepromDevice`（AT24C512C，门控 `eeprom_address!=0`，不做写探测，
  128 B 页写+ACK 轮询）与 `Ai::AiConfig`（`SBAI` 双槽 1024 B×2、336 B blob、CRC32、写另一槽回读校验、
  只暴露尾 4 位掩码、clear 失效 magic）。主机测试 `test/eeprom_layout_test.cpp`、`test/ai_config_test.cpp`。
- **音频**：新增 `Audio::Engine` 统一 I2S_NUM_0 所有权（TX 行为不变、RX 16 kHz 32-bit 左声道→16-bit +
  一阶高通去直流）；`PcmOutput` 委托 Engine；Kconfig `STORYBOX_VOICE_RECORD_DIAG` + `main/voice_record_probe.*`
  开机录 5 s WAV 到 SD 供 ASR 验证。
- **components/voice**：`MicInput`（20 ms 帧 VAD，600 ms 尾静音，300 ms 预滚，最长 15 s，可取消/手动停）、
  `TtsPlayer`（48 KB PSRAM 抖动环 + 出流任务 + 增益曲线）、`WakeWord` 接口。
- **components/ai**：`AiConfig/AiStatus/SseParser/SentenceSplitter/LocalIntent/prompt/HttpClient`
  （固定 DigiCert Global Root G2、不跳过校验）、`DeepSeekAsr/Llm/Tts`（关 thinking、安全参数、SSE 流式、
  tool calls、流式 PCM、重试 1 次）、`VoicePrompts`（4 条内嵌 24 kHz PCM；当前为 SAPI 临时素材，
  待 DeepSeek `stella` 重新合成）、`AiSession`（worker+TTS 任务、历史、打断、工具调用 UI 邮箱）。
  主机测试 `sse_parser_test`、`sentence_split_test`、`local_intent_test`。
- **components/app**：`voice_app.cpp` 控制层（EEPROM 加载、WiFi/NVS、门控快照、提示音冷却、候选澄清、
  延迟意图、USB/BLE `ai` 路由、会话中门控中止）、`pages_voice.cpp`；主页第 5 宫格「语音」+ 长按 OK；
  设置页增加 `AI 密钥` 只读行与 `语音功能` 开关；BLE `ai` 命令与 `Hooks::ai_request`；USB `ai` 路由；
  语音期间忽略 BLE 播放指令/NFC 自动播放；`Power::Inputs.voice_active`；`parentalTick` 计入会话
  （固定提示音不计费）；视频目录快照/打开助手。
- **工具/配置**：`tools/set_ai_key.py`（BLE 写入/状态/测试/清除/WiFi/唤醒词/开关）、
  `tools/embed_voice_prompts.py`、`sdkconfig.voice`、`tools/test_host.sh` 登记 5 个新测试。
- **文档**：`docs/voice-assistant-implementation.md`、`docs/voice-api-notes.md` §7 现状更新、文档索引。

## 未完成 / 待验证
- 带 `DEEPSEEK_API_KEY` 的 P0 实测与 `stella` 提示音替换（本机无 Key）。
- 真机：录音 RX-only 听写、EEPROM 掉电/重启/legacy 0x50 检查、按键对话与点播、4 种锁定态、RAM 门限。
- P4 真机唤醒验收：已引入 esp-sr 2.6.2 并实现 `WakeWord` 真实后端（`wn9_nihaoxiaoan_tts2`），但默认分区表无 `model` 分区、`assets` 资源包未生成；模型资源写入与唤醒率/误唤醒/电流待上板验证。
- 已知限制：无 HTTP keep-alive 复用；候选仅屏幕+再听一轮（无语音播报）；语音会话中「暂停/继续」因
  I2S 单工停播而作用有限。

## 真机验证补充（2026-12-29，rev20261126 / COM3）
- `partitions.csv` 增加 `assets,data,spiffs,0xC20000,0x3E0000,`（与 OTA 表一致）；新增 `tools/pack_wake_model.py`
  生成 `srmodels.bin`（wn9_nihaoxiaoan_tts2，284 KB）；`WakeWord` 在无 `model` 分区时校验并 mmap `assets`
  原始包（空分区防越界）。
- 修复真机 bug：AT24C512C 写周期 ACK 轮询由 `i2c_master_probe` 改为设备句柄随机读轮询；移除启动时无条件
  `wake.begin()`；`PcmOutput::begin()` 在 wake RX 占用引擎时等待重试；`sdkconfig.voice` 加
  `CONFIG_SPIRAM_TRY_ALLOCATE_WIFI_LWIP=y`（空闲内部 RAM 58.5→66.6 KiB；wake 监听中 19.2→27.4 KiB）。
- 真机通过：EEPROM 在线/只读探测、BLE `ai status/key/flags/clear`、写 Key→重启 persistent（slot/seq/尾号）、
  双槽切换、`srmodels.bin` 从 `assets` 加载、AFE+WakeNet9 启动、麦克风 16k 数据流；测试后 EEPROM 已清除、
  设备已 unbind。
- 仍待验证：真实人声「你好小安」唤醒检测/误唤醒/距离/电流（PC 扬声器 SAPI 未能激励，RMS 未上升）；
  Wi-Fi 配网后完整 ASR/LLM/TTS 对话（需真实 `DEEPSEEK_API_KEY`）；录音 RX-only 诊断 WAV 听写；童锁下唤醒只播提示音。
