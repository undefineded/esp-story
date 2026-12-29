#pragma once
#include <cstddef>
#include <cstdint>

namespace Ai {

enum class VoicePrompt : uint8_t {
    ChildLock = 0,
    TimeLimit,
    ForbiddenContent,
    NoKey,
};

struct PromptClip {
    const int16_t* pcm = nullptr;  // 24 kHz mono signed 16-bit
    std::size_t frames = 0;
    uint32_t sample_rate = 24000;
};

// Embedded flash PCM (voice_prompts_data.cpp generated from the source clips).
const PromptClip* promptClip(VoicePrompt id);
const char* promptName(VoicePrompt id);

}  // namespace Ai
