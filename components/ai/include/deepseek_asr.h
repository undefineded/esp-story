#pragma once
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>

#include "ai_status.h"
#include "deepseek_types.h"

namespace Ai {

struct AsrResult {
    Status status = Status::Internal;
    int http_status = 0;
    std::string text;
    uint32_t duration_ms = 0;
    std::string request_id;
    uint32_t total_ms = 0;
    std::string error_code;
    std::string error_message;
};

// POST /v1/tools/asr  multipart/form-data field "file" (16-bit PCM WAV).
// Non-streaming; one retry for transient 429/503/504/timeout/network errors.
class DeepSeekAsr {
public:
    explicit DeepSeekAsr(const DeepSeekConfig& config) : config_(config) {}
    AsrResult recognize(const int16_t* pcm, std::size_t frames, uint32_t sample_rate = 16000,
                        const std::atomic<bool>* cancel = nullptr);

private:
    DeepSeekConfig config_;
};

}  // namespace Ai
