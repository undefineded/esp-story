# 语音 API 实测笔记（DeepSeek 直连，P0）

> 写于 2026-12-29。对应规划 [voice-assistant-plan.md](voice-assistant-plan.md) §5/§6.1/§6.2/§6.9 与
> [语音方案交接文档](voice-assistant-handoff.md) P0 任务 A。探针脚本：[tools/voice_api_probe.py](../tools/voice_api_probe.py)。
>
> **数据状态说明**（重要）：
> - 「已实测」= 2026-12-29 在本机（Windows / Python 3.13.14 / OpenSSL 3.5.7）跑脚本实测，已回填到本文。
> - 「官方文档」= 2026-12-28 核对 `api-docs.deepseek.com` 的接口文档，字段名可直接照抄；带 Key 的线上行为待补测。
> - 「待回填」= 需要 `DEEPSEEK_API_KEY` 才能产生的数据（本次环境未设置该环境变量，脚本未跑带鉴权链路）。
>   设置 Key 后按 §9 顺序跑一遍脚本，把输出贴到对应表格即可。

## 1. 接口总览

统一域名 `https://api.deepseek.com`（`base_url`，设备侧固定此域名与根 CA，不跟随重定向），
鉴权头 `Authorization: Bearer <DEEPSEEK_API_KEY>`。三个接口都是 HTTPS/443、HTTP/1.1 即可（服务端 openresty）。

| 能力 | 方法与路径 | 请求 | 响应 | 关键限制 |
| --- | --- | --- | --- | --- |
| ASR | `POST /v1/tools/asr` | `multipart/form-data`，字段 `file`（WAV 或 Ogg Opus） | `application/json` `{request_id, text, duration_ms}` | 非流式；WAV 16-bit PCM，采样率 8k/16k/22.05k/24k/32k/44.1k/48k，单声道或双声道（只识别左声道）；≤8 MiB；≤120 s；上传 ≤10 min；账号并发 ≤50 |
| LLM | `POST /chat/completions` | `application/json`，OpenAI 兼容；`model:"deepseek-flash"` | `stream:true` 时 SSE（`data: {...}\n\n`，`data: [DONE]` 结束） | 设备用 `stream:true`、`max_tokens≈200`、**关 thinking**；上下文 1M，最大输出 384K |
| TTS | `POST /v1/tools/tts` | `application/json` `{text, voice_id, format:"pcm"}` | 响应体流式裸 PCM（24 kHz、16-bit 有符号、单声道；官方称 `Content-Type: audio/pcm`） | 文本非空、≤10,000 计费字符；请求体 ≤64 KiB；单次 ≤30 min 音频；账号并发 ≤50；不支持语速调节；中途断开须按失败处理 |

首版设备只用上面三个 HTTP 接口；TTS 的 WebSocket 路径（`wss://api.deepseek.com/v1/tools/tts`）不实现（§3.4 仅备查）。

## 2. TLS 与根 CA（已实测）

### 2.1 实际证书链（2026-12-29 本机实测）

`python tools/voice_api_probe.py ca` 用**系统默认信任库**校验通过，实际链 3 张：

| # | Subject CN | Issuer CN | 有效期（UTC） | SHA-256 指纹 |
| --- | --- | --- | --- | --- |
| 0 leaf | `api.deepseek.com` | `TrustAsia DV TLS RSA CA 2025` | 2026-11-17 → 2027-02-14 | `caffa9e293a2cb4b4523e9aa93d58d6dce061ad3790adb724c8c4f3109aa0afa` |
| 1 中间 | `TrustAsia DV TLS RSA CA 2025` | `DigiCert Global Root G2` | 2025-01-08 → 2035-01-07 | `a2bdaa59bf9e8c3fc1fd4a94a85159b5618be132b162c594944cad4377eca78c` |
| 2 **根** | `DigiCert Global Root G2` | `DigiCert Global Root G2`（自签） | 2013-08-01 → 2038-01-15 | `cb3ccbb76031e5e0138f8dd39a23f9de47ffc35e43c1144cea27d46a5ab1cb5f` |

