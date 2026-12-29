#pragma once
#include <atomic>
#include <cstring>
#include <string>

#include "deepseek_types.h"
#include "tts_backend.h"

namespace Ai {

// POST /v1/tools/tts  {"text","voice_id","format":"pcm","filter_markdown":true}
// The response body is a raw stream of 24 kHz mono 16-bit PCM. A mid-stream
// disconnect is a failure (Truncated); already played audio is never replayed.
class DeepSeekTts : public TtsBackend {
public:
    explicit DeepSeekTts(const DeepSeekConfig& config) : config_(config) {}
    const char* name() const override { return "deepseek-tts"; }
    uint32_t sampleRate() const override { return 24000; }
    TtsResult synth(const std::string& text, TtsSink sink, void* context,
                    const std::atomic<bool>* cancel = nullptr) override;

private:
    DeepSeekConfig config_;
};

}  // namespace Ai
