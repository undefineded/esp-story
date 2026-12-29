#include "deepseek_tts.h"

#include <vector>

#include "cJSON.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "http_client.h"
#include "sentence_split.h"

namespace Ai {
namespace {
constexpr const char* kTag = "ai-tts";

TtsResult attempt(const DeepSeekConfig& config, const char* body, std::size_t body_size,
                  TtsSink sink, void* context, const std::atomic<bool>* cancel) {
    TtsResult result;
    HttpRequest request;
    request.url = joinUrl(config.base_url, "/v1/tools/tts");
    request.body = body;
    request.body_size = body_size;
    request.content_type = "application/json";
    request.authorization = bearer(config.api_key);
    request.accept = "audio/pcm";
    request.first_byte_ms = 5000;
    request.idle_ms = 10000;
    request.cancel = cancel;
    request.expect_exact_length = true;

    uint8_t pending = 0;
    bool has_pending = false;
    std::vector<int16_t> samples;
    samples.reserve(1024);
    bool sink_rejected = false;

    HttpClient http;
    const HttpOutcome outcome = http.perform(request, [&](const char* data, std::size_t len) {
        if (sink_rejected) return false;
        samples.clear();
        std::size_t at = 0;
        if (has_pending && len) {
            const uint16_t lo = pending;
            const uint16_t hi = static_cast<unsigned char>(data[0]);
            samples.push_back(static_cast<int16_t>(lo | (hi << 8)));
            has_pending = false;
            at = 1;
        }
        for (; at + 1 < len; at += 2) {
            const uint16_t value = static_cast<unsigned char>(data[at]) |
                                   (static_cast<uint16_t>(static_cast<unsigned char>(data[at + 1])) << 8);
            samples.push_back(static_cast<int16_t>(value));
        }
        if (at < len) {
            pending = static_cast<uint8_t>(data[at]);
            has_pending = true;
        }
        if (!samples.empty()) {
            result.frames += samples.size();
            if (sink && !sink(context, samples.data(), samples.size())) {
                sink_rejected = true;
                return false;
            }
        }
        return true;
    });
    result.status = outcome.status;
    result.http_status = outcome.http_status;
    result.first_byte_ms = outcome.first_byte_ms;
    result.total_ms = outcome.total_ms;
    result.error_code = outcome.error_code;
    result.error_message = outcome.error_message;
    if (sink_rejected) {
        result.status = Status::Aborted;
    } else if (has_pending) {
        // Odd trailing byte: corrupt/truncated PCM.
        result.status = Status::Truncated;
    }
    return result;
}
}  // namespace

TtsResult DeepSeekTts::synth(const std::string& text, TtsSink sink, void* context,
                             const std::atomic<bool>* cancel) {
    TtsResult result;
    if (config_.api_key.empty()) {
        result.status = Status::NoKey;
        return result;
    }
    if (text.empty()) {
        result.status = Status::BadRequest;
        return result;
    }
    // Guard the documented limits before spending a request.
    std::size_t billed = 0;
    for (unsigned char c : text) {
        if (c == 0xE4 || (c >= 0xE5 && c <= 0xE9)) {
            // Rough CJK weight (2 chars); exact count is not required here.
        }
    }
    billed = utf8Codepoints(text);
    if (billed > 4000) {
        result.status = Status::BadRequest;
        return result;
    }
    cJSON* root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "text", text.c_str());
    cJSON_AddStringToObject(root, "voice_id", config_.voice.empty() ? "stella" : config_.voice.c_str());
    cJSON_AddStringToObject(root, "format", "pcm");
    cJSON_AddBoolToObject(root, "filter_markdown", true);
    char* printed = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!printed) {
        result.status = Status::NoMemory;
        return result;
    }
    const std::string body(printed);
    cJSON_free(printed);
    if (body.size() > 64 * 1024) {
        result.status = Status::BadRequest;
        return result;
    }

    for (int attempt_no = 0; attempt_no < 2; ++attempt_no) {
        if (cancel && cancel->load()) {
            result.status = Status::Aborted;
            break;
        }
        result = attempt(config_, body.data(), body.size(), sink, context, cancel);
        if (result.status == Status::Ok) break;
        if (attempt_no == 0 && result.frames == 0 && statusRetryable(result.status) &&
            !(cancel && cancel->load())) {
            ESP_LOGW(kTag, "retrying after %s", statusName(result.status));
            vTaskDelay(pdMS_TO_TICKS(500));
            continue;
        }
        break;
    }
    return result;
}

}  // namespace Ai