- **设备固定根 CA：`DigiCert Global Root G2`**（DigiCert Inc, US，自签，RSA 2048，有效期到 2038-01-15，够设备生命周期）。
- 仅加载这一张根证书（`ssl.SSLContext` 只装它）实测可完成校验（`PINNED OK`），且 hostname 不匹配仍会被拒。
- **不要 pin leaf 或中间证书**：leaf 2027-02-14 到期会由服务端自动轮换，中间证书也可能换发商链；固定根即可。
- 下载来源（2026-12-29 实测该 URL 返回 914 B DER，SHA-256 与上表一致）：
  - `https://cacerts.digicert.com/DigiCertGlobalRootG2.crt`（DER，914 字节）
  - 说明页：`https://www.digicert.com/kb/digicert-root-certificates.htm`
  - 也可直接使用脚本产出的 PEM：运行 `ca`/`all` 后写到 `tools/out/voice-api/root_ca.pem`
    （PEM，`-----BEGIN CERTIFICATE-----`，DER 914 B，`sha256=cb3ccbb7…cb5f`）。
- 设备侧（P2）：`esp_http_client_config_t.cert_pem` 只嵌入这一张根证书（约 1 KB DER / PEM 文本约 1.3 KB，
  比 `crt_bundle` 省 ~64 KB Flash），保持 `skip_cert_common_name_check=false`、不关闭校验；`disable_auto_redirect=true`；
  Key 只发往 `api.deepseek.com`。

### 2.2 连接与握手实测（2026-12-29，本机宽带）

| 指标 | 实测值 |
| --- | --- |
| DNS 解析 | 16.7–72.8 ms（首次冷解析 72.8 ms；解析结果 `14.29.51.120`、`14.116.174.67`，多 IP，**不要固定 IP**） |
| TCP 建连 | 32.5–61.1 ms |
| TLS 握手 | 21.5–31.8 ms（含 TLSv1.3 完整握手） |
| 协议 / 套件 | `TLSv1.3` / `TLS_AES_256_GCM_SHA384` |
| ALPN | 不提供时为 none（HTTP/1.1）；若客户端提供 `h2,http/1.1` 服务端选 `h2`。设备用 HTTP/1.1 即可 |
| 未鉴权完整请求（含 TLS+HTTP，返回 401） | 116–149 ms |

> 设备侧注意：ESP32-S3 做 TLS 握手在 2.4G Wi-Fi 上明显慢于 PC（规划预留 0.2–0.4 s/次），
> 复用同一个 `esp_http_client` 连接（keep-alive）可省掉后续请求的 DNS/TCP/TLS。

## 3. 请求/响应字段速查（照抄清单）

### 3.1 ASR：`POST /v1/tools/asr`

**请求头**：`Authorization: Bearer <key>`；**不要手写** `Content-Type` 的 boundary 之外的东西，
`Content-Type: multipart/form-data; boundary=<随机串>` 由客户端生成。

**multipart 表单**：

| 字段 | 类型 | 说明 |
| --- | --- | --- |
| `file`（唯一字段） | 二进制文件 | 16-bit PCM WAV 或 Ogg Opus，按文件内容识别格式；设备固定上传 **16 kHz、单声道、16-bit PCM WAV**；`filename="speech.wav"`，分片 `Content-Type: audio/wav` |

**限制**：WAV 采样率仅支持 8000/16000/22050/24000/32000/44100/48000 Hz；双声道只识别左声道；
文件 ≤8 MiB；音频时长 ≤120 s；上传需 ≤10 min；每账号并发 ≤50。
设备录音上限 15 s ≈ 480 KB，远低于 8 MiB。

**响应（200，`application/json`）**：

```json
{
  "request_id": "0b8c1c7e-3c0e-4d0f-9d3a-5f2a6f7e8b90",
  "text": "上海今天天气怎么样？",
  "duration_ms": 3200
}
```

| 字段 | 含义 | 设备用法 |
| --- | --- | --- |
| `request_id` | 请求 ID | 只进调试日志，不上屏 |
| `text` | 转写文本（可能为空串） | 空 → 提示没听清回待机；非空 → 先 `LocalIntent` |
| `duration_ms` | 音频时长（毫秒） | 用于统计/计费核对 |

- 错误：`400` 非 16-bit PCM WAV / Ogg Opus 或缺少 `file` 字段；`408` 上传未在 10 分钟内完成；
  `413` 文件 >8 MiB；`429` 并发超限；`503` 服务忙；`504` 识别超时。
- 计费：按音频时长精确到秒，**不足 1 秒按 1 秒**；刊例 ¥0.78/小时，限时五折 ¥0.39/小时（USD：$0.116 / $0.058 每小时）。
- 没有语种、模型、提示词、热词参数；语种自动识别。

### 3.2 LLM：`POST /chat/completions`

**请求头**：`Authorization: Bearer <key>`、`Content-Type: application/json`、`Accept: text/event-stream`（流式）。

**请求体字段**（2026-12-28 官方文档，`deepseek-flash` 现由 `DeepSeek-V4.1-Flash-1214` 服务）：

