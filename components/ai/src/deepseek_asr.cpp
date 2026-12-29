#include "deepseek_asr.h"

#include <cstring>
#include <string>

#include "cJSON.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_random.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "http_client.h"

namespace Ai {
namespace {
constexpr const char* kTag = "ai-asr";
constexpr uint32_t kMaxFrames = 120u * 16000u;  // API limit is 120 s

void put16(uint8_t* out, uint16_t value) {
    out[0] = static_cast<uint8_t>(value & 0xFF);
    out[1] = static_cast<uint8_t>((value >> 8) & 0xFF);
}
void put32(uint8_t* out, uint32_t value) {
    out[0] = static_cast<uint8_t>(value & 0xFF);
    out[1] = static_cast<uint8_t>((value >> 8) & 0xFF);
    out[2] = static_cast<uint8_t>((value >> 16) & 0xFF);
    out[3] = static_cast<uint8_t>((value >> 24) & 0xFF);
}

void writeWavHeader(uint8_t* header, uint32_t sample_rate, uint32_t data_bytes) {
    std::memcpy(header, "RIFF", 4);
    put32(header + 4, 36 + data_bytes);
    std::memcpy(header + 8, "WAVEfmt ", 8);
    put32(header + 16, 16);
    put16(header + 20, 1);
    put16(header + 22, 1);
    put32(header + 24, sample_rate);
    put32(header + 28, sample_rate * 2);
    put16(header + 32, 2);
    put16(header + 34, 16);
    std::memcpy(header + 36, "data", 4);
    put32(header + 40, data_bytes);
}

AsrResult attempt(const DeepSeekConfig& config, const char* body, std::size_t body_size,
                  const char* content_type, const std::atomic<bool>* cancel) {
    AsrResult result;
    HttpRequest request;
    request.url = joinUrl(config.base_url, "/v1/tools/asr");
    request.body = body;
    request.body_size = body_size;
    request.content_type = content_type;
    request.authorization = bearer(config.api_key);
    request.accept = "application/json";
    request.first_byte_ms = 20000;
    request.idle_ms = 20000;
    request.cancel = cancel;
    std::string response;
    response.reserve(2048);
    HttpClient http;
    const HttpOutcome outcome = http.perform(request, [&](const char* data, std::size_t len) {
        if (response.size() + len > 16384) return false;
        response.append(data, len);
        return true;
    });
    result.status = outcome.status;
    result.http_status = outcome.http_status;
    result.total_ms = outcome.total_ms;
    result.error_code = outcome.error_code;
    result.error_message = outcome.error_message;
    if (outcome.status != Status::Ok) return result;
    cJSON* root = cJSON_Parse(response.c_str());
    if (!root) {
        result.status = Status::Protocol;
        return result;
    }
    const cJSON* text = cJSON_GetObjectItemCaseSensitive(root, "text");
    const cJSON* duration = cJSON_GetObjectItemCaseSensitive(root, "duration_ms");
    const cJSON* request_id = cJSON_GetObjectItemCaseSensitive(root, "request_id");
    if (cJSON_IsString(text) && text->valuestring) result.text = text->valuestring;
    if (cJSON_IsNumber(duration)) result.duration_ms = static_cast<uint32_t>(duration->valuedouble);
    if (cJSON_IsString(request_id) && request_id->valuestring) result.request_id = request_id->valuestring;
    cJSON_Delete(root);
    if (!cJSON_IsString(text)) {
        result.status = Status::Protocol;
    }
    return result;
}
}  // namespace

AsrResult DeepSeekAsr::recognize(const int16_t* pcm, std::size_t frames, uint32_t sample_rate,
                                 const std::atomic<bool>* cancel) {
    AsrResult result;
    if (config_.api_key.empty()) {
        result.status = Status::NoKey;
        return result;
    }
    if (!pcm || !frames || frames > kMaxFrames) {
        result.status = Status::BadRequest;
        return result;
    }
    const std::size_t pcm_bytes = frames * sizeof(int16_t);
    const std::string boundary = "----storybox" + std::to_string(static_cast<unsigned long>(esp_random()));
    const std::string head =
        "--" + boundary + "\r\nContent-Disposition: form-data; name=\"file\"; filename=\"speech.wav\"\r\n"
        "Content-Type: audio/wav\r\n\r\n";
    const std::string tail = "\r\n--" + boundary + "--\r\n";
    const std::size_t wav_bytes = 44 + pcm_bytes;
    const std::size_t body_size = head.size() + wav_bytes + tail.size();
    // Large upload (<= ~480 KiB) lives in PSRAM; the std::string body is never copied.
    uint8_t* body = static_cast<uint8_t*>(
        heap_caps_malloc(body_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!body) {
        result.status = Status::NoMemory;
        return result;
    }
    std::memcpy(body, head.data(), head.size());
    uint8_t* wav = body + head.size();
    writeWavHeader(wav, sample_rate, static_cast<uint32_t>(pcm_bytes));
    std::memcpy(wav + 44, pcm, pcm_bytes);
    std::memcpy(wav + wav_bytes, tail.data(), tail.size());
    const std::string content_type = "multipart/form-data; boundary=" + boundary;

    for (int attempt_no = 0; attempt_no < 2; ++attempt_no) {
        if (cancel && cancel->load()) {
            result.status = Status::Aborted;
            break;
        }
        result = attempt(config_, reinterpret_cast<const char*>(body), body_size,
                         content_type.c_str(), cancel);
        if (result.status == Status::Ok) break;
        if (attempt_no == 0 && statusRetryable(result.status) &&
            !(cancel && cancel->load())) {
            ESP_LOGW(kTag, "retrying after %s", statusName(result.status));
            vTaskDelay(pdMS_TO_TICKS(700));
            continue;
        }
        break;
    }
    heap_caps_free(body);
    return result;
}

}  // namespace Ai
