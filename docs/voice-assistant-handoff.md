# 交接文档：语音唤醒对话（DeepSeek 直连）编码启动

> 写于 2026-12-29。新窗口请先读本页，再按需翻 [语音唤醒对话升级规划](voice-assistant-plan.md)（v7）对应章节。
> 本页只解决「从哪开始、别踩什么、第一步交什么」，需求细节以规划稿为准。

## 1. 一句话状态

- **只有规划，没有实现**：`components/ai/`、`components/voice/` 均不存在；EEPROM 无驱动；`WifiService` 从未启动；
  没有任何业务代码为语音改过。
- 工作区有**未提交改动**（按键 TCA8418 改造、显示/页面等，与语音无关），**不要回退、不要当成脏数据清掉**。
- 下一步是 **P0（PC 探针）+ P1（设备录音验证件、EEPROM 驱动）并行**，做完再进 P2 主链路。

## 2. 已拍板决策（不要再问用户）

| # | 事项 | 结论 |
| --- | --- | --- |
| 1 | 入口顺序 | 先按键（P2），后离线唤醒词（P4） |
| 2 | 架构 | **不用小智固件/服务端/网关/MQTT/WebSocket**；设备直连 `https://api.deepseek.com`，编排在设备内 |
| 3 | API Key | 存新板 AT24C512C @0x50 的 `SBAI` 双槽记录；**只写不读回**（BLE/USB 只回已配置 + 尾号）；专用限额 Key |
| 4 | 唤醒词 | 首版用 esp-sr 官方开放词 **「你好小安」`wn9_nihaoxiaoan_tts2`**（WakeNet9，免费无周期）；后续换词 = 换模型/资源包 + 改 `wake_word` 文本 |
| 5 | TTS | 先打通 DeepSeek（`stella`，REST `POST /v1/tools/tts`，`format:"pcm"`，响应体流式 24 kHz 单声道 PCM）；留 `TtsBackend` 抽象 |
| 6 | ASR | `POST /v1/tools/asr`，multipart `file`，16 kHz 单声道 WAV；**非流式** |
| 7 | LLM | `deepseek-flash`，`stream:true` SSE，**关 thinking**（确认参数见 §5）；系统提示词固件常量 |
| 8 | 语音点播 | **主功能**：P2 本地意图直通，命中后**直接进入对应播放器页面并起播**（替换语音页出栈、不播确认音、不进 LLM/TTS）；必须过家长允许列表 |
| 9 | 童锁/超时 | `voiceGate()` 统一拦截，**只播本地内嵌 PCM 固定音频**，不录音不联网不进语音页不扣配额；会话中达限 abort + 播提示音 |
| 10 | 音频 | I2S 先单工：录音 16 kHz RX-only，TTS/提示音 24 kHz TX-only；全双工/AEC 推迟到 P4 后 |
| 11 | 密钥下发 | USB `hostlink` + BLE `ai` 路由共用同一配置逻辑（status/key/clear/test/wake_word） |

## 3. 第一件事做什么（按顺序，可并行 A 与 B）

### 任务 A：P0 官方 API 探针（纯 PC，不碰设备）

交付物：
1. `tools/voice_api_probe.py`：读环境变量 `DEEPSEEK_API_KEY`（不进仓库、不打印），依次跑通 ASR → LLM(SSE) → TTS(REST)；
   - ASR：用 16 kHz 单声道 WAV 上传，打印 `text`；
   - LLM：`stream:true`，打印首字延迟/总耗时，**实测确认关闭 thinking 的请求字段**；
   - TTS：`{text, voice_id:"stella", format:"pcm"}`，验证响应体为 16-bit 单声道 24 kHz、可增量读取；分别试听 `stella`/`tide`；
   - 用 `ssl` 默认校验证书，并记录实际使用的根 CA（供设备固定）。
2. `docs/voice-api-notes.md`：请求/响应字段速查、耗时与首音统计、错误码映射、根 CA 名称与下载来源、成本量级。
3. 固定提示音素材（用 DeepSeek TTS 合成，`stella`）：
   `prompt_child_lock` / `prompt_time_limit` / `prompt_forbidden_content` / 可选 `prompt_no_key`，落盘 16-bit 单声道 24 kHz PCM，
   后续在 P2 转成 C 数组。文案先按规划 §6.9 建议稿（未最终确认，改动只影响素材）。

验收：脚本一次跑通三接口；文档记录 5 个典型问题的各阶段延迟（VAD 除外）与单轮成本。

### 任务 B：P1 设备验证件

**B1 录音 RX-only（风险最高，先做）**
- 现有 `components/audio/pcm_output.{h,cpp}` 只开 `I2S_NUM_0` TX，且注释写明全双工要等统一引擎；**先不要改 Playback**，用诊断构建/独立验证件做：
  - 新板 `rev20261126`：BCLK=16、WS=17、DIN=47，`SD_MODE`(GPIO15) 保持低（功放静音）；
  - ICS-43434 是 24-bit 数据，按 **32-bit slot** 读取后右移转 16-bit 单声道，加去直流/轻量高通；
  - 录 5 s 16 kHz WAV 存 SD → PC → DeepSeek ASR 听写；确认无爆音、无吞首字、增益合适、3 m 内识别可用。