| 字段 | 类型 / 取值 | 默认 | 设备首版用法 |
| --- | --- | --- | --- |
| `model` | `"deepseek-flash"`（或 `"deepseek-v4-pro"`） | 必填 | `"deepseek-flash"`（`AiConfig.model`） |
| `messages` | `{role: system\|user\|assistant\|tool, content}` 数组 | 必填 | `system` 固件常量 + 最近 6 轮历史 + 本轮 `user` |
| `stream` | bool | `false` | **`true`**（SSE） |
| `thinking` | `{"type": "enabled" \| "disabled"}` | 省略时**开启 thinking** | **`{"type": "disabled"}`**（关 thinking，见下） |
| `reasoning_effort` | `"none" \| "low" \| "high" \| "max"` | `"high"` | 不传；若不用 `thinking` 可用 `"none"` 达到同等关闭效果 |
| `max_tokens` | int（非思考模式默认 8K；上限 384K） | — | 约 `200`（儿童短答） |
| `temperature` | 0–2 | `1` | 仅在**非思考模式**生效；thinking 下无效（可设 0.8 之类，非必需） |
| `top_p` | (0,1] | 视模型 | `deepseek-flash`：非思考模式**固定 1.0 且忽略传入值**，设备不用传 |
| `stream_options` | `{"include_usage": bool}` | — | 不必传：最后一块（`[DONE]` 前）本来就会带完整 `usage` |
| `safety_check` | `{"level": "low" \| "high"}` | `low` | 内容安全参数（DeepSeek 扩展）。`low` = 默认检查；`high` = 基本风控，审查输入+输出，响应会多 `safety_tokens`。规划要求"先按开启实现"，脚本默认显式带 `{"level":"low"}` 并可用 `--safety-check` 对比延迟 |
| `tools` / `tool_choice` | OpenAI 兼容函数工具 | 无 / `auto` | P2 不带；P3 再加（工具名 `play_local`/`media_control`/`set_volume`/`go_home`） |
| `stop` | string / string[]（≤16 个，单个 ≤512 B） | null | 不用 |
| `response_format` | `{"type":"text"\|"json_object"}` | 文本 | 不用 |
| `user_id` | ASCII 字符串 ≤512 B | — | 可选；设备可固定填一个非隐私标识（如 `storybox`） |

**关 thinking 的确认字段（官方文档 → 待带 Key 复核）**：
- 官方（OpenAI 格式）控制参数：**`"thinking": {"type": "disabled"}`**；等价写法 `"reasoning_effort": "none"`。
  两者同时存在时 `thinking` 优先。thinking 模式**默认开启**（默认 effort `high`），所以设备必须显式关闭。
- 用 OpenAI Python SDK 时要放 `extra_body={"thinking": {"type": "disabled"}}`。
- 非官方字段（如 `enable_thinking`）不应依赖；脚本 `thinking` 子命令会对比四种写法
  （`thinking.disabled` / `reasoning_effort:none` / 默认开启 / `enable_thinking:false`），
  以 `reasoning_content` 是否出现 + 首字延迟判定。**实测结果：待回填**（见 §8）。

**流式响应（SSE）**：每行 `data: <JSON>`，行间空行；结束为 `data: [DONE]`。JSON 里：
- `choices[].delta.content`：正文增量（UTF-8 文本）；
- `choices[].delta.reasoning_content`：思维链增量（关 thinking 后应**不出现**；设备也一律丢弃）；
- `choices[].finish_reason`：`stop` / `length` / `content_filter` / `tool_calls` / `insufficient_system_resource` / `aborted`；
- 最后一块（`[DONE]` 前）带 `usage`：`prompt_tokens`、`completion_tokens`、`total_tokens`、
  `prompt_cache_hit_tokens`、`prompt_cache_miss_tokens`、`completion_tokens_details.reasoning_tokens`、
  （仅 `safety_check.high`）`completion_tokens_details.safety_tokens`。
- 响应 JSON 顶层还有 `id`、`created`、`model`、`system_fingerprint`、`object`。
- 实测响应头有 `x-ds-trace-id`（服务端 openresty），调试日志可记。
- 设备解析要点：按 `\n` 切行、只处理以 `data:` 开头的完整行；跨 TCP 块拼接字节后再按行解码 UTF-8，
  不能按字节分片直接解 UTF-8；遇到 `[DONE]` 或非空 `finish_reason` 结束。`safety_check.high` 时若
  `finish_reason == "content_filter"` 或正文为空，按"不能回答这个"处理（提示/换话题，不进 TTS）。
- 内容安全/审核失败还可能在 `choices[].message.refusal`（非流式字段）体现；首版按空正文 + `content_filter` 兜底。

