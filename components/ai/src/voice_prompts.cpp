#include "voice_prompts.h"

#include <algorithm>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "tts_player.h"

namespace Ai {
namespace {
constexpr const char* kTag = "prompts";
}

const char* promptName(VoicePrompt id) {
    switch (id) {
        case VoicePrompt::ChildLock: return "child_lock";
        case VoicePrompt::TimeLimit: return "time_limit";
        case VoicePrompt::ForbiddenContent: return "forbidden_content";
        case VoicePrompt::NoKey: return "no_key";
        default: return "unknown";
    }
}

bool playVoicePrompt(VoicePrompt id, unsigned volume, const std::atomic<bool>* cancel) {
    const PromptClip* clip = promptClip(id);
    if (!clip || !clip->pcm || !clip->frames) {
        ESP_LOGW(kTag, "prompt %s missing", promptName(id));
        return false;
    }
    if (clip->sample_rate != Voice::TtsPlayer::kSampleRate) {
        ESP_LOGW(kTag, "prompt %s rate %u unsupported", promptName(id),
                 static_cast<unsigned>(clip->sample_rate));
        return false;
    }
    Voice::TtsPlayer player;
    const esp_err_t opened = player.begin(volume);
    if (opened != ESP_OK) {
        ESP_LOGW(kTag, "prompt player open failed: %s", esp_err_to_name(opened));
        return false;
    }
    std::size_t offset = 0;
    while (offset < clip->frames) {
        if (cancel && cancel->load()) {
            player.stop();
            return false;
        }
        const std::size_t chunk = std::min<std::size_t>(clip->frames - offset, 4800);
        if (!player.push(clip->pcm + offset, chunk)) {
            player.stop();
            return false;
        }
        offset += chunk;
    }
    return player.finish(15000);
}

}  // namespace Ai
