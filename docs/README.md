# 文档索引

当前使用指南：

- [视频播放器、转换和性能统计](idf-video-player.md)，[性能优化待办](PERFORMANCE-TODO.md)
- [音频/视频卡顿排查记录](audio-video-bugfix-log.md)：两次断音的现场数据、误判和最终修复。
- [RAM 精简与视频帧率排查记录](ram-and-video-fps-log.md)：按 V2 建议做的内存精简实测、故事目录树语义、以及「视频内嵌音频卡顿」第三轮的计数器判别法（帧率吞吐，不是缓冲深度）。
- [视频打不开与内部 RAM 排查记录](video-ram-bugfix-log.md)：视频列表卡顿、`渲染资源不足` 的内部 RAM 根因、回归溯源与可复用排查方法。
- [显示刷新](display-refresh.md)、[主页资源](home-design.md)、[媒体索引](media-index.md)
- [USB 文件传输](file-transfer-refactor.md)、[PN532 和桌面端能力边界](pn532-i2c.md)
- [硬件验收清单](idf-hardware-acceptance.md)、[验收记录](idf-acceptance-log.md)
- [V2.0 硬件评审清单](v2-hardware-checklist.md)：投板前必改项、待确认项与回板 bring-up 勾选项。
- [USB 只读诊断](idf-usb-readonly.md)：仅适用于诊断配置，不是产品配置说明。
- [语音唤醒对话升级规划](voice-assistant-plan.md)：不采用小智固件，设备直连 DeepSeek 官方 API（ASR/LLM/TTS），API Key 存板载 EEPROM（AT24C512C @0x50）；语音点播本地文件为主功能（P2 本地意图直通），童锁/超时只播本地固定音频，P4 用官方开放词「你好小安」`wn9_nihaoxiaoan_tts2` 唤醒（后续可换词）（规划稿 v7，尚未实施）；**编码入口见 [语音方案交接文档](voice-assistant-handoff.md)**。
- [语音 API 实测笔记](voice-api-notes.md)：DeepSeek ASR/LLM/TTS 请求响应字段速查、TLS 链与固定根 CA（DigiCert Global Root G2）、耗时/成本、错误码映射与设备实现清单（P0，探针 `tools/voice_api_probe.py`）。
- [语音唤醒对话实现说明](voice-assistant-implementation.md)：P1–P5 设备端实现（EEPROM/AiConfig、Audio::Engine、components/ai 与 voice、语音页/门控/点播、`ai` 路由、工具与验证清单）；[改动记录](changes/2026-12-29-voice-assistant.md)。

历史资料：`idf-migration-plan.md`、`idf-migration-progress.md`、`idf-handoff.md`、`idf-player-stack-eval.md` 保存迁移时的计划、实验和现场记录，其中构建路径、版本及功能状态不代表当前实现。以根目录 README、代码和上述当前指南为准。`home-preview.*`、`font-comparison.*` 和截图为设计参考，可能与现行界面不同。