**错误**：`400` 格式错误（如 `stream_options` 未配 `stream:true`）；`401` 鉴权失败；`402` 余额不足；
`422` 参数无效；`429` 限流；`500`/`503`/`504` 服务异常。错误包结构见 §5.1。

### 3.3 TTS：`POST /v1/tools/tts`

**请求头**：`Authorization: Bearer <key>`、`Content-Type: application/json`、`Accept: audio/pcm`（可选）。

| 字段 | 类型 / 取值 | 默认 | 设备用法 |
| --- | --- | --- | --- |
| `text` | string，非空，≤10,000 计费字符 | 必填 | 分句后的单句（首版 `prompt` 约束 1–3 句） |
| `voice_id` | `"stella"`（女声）\| `"tide"`（男声） | `"stella"` | `AiConfig.voice`；提示音固定 `stella` |
| `format` | `"wav"` \| `"pcm"` | `"wav"` | **`"pcm"`**（响应体即裸 PCM，无 JSON 包装） |
| `filter_markdown` | bool | `true` | 保持默认 `true` |

**响应（200）**：音频边合成边在响应体流式返回。`format:"pcm"` 时为 **24 kHz、16-bit 有符号、单声道裸 PCM**，
官方称 `Content-Type: audio/pcm`（脚本会记录实际响应头与 `Content-Length`/`Transfer-Encoding`）。
`format:"wav"` 时为 `audio/wav` 文件流。单次请求最多返回 30 分钟音频；请求体 ≤64 KiB。
**若音频已开始返回后合成失败，响应会中途断开，提前结束的响应必须视为失败**（已播不回滚，未播句报错）。

- 音色：`stella`（女声，默认）、`tide`（男声）；无其他音色；**不支持语速/音量参数**（音量由设备 `applyGain`/`clampVolume` 做）。
- 语种自动识别，支持普通话、粤语、英语、日语、韩语、马来语、阿拉伯语、印尼语、泰语、越南语等，无语言参数。
- 错误：`400` 没有可朗读文本或文本未通过内容审核（`Content Exists Risk`）；`401/403` 鉴权失败；`429` 并发超限；`503` 服务忙；`504` 合成超时。
- 计费：按计费字符，**汉字算 2 个字符**，英文字母/数字/空格等算 1 个；刊例 ¥3/万字符，限时五折 ¥1.5/万字符（USD：$0.45 / $0.225 每 10,000 字符）。按句多次请求不额外收费（按字符累计）。

### 3.4 TTS WebSocket（首版不用，备查）

- `wss://api.deepseek.com/v1/tools/tts?voice_id=stella&format=pcm`；可选 `format=pcm|opus`（`opus` 为无容器裸包，不能直接存 Ogg）。
- 鉴权：`Authorization: Bearer <key>` 或子协议 `Sec-WebSocket-Protocol: tts, bearer.<key>`。
- 发送 `{"event":"text","text":"..."}` 分片，最后 `{"event":"finish_text"}`；二进制帧为 PCM；文本帧 `{"event":"finish","code":"success","message":"..."}`。
- 60 s 无文字断开；服务端每 25 s ping；单次 ≤10,000 字符、≤30 min。
- 错误码：`invalid_input`、`content_filter`、`input_timeout`、`service_error`。

## 4. 耗时基线

### 4.1 已实测（无 Key 部分，2026-12-29）

见 §2.2：PC 直连 DNS 16.7–72.8 ms、TCP 32.5–61.1 ms、TLS 21.5–31.8 ms，完整 401 请求 116–149 ms。
`ca` 模式打印的证书链与耗时是后续 P1/P2 对比 TLS 内存/时间的基线。

### 4.2 5 个典型问题分阶段耗时（待回填）

`python tools/voice_api_probe.py bench` 会依次对 5 个内置问题（"为什么天空是蓝色的？" / "讲一个小兔子和小乌龟的故事吧。" /
"月亮为什么有时候是弯的？" / "恐龙是怎么灭绝的？" / "我有点不开心，怎么办呀？"）跑：
TTS 合成问题（代替真机录音）→ 重采样 16 kHz WAV → ASR → LLM（关 thinking）→ 首句 TTS；并把结果写入
`tools/out/voice-api/bench-*.json`。口径：`说完→第一声 = asr_total + llm_first_content + tts_first_byte`（**不含 VAD/尾静音**，与验收口径一致）。

