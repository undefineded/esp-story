#pragma once
#include <cstddef>
#include <cstdint>
#include <string>

#include "ai_status.h"

namespace Ai {

struct TtsResult {
    Status status = Status::Internal;
    int http_status = 0;
    std::size_t frames = 0;  // 16-bit mono frames streamed
    uint32_t first_byte_ms = 0;
    uint32_t total_ms = 0;
    std::string error_code;
    std::string error_message;
};

// Receives decoded 24 kHz mono 16-bit PCM. Returning false aborts the request.
using TtsSink = bool (*)(void* context, const int16_t* pcm, std::size_t frames);

// Abstract TTS backend so switching provider/model later only adds an
// implementation and an AiConfig selector.
class TtsBackend {
public:
    virtual ~TtsBackend() = default;
    virtual const char* name() const = 0;
    virtual uint32_t sampleRate() const = 0;
    virtual TtsResult synth(const std::string& text, TtsSink sink, void* context,
                            const std::atomic<bool>* cancel = nullptr) = 0;
};

}  // namespace Ai