- 注意共享引脚：不要把旧板引脚/legacy 构建烧到新板（GPIO14/15/21 冲突，见项目记忆与 README）。

**B2 EEPROM 驱动 + AI 配置记录**
- 新增 `components/board/include/eeprom_device.h` + `components/board/src/eeprom_device.cpp`，仿 `FramDevice`（`components/board/include/fram_device.h`）：
  - `begin(i2c_master_bus_handle_t)`：**仅当 `Board::active().eeprom_address != 0` 才启用**；`0` 直接返回不可用；
    **绝不对 0x50 做写探测**（legacy 板 0x50 是 MB85RC16 的 bank 别名）；
  - `read/write`：2 字节字地址，随机读；写按 **128 B 页**拆分 + ACK 轮询（写周期 ~5 ms，跨页最坏 ~40 ms）；
    全部走 `Board::sharedI2c()`；只在配置命令时写，不在主循环写。
- 新增 `components/ai/ai_config.{h,cpp}`：`SBAI` 双槽（Slot A @0x0000 / Slot B @0x0400，各 1024 B），
  magic/version/seq/payload_len/定长 payload（api_key 160 / base_url 96 / model 32 / voice 8 / wake_word 24 / flags）/ CRC32；
  写另一槽 → 回读校验 → 生效；启动选 CRC 合法且 seq 最大；Key 不进日志，`status` 只给 `configured` + 尾 4 位掩码。
- 主机测试（放 `test/`，登记 `tools/test_host.sh`）：`eeprom_layout_test`（双槽/CRC/seq/跨页边界/损坏回退），
  `ai_config_test`。
- 真机验收：写 Key → 重启 → `ai status` 掩码正确；掉电中途写入后仍能回退到旧槽；legacy 板确认不碰 0x50。

## 4. 代码地图（语音要挂接的位置）

| 位置 | 现状/接口 | 语音用途 |
| --- | --- | --- |
| `components/board/include/board_profile.h` | `Profile.eeprom_address`（新板 0x50，legacy/1028 为 0）；`Board::active()` | EEPROM 门控依据；可加 `eeprom_capacity` |
| `components/board/include/i2c_bus.h` | `Board::sharedI2c()`、`beginSharedI2c()` | EEPROM 总线 |
| `components/audio/include/pcm_output.h` | `PcmOutput::begin/write/stop`，I2S_NUM_0 TX-only | P1 后包装成 `Audio::Engine`（RX/TX 切换） |
| `components/audio/include/playback.h` | `Playback` 独占 PcmOutput，`stopAndWait`/`allowPlayback` | 语音会话前交接 I2S |
| `components/connectivity/include/wifi_service.h` | `WifiService::begin/apply/status`，从未启动 | P2 启动 + 凭据存储 |
| `components/app/include/app_services.h` | `playback()/playCurrent()/openStory()/setCurrentVideo()`、`parentalLock()/playbackAllowed()/storyAllowed()/categoryAllowed()/clampVolume()/parentalTick()`、`openParentalSettings()` | `App::openPlayerFor`、门控、计费 |
| `components/app/include/app_page.h` | `Page` 接口、`pushPage/popPage/goHome`、各 `createXxxPage()` 单例 | 新增 `createVoicePage()`；点播用**替换**方式出栈语音页 |
| `components/app/src/pages_home.cpp` | 主页 4 宫格 `kTileTitles[4]`，`HomePage::handle` | 加第 5 宫格「语音」+ 长按 `Ok` |
| `components/app/src/app.cpp` | 主循环 20 ms；`hostRoute`（L846）、`makeBleHooks`（L523）、`parentalTick(playing || s_video_active)`（L1749）、按键映射 | 启动 `AiConfig/AiSession`、`voiceGate()`、`voice_active`、`ai` 路由 |
| `components/settings/include/parental_policy.h` | `lock()`/`childLocked()`/`storyAllowed()` 等 | 门控唯一事实来源 |
| `components/media/include/media_library.h` | `Catalog.tracks/stories/categories`（PSRAM 快照） | 本地意图点播 |
| `components/video/include/video_library.h` | `LibraryCache`（`/video` 下条目） | 视频点播 |
| `components/power`、`components/ble`、`components/hostlink` | `Power::Inputs`、BLE 行协议 1024 B、`Host::attachRoutes` | `voice_active`、`ai` 配置通道 |
| 分区 | `partitions.csv` factory ~7.9 MB；`partitions.ota.csv` + `assets` 3.9 MB（`0xC20000`，未挂载） | P4 唤醒词模型优先进 `assets`，**先别改分区表** |

## 5. 环境与构建