| # | 问题 | ASR 音频时长 | ASR 总耗时 | LLM 首字 | LLM 总耗时 | 首句 TTS 首字节 | 首句 TTS 总耗时 | 说完→第一声 | 单轮成本 USD（五折） |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| 1 | 为什么天空是蓝色的？ | 待回填 | 待回填 | 待回填 | 待回填 | 待回填 | 待回填 | 待回填 | 待回填 |
| 2 | 讲一个小兔子和小乌龟的故事吧。 | 待回填 | 待回填 | 待回填 | 待回填 | 待回填 | 待回填 | 待回填 | 待回填 |
| 3 | 月亮为什么有时候是弯的？ | 待回填 | 待回填 | 待回填 | 待回填 | 待回填 | 待回填 | 待回填 | 待回填 |
| 4 | 恐龙是怎么灭绝的？ | 待回填 | 待回填 | 待回填 | 待回填 | 待回填 | 待回填 | 待回填 | 待回填 |
| 5 | 我有点不开心，怎么办呀？ | 待回填 | 待回填 | 待回填 | 待回填 | 待回填 | 待回填 | 待回填 | 待回填 |
| 均值 | — | — | 待回填 | 待回填 | 待回填 | 待回填 | 待回填 | 待回填 | 待回填 |

> 备注：`bench` 的 ASR 输入是 TTS 合成的干净语音，不含真机麦克风底噪/儿童音色；ASR 文本与问题相似度
> （`asr_text_similarity`）只用于确认链路格式。真机识别率在 P1（B1 录音验证件）单独验收。
> LLM 轮次含 `system` 提示词（约 150 汉字）与 `user` 一句；答案 `max_tokens=200`。

### 4.3 规划预估（未实测前参考，规划 §5）

| 阶段 | 预估 |
| --- | --- |
| 尾静音判定（VAD） | 0.5–0.8 s（bench 口径不含） |
| 上行 5 s WAV（160 KB）+ ASR | 0.9–2.3 s |
| 本地意图点播 | < 0.05 s（只花 ASR） |
| LLM 首字 | 0.3–0.8 s（关 thinking；首次 TLS 握手另加 0.2–0.4 s） |
| TTS 首帧 | 0.2–0.6 s |
| **说完 → 第一声（对话）** | **约 2–4 s** |
| **说完 → 点播起播** | **约 1–2.5 s** |

## 5. 错误码映射

### 5.1 错误包结构（已实测，2026-12-29）

未鉴权请求实测响应（`Authorization` 缺失或 Key 无效）：
- HTTP 状态行：`401 Authorization Required`；响应头 `Content-Type: application/json`、`Server: openresty`、
  `x-ds-trace-id: <hex>`；身体：

```json
{
  "error": {
    "message": "Authentication Fails (missing key) (request_id: 92a8366d-f008-4e1f-93ef-bc9fb6710fd8)",
    "type": "authentication_error",
    "param": null,
    "code": "authentication_error"
  }
}
```

- Key 无效时 `message` 为 `Authentication Fails, Your api key: ****<尾4位> is invalid (request_id: ...)`，
  服务端只回显掩码尾 4 位。设备**不要把 message 原样进日志/上屏**（含 request_id 与尾号），只取
  `error.type` / `error.code` 与 HTTP 状态做映射；调试日志最多记 `x-ds-trace-id`。
- 鉴权在路由之前：未带 Key 请求未知路径也先返回 `401`（`errors` 模式实测 `GET /v1/tools/nope` → 401）。
  带 Key 的其余错误码实测用 `python tools/voice_api_probe.py errors` 回填（见 §8.3）。

### 5.2 状态码 → 设备行为（规划 §5 统一映射）

| HTTP | 文档 code/原因 | 常见来源 | 设备行为（P2 实现照此） |
| --- | --- | --- | --- |
| 400 | `invalid_request_error`；格式错误 / 空文本 / 内容风险（TTS `Content Exists Risk`）/ ASR 非 16-bit PCM WAV 或缺少 `file` | 请求构造错、文本被审核拦住 | 不重试；记 type/code；对话场景提示"没听懂/换个问题"；TTS 文本被拦则该句跳过或播固定 `prompt_forbidden_content` |
| 401 | `authentication_error`；Key 无效或缺失 | Key 未配置/被吊销 | 不重试；提示家长重新配置（屏显"请先配置 API Key" + 可选 `prompt_no_key`），可不进语音页 |
| 402 | `insufficient_balance`；余额不足 | 账号欠费 | 不重试；同"未开通"处理，日志记一次 |
| 408 | 上传过慢（ASR 10 min 内未完） | 弱网 | 报"网络不可用"，回本地播放器 |
| 413 | 文件 >8 MiB | 不应出现（15 s≈480 KB） | 不重试；检查录音上限 |
| 422 | `invalid_parameters`；参数无效 | 字段写错（如未知字段组合） | 不重试；记日志，升级固件修字段 |
| 429 | 并发/QPS 超限 | 账号同时请求过多 | 退避 0.5–1 s **重试 1 次**；仍失败报"服务忙" |
| 500 | 服务端错误 | 偶发 | 可重试 1 次；仍失败报"服务忙" |
| 503 | 服务过载 | 高流量 | 退避后**重试 1 次**；仍失败报"服务忙" |
| 504 | 网关/识别/合成超时 | 云端超时 | **重试 1 次**；仍失败报"服务忙" |
| — | TLS/DNS/连接超时/读超时 | 断网、证书失败 | 不重试或最多 1 次；报"网络不可用，可以用按键选择" |
| 200 但流中断 | TTS/LLM 响应体提前结束 | 云端中途失败 | TTS 已播不回滚、未播句报错；LLM 已显示部分保留、提示出错 |

**设备超时（规划 §5）**：连接 5 s；ASR 总 20 s；LLM 首字节 10 s、空闲 15 s；TTS 首字节 5 s、空闲 10 s。
脚本 `--timeout` 默认 60 s（仅探针方便，不是设备值）。

## 6. 成本量级

### 6.1 官方价格（2026-12-28 核对；美元页与人民币页口径略有差异，以控制台为准）

| 项 | 刊例价 | 限时五折 | 计费单位 |
| --- | --- | --- | --- |
| ASR | ¥0.78/小时（$0.116/小时） | ¥0.39/小时（$0.058/小时） | 按秒，不足 1 秒按 1 秒 |
| TTS | ¥3/万计费字符（$0.45/万字符） | ¥1.5/万计费字符（$0.225/万字符） | 汉字=2 字符，其余=1 |
| LLM `deepseek-flash` 输入（缓存命中） | $0.003/1M（谷时） / $0.006/1M（峰时） | — | token |
| LLM `deepseek-flash` 输入（缓存未命中） | $0.15/1M（谷时） / $0.3/1M（峰时） | — | token |
| LLM `deepseek-flash` 输出 | $0.6/1M（谷时） / $1.2/1M（峰时） | — | token |

峰时 = UTC 周一至周五 01:00–04:00 与 06:00–10:00（不含中国法定节假日），其余时间含周末均为谷时（五折）。
`deepseek-flash` 并发上限 2500；ASR/TTS 并发上限 50。

### 6.2 单轮估算（模板；`bench` 回填实际值）

公式（五折价，谷时）：
- `ASR = ceil(音频秒数)/3600 × $0.058`（人民币 `×¥0.39`）
- `TTS = 计费字符/10000 × $0.225`（人民币 `×¥1.5`）
- `LLM = cache_hit_tokens/1e6×$0.003 + miss_tokens/1e6×$0.15 + completion_tokens/1e6×$0.6`（峰时翻倍）

算例（按规划典型一轮：录音 4 s、回答 40 汉字、`system`+历史约 250 输入 token、输出 50 token）：

| 项 | 计算 | USD（五折） | CNY（五折） |
| --- | --- | --- | --- |
| ASR | 4 s → 0.001111 h | $0.000064 | ¥0.00043 |
| TTS | 40 汉字 = 80 计费字符 | $0.001800 | ¥0.0120 |
| LLM | 输入 250×$0.15/1M + 输出 50×$0.6/1M | $0.000068 | — |
| **一轮合计** | TTS 占绝对大头（~93%） | **≈ $0.0019** | 语音部分 ≈ ¥0.0124 |
| **每天 10 轮** | — | **≈ $0.019/天** | 语音部分 ≈ ¥0.124/天 |

- 本地意图命中（点播/控制）= **只有 ASR**：4 s ≈ $0.000064；15 s 上限 ≈ $0.00024；每天 10 次点播 ≈ $0.0024/天，**0 LLM/TTS 费用**。
- 主会话每日 10 轮量级仍是 **$0.02/天**（规划预估 $0.02–0.04/天，含峰时/更长回答）；真正成本在 TTS 字符数。
- 实测成本以 `bench` 的 `stats.avg_cost_usd_discount` / `daily_10_rounds_usd` 为准（写入 §4.2/§9）。
- 以上不含 TTS 合成 5 个问题的测试输入费用（仅探针 `bench` 产生，设备不会发生）。

## 7. 固定提示音素材（plan §6.9）