- ESP-IDF **5.5.3**：`C:\esp\v5.5.3\esp-idf`；本机用 `pwsh -File tools/idf/idf.ps1 <idf.py 参数>`（脚本已配代理/工具路径）。
- 新板开发构建（**必须显式指定 SDKCONFIG**，否则会落到根 `sdkconfig` 编成 legacy）：

```powershell
pwsh -File tools/idf/idf.ps1 -B build-nb -D SDKCONFIG=build-nb/sdkconfig `
  -D "SDKCONFIG_DEFAULTS=sdkconfig.defaults;sdkconfig.board-rev20261126" build
```

- legacy 兼容检查用 `build-legacy-check`，改公共代码后也要能编过。
- 固件入口 `main/app_main.cpp`；Kconfig 在 `main/Kconfig.projbuild`（尚无 `STORYBOX_AI`，P2 再加）。
- `managed_components` 代理不稳时可离线复用；构建后若 `dependencies.lock` 被改写出绝对路径，`git restore dependencies.lock`。
- 主机测试：`tools/test_host.sh`（新增纯逻辑测试记得登记）。
- 烧录前核对启动日志里的板型 `board=rev_20261126`，或看 `build-nb/config/sdkconfig.h`。

## 6. 红线（违反即返工）

1. **不碰 legacy 的 0x50**；EEPROM 只在 `profile.eeprom_address != 0` 时启用，且不做写探测。
2. **Key 明文不进日志、不进回包、不进 git**；不设编译期内置 Key；无读回命令。
3. **不能关 TLS 校验**；固定根 CA（P0 确认是哪张）；Key 只发 `api.deepseek.com`。
4. **点播/控制候选必须先过 `playbackAllowed()/storyAllowed()/categoryAllowed()`**，不能成为绕过家长列表的入口。
5. **童锁或任何 `PolicyLock != None` 只播本地固定音频**：不录音、不联网、不进语音页、不扣配额；唤醒词入口同样受管。
6. **语音点播命中 = 替换语音页并进入对应播放器起播**，不播确认音、不请求 LLM/TTS。
7. **不用小智固件/协议/网关**；首版不引 WebSocket、不引 Opus。
8. **不轻易改分区表**；P4 唤醒词模型优先进现有 `assets` 分区，真要新增 `model` 分区需先备份、双表同步、整片验证。
9. 语音会话前必须先停 Playback/视频并释放 I2S；会话期间 `Power::Inputs.voice_active` 生效。

## 7. 阶段验收（摘要，细节见规划 §7）

| 阶段 | 交付 | 过关标志 |
| --- | --- | --- |
| P0 | `voice_api_probe.py`、`voice-api-notes.md`、提示音素材 | 三接口通；延迟/成本/根 CA/关 thinking 参数有实测记录 |
| P1 | RX-only 录音验证件、`EepromDevice`、`AiConfig` + 测试 | 录音 ASR 正确率 ≥95%；EEPROM 写→重启→掩码；掉电不坏；legacy 无副作用 |
| P2 | `Audio::Engine`、`components/ai` + `components/voice`、`pages_voice`、`WifiService`、`LocalIntent`、`VoicePrompts`+`voiceGate()`、USB/BLE `ai` 路由、主页入口 | 按键一问一答 2–4 s；点播直进播放器 <2.5 s 且 0 LLM 请求；4 种锁定态只播固定音频；20 轮无泄漏；内部 RAM 达标（待机+Wi-Fi ≥60 KiB，各阶段 ≥25 KiB） |
| P3 | VAD 自动端点、打断、分句 TTS 调优、tool calls 兜底、拼音匹配、弱网 | 静音 1.5 s 提交；打断 300 ms 停声；50 条点播集 Top1 ≥90%、误播 0 |
| P4 | esp-sr + WakeNet「你好小安」（优先 `assets` 资源包）、`wake_word.{h,cpp}`、功耗策略 | 1–3 m 唤醒率/误唤醒达标；童锁下唤醒只播固定音频且屏幕不变；电流记录 |
| P5 | 点播覆盖、换词、长稳、文档 | 24 h 无重启/泄漏；Key 轮换流程走通 |

## 8. 开工时不要卡的未决项（按默认值做）

- 固定提示音文案：先用规划 §6.9 建议稿；确认后可重新合成替换（只影响素材）。
- 唤醒词是否回到「小安小安」原词：**不做**，P4 用「你好小安」即可；以后换词按规划 §6.7。
- 语音会话计入家长配额：按规划执行（会话开始到回待机计费；播固定音频不计费）。
- TTS 音色：默认 `stella`，`AiConfig.voice` 可切 `tide`。
- 内容安全参数：P2 实测延迟后再定默认，先按开启实现。

## 9. 建议的新窗口开场话术

> 「读 `docs/voice-assistant-handoff.md` 和 `docs/voice-assistant-plan.md` 的 §5、§6.1、§6.2，从 P0 任务 A 开始：写 `tools/voice_api_probe.py` 和 `docs/voice-api-notes.md`。」