`python tools/voice_api_probe.py prompts` 用 `stella` 合成 4 条固定提示音到 `tools/out/voice-api/prompts/`，
每条输出 `<name>.pcm`（24 kHz / 16-bit 有符号 / 单声道裸 PCM，与 TTS 同通路）和 `<name>.wav`（试听用），
并写 `prompt_manifest.json`（文本、字节数、时长、sha256、峰值 dBFS）。P2 再把 `.pcm` 转成 C 数组入库
（24 kHz 16-bit 单声道 = 48,000 B/s）。

| 资源 | 文案（建议稿，见规划 §6.9） | 目标时长 | 目标大小 |
| --- | --- | --- | --- |
| `prompt_child_lock` | 小朋友，语音功能现在被锁住了，请找爸爸妈妈帮忙打开吧。 | ≈5 s | ≈240 KB |
| `prompt_time_limit` | 今天的使用时间到啦，明天再来和我聊天吧。 | ≈3.5 s | ≈168 KB |
| `prompt_forbidden_content` | 这个现在不能听哦，换一个吧。 | ≈2 s | ≈96 KB |
| `prompt_no_key`（可选） | 语音功能还没有开通，请找爸爸妈妈设置一下。 | ≈3 s | ≈144 KB |

- **当前已入库的素材是临时占位**：环境未设置 `DEEPSEEK_API_KEY`，无法调用 DeepSeek TTS `stella`；
  已用 Windows SAPI 中文女声（Microsoft Huihui）按同一文案合成 WAV，再由
  `tools/embed_voice_prompts.py` 转为 24 kHz/16-bit/单声道 PCM 生成
  `components/ai/src/voice_prompts_data.cpp`（`tools/out/voice-api/prompts/` 内有 WAV + manifest）。
  实测时长 7.02 / 5.31 / 3.70 / 5.50 s（共 ~1.03 MB Flash，全部直接链接进固件）。
  **设置 `DEEPSEEK_API_KEY` 后**：跑 `python tools/voice_api_probe.py prompts`（写入 `tools/out/voice-api/prompts/*.pcm`），
  再跑 `python tools/embed_voice_prompts.py` 重新生成 C++ 数组并重新编译/烧录，即换成 `stella` 正式素材。
- 文案未最终确认，改文案只需重跑 `prompts` + `embed_voice_prompts.py`。
- 播放经 `Audio::Engine` TX-only，不联网、不依赖 Key；音量受 `clampVolume()` 限制；门控提示音不计入
  家长配额（`App::parentalTick` 只看对话会话）。

## 8. 待回填清单（设置 Key 后按序执行）

```powershell
# 仅当前窗口有效，不要把 Key 写入文件/仓库
$env:DEEPSEEK_API_KEY = "sk-..."

python tools/voice_api_probe.py all        # TLS 链 + ASR + LLM SSE + TTS(stella,tide)，保存 root_ca.pem / pcm / wav
python tools/voice_api_probe.py thinking   # 实测关 thinking 字段（对比 4 种写法）
python tools/voice_api_probe.py bench      # 5 个典型问题分阶段延迟 + 单轮成本 → 填 §4.2
python tools/voice_api_probe.py errors     # 带 Key 的 400/422/404 等错误包 → 填 §8.3
python tools/voice_api_probe.py prompts    # 生成 §7 固定提示音 PCM/WAV + manifest
```

> 脚本只从环境变量读 Key，不打印、不落盘；错误消息里的 `sk-*` 会被打码。产物都在 `tools/out/voice-api/`（已 gitignore）。

### 8.1 待回填 A：关 thinking 字段实测（`thinking-*.json`）

| 写法 | HTTP | reasoning 字符数 | 首字 ms | 总 ms | 结论 |
| --- | --- | --- | --- | --- | --- |
| `thinking:{"type":"disabled"}` | 待回填 | 待回填 | 待回填 | 待回填 | 预期：接受且无 reasoning_content → **设备采用** |
| `reasoning_effort:"none"` | 待回填 | 待回填 | 待回填 | 待回填 | 预期：等价关闭 |
| 省略 thinking（默认开启） | 待回填 | 待回填 | 待回填 | 待回填 | 预期：出现 reasoning_content、首字明显更迟 |
| `enable_thinking:false` | 待回填 | 待回填 | 待回填 | 待回填 | 预期：未知字段被忽略或 422，不可依赖 |

### 8.2 待回填 B：流式响应头与分块实测（`all-*.json`）

- LLM 实际响应 `Content-Type`（预期 `text/event-stream`）、`x-ds-trace-id`、`first_event_ms` / `first_content_ms` / 事件数 / `[DONE]`。
- TTS `Content-Type`（官方 `audio/pcm`）、`Transfer-Encoding` 或 `Content-Length`、`first_byte_ms`、chunk 数（`incremental_read` 应为 true）、
  PCM 时长/峰值/RMS/削波数、`stella` vs `tide` 听感与耗时。当前这几项**均为待回填**（无 Key 未跑到 200 分支）。

### 8.3 待回填 C：带 Key 错误用例（`errors-*.json`）

`errors` 模式在无 Key 时已实测：三个接口缺 Authorization / 错误 Key → `401`、错误包结构一致（`type=code=authentication_error`）；
未知路径无 Key 也先 `401`。带 Key 后再补：非法 JSON、`stream_options` 未配 `stream:true`、不存在的模型、
TTS 空文本/未知 `voice_id`、ASR 缺 `file` / 非音频内容、带 Key 的未知路径（预期 404）的实际状态与 `error.code`。

## 9. 设备端实现对照（P2 照抄）

1. **TLS**：`esp_http_client_config_t`：`url="https://api.deepseek.com/..."`、`method=HTTP_METHOD_POST`、
   `cert_pem=<root_ca.pem 文本>`、`timeout_ms=5000`、`disable_auto_redirect=true`、`keep_alive_enable=true`；
   不要设 `skip_cert_common_name_check=true`，不要用 `crt_bundle` 全量（单根即可）；每个请求头带 `Authorization: Bearer <key>`。
2. **ASR**：`POST /v1/tools/asr`；`multipart/form-data` 字段名 `file`、`filename="speech.wav"`、`Content-Type: audio/wav`；
   文件体 = 44 B WAV 头（PCM、单声道、16000 Hz、16-bit）+ 16 kHz PCM；响应 `cJSON` 取 `text`、`duration_ms`、`request_id`。
3. **LLM**：`POST /chat/completions`；body `{"model":"deepseek-flash","messages":[...],"stream":true,"max_tokens":200,"thinking":{"type":"disabled"},"safety_check":{"level":"low"}}`
   （`safety_check` 默认 `low`，可按 P2 实测改）；按行解析 `data:` JSON，取 `choices[0].delta.content`；
   忽略 `reasoning_content`；`[DONE]` 或 `finish_reason` 结束；最后一块取 `usage`；不要发 `top_p`（非思考模式被忽略）。
4. **TTS**：`POST /v1/tools/tts`；body `{"text":"<单句>","voice_id":"stella","format":"pcm","filter_markdown":true}`；
   响应体按 1–2 KB 增量读入 PSRAM 抖动缓冲（目标 0.8–1.5 s），按 s16le/mono/24 kHz 写 I2S；`Content-Length`
   存在时校验实收字节数，提前 EOF 视为本句失败（已播不回滚）；取消 = 关闭句柄并清队列。
5. **错误处理**：按 §5.2 表映射；`429/503/504` 退避 0.5–1 s 重试 1 次；日志只记状态码、`error.code`、`x-ds-trace-id`，
   不记 `error.message`、不记 Key、不记原始请求头。
6. **根 CA**：用 `tools/out/voice-api/root_ca.pem`（或 `https://cacerts.digicert.com/DigiCertGlobalRootG2.crt` 的 DER 转 PEM），
   嵌入固件常量；校验指纹 `cb3ccbb76031e5e0138f8dd39a23f9de47ffc35e43c1144cea27d46a5ab1cb5f`。

## 10. 与规划稿的差异 / 注意

- 规划 §5 写"LLM 关 thinking"当时参数未定；现官方已明确：**`thinking: {"type": "disabled"}`**（或 `reasoning_effort:"none"`），
  默认是**开启**，必须显式关闭。P2 `deepseek_llm.cpp` 直接照 §3.2 写请求体。
- 规划 §6.3 提到的"内容安全参数（可开关）"对应官方扩展字段 **`safety_check: {"level": "low"|"high"}`**（默认 `low` 即开启检查）；
  具体选 `low` 还是 `high` 待 §4.2 延迟实测后定，首版建议显式 `low`。
- 官方 TTS 对 PCM 的 `Content-Type` 记为 `audio/pcm`；脚本会记录真实响应头，若与文档不符以脚本为准并更新本文。
- 官方 ASR 明确"双声道只识别左声道"；设备上传单声道 16 kHz WAV 即可，无需立体声。
- 价格页人民币与美元两套刊例价略有换算差（如 ASR ¥0.39/h vs $0.058/h），本文两套都列，验收成本只用其中一套口径并在表里注明。
- 不要固定解析出的 IP（`14.29.51.120` / `14.116.174.67` 多 IP + 可能变动），设备走 DNS + SNI 校验证书。
