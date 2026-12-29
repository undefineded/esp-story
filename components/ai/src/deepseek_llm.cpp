#include "deepseek_llm.h"

#include <cstring>
#include <map>

#include "cJSON.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "http_client.h"

namespace Ai {
namespace {
constexpr const char* kTag = "ai-llm";

// Tools exposed to the model (P3 fallback). The device executes them through
// the same LocalIntent + parental-filtered path as direct local intents.
constexpr const char* kToolsJson = R"JSON([
 {"type":"function","function":{"name":"play_local","description":"播放本地的音乐、故事或视频","parameters":{"type":"object","properties":{"query":{"type":"string","description":"用户想听或想看的名称"},"type":{"type":"string","enum":["music","story","video"],"description":"内容类型"}},"required":["query"]}}},
 {"type":"function","function":{"name":"media_control","description":"控制当前媒体播放","parameters":{"type":"object","properties":{"action":{"type":"string","enum":["pause","resume","stop","next","prev"]}},"required":["action"]}}},
 {"type":"function","function":{"name":"set_volume","description":"调高或调低音量","parameters":{"type":"object","properties":{"delta":{"type":"integer","description":"正数调大，负数调小，范围-5到5"}},"required":["delta"]}}},
 {"type":"function","function":{"name":"go_home","description":"回到主界面","parameters":{"type":"object","properties":{}}}}
])JSON";

struct ToolAccum {
    std::string id;
    std::string name;
    std::string arguments;
};

LlmResult attempt(const DeepSeekConfig& config, const std::string& body,
                  const LlmCallbacks& callbacks, const LlmOptions& options, int64_t t_start) {
    LlmResult result;
    HttpRequest request;
    request.url = joinUrl(config.base_url, "/chat/completions");
    int http_status = 0;
    (void)http_status;
    request.body = body.data();
    request.body_size = body.size();
    request.content_type = "application/json";
    request.authorization = bearer(config.api_key);
    request.accept = "text/event-stream";
    request.first_byte_ms = 10000;
    request.idle_ms = 15000;
    request.cancel = options.cancel;

    SseParser parser;
    std::map<int, ToolAccum> tools;
    bool content_started = false;
    bool got_any_event = false;
    std::string stream_error;

    HttpClient http;
    const HttpOutcome outcome = http.perform(request, [&](const char* data, std::size_t len) {
        parser.feed(data, len, [&](const std::string& payload) {
            got_any_event = true;
            cJSON* root = cJSON_Parse(payload.c_str());
            if (!root) return;
            const cJSON* usage = cJSON_GetObjectItemCaseSensitive(root, "usage");
            if (cJSON_IsObject(usage)) {
                const cJSON* prompt = cJSON_GetObjectItemCaseSensitive(usage, "prompt_tokens");
                const cJSON* completion = cJSON_GetObjectItemCaseSensitive(usage, "completion_tokens");
                const cJSON* cached = cJSON_GetObjectItemCaseSensitive(usage, "prompt_cache_hit_tokens");
                if (cJSON_IsNumber(prompt)) result.prompt_tokens = prompt->valueint;
                if (cJSON_IsNumber(completion)) result.completion_tokens = completion->valueint;
                if (cJSON_IsNumber(cached)) result.cached_tokens = cached->valueint;
                const cJSON* details = cJSON_GetObjectItemCaseSensitive(usage, "completion_tokens_details");
                if (cJSON_IsObject(details)) {
                    const cJSON* reasoning = cJSON_GetObjectItemCaseSensitive(details, "reasoning_tokens");
                    if (cJSON_IsNumber(reasoning)) result.reasoning_tokens = reasoning->valueint;
                }
            }
            const cJSON* choices = cJSON_GetObjectItemCaseSensitive(root, "choices");
            if (cJSON_IsArray(choices)) {
                const cJSON* choice = cJSON_GetArrayItem(choices, 0);
                if (choice) {
                    const cJSON* finish = cJSON_GetObjectItemCaseSensitive(choice, "finish_reason");
                    if (cJSON_IsString(finish) && finish->valuestring && finish->valuestring[0]) {
                        result.finish_reason = finish->valuestring;
                    }
                    const cJSON* delta = cJSON_GetObjectItemCaseSensitive(choice, "delta");
                    if (cJSON_IsObject(delta)) {
                        const cJSON* content = cJSON_GetObjectItemCaseSensitive(delta, "content");
                        if (cJSON_IsString(content) && content->valuestring && content->valuestring[0]) {
                            if (!content_started) {
                                content_started = true;
                                result.first_content_ms = static_cast<uint32_t>(
                                    (esp_timer_get_time() - t_start) / 1000);
                            }
                            result.content += content->valuestring;
                            if (callbacks.on_content) {
                                callbacks.on_content(callbacks.ctx, std::string(content->valuestring));
                            }
                        }
                        const cJSON* calls = cJSON_GetObjectItemCaseSensitive(delta, "tool_calls");
                        if (cJSON_IsArray(calls)) {
                            const int count = cJSON_GetArraySize(calls);
                            for (int i = 0; i < count; ++i) {
                                const cJSON* call = cJSON_GetArrayItem(calls, i);
                                if (!cJSON_IsObject(call)) continue;
                                const cJSON* index = cJSON_GetObjectItemCaseSensitive(call, "index");
                                const int slot = cJSON_IsNumber(index) ? index->valueint : i;
                                auto& acc = tools[slot];
                                const cJSON* id = cJSON_GetObjectItemCaseSensitive(call, "id");
                                if (cJSON_IsString(id) && id->valuestring) acc.id = id->valuestring;
                                const cJSON* fn = cJSON_GetObjectItemCaseSensitive(call, "function");
                                if (cJSON_IsObject(fn)) {
                                    const cJSON* name = cJSON_GetObjectItemCaseSensitive(fn, "name");
                                    const cJSON* args = cJSON_GetObjectItemCaseSensitive(fn, "arguments");
                                    if (cJSON_IsString(name) && name->valuestring) acc.name += name->valuestring;
                                    if (cJSON_IsString(args) && args->valuestring) acc.arguments += args->valuestring;
                                }
                            }
                        }
                    }
                }
            }
            cJSON_Delete(root);
        });
        return !parser.done();
    });
    result.status = outcome.status;
    result.http_status = outcome.http_status;
    result.total_ms = outcome.total_ms;
    result.error_code = outcome.error_code;
    result.error_message = outcome.error_message;
    if (result.status == Status::Ok && got_any_event) {
        for (auto& [slot, acc] : tools) {
            if (acc.name.empty()) continue;
            ToolCall call;
            call.id = acc.id.empty() ? ("call_" + std::to_string(slot)) : acc.id;
            call.name = acc.name;
            call.arguments = acc.arguments.empty() ? "{}" : acc.arguments;
            result.tool_calls.push_back(call);
        }
    }
    if (result.status == Status::Ok && !parser.done() && !got_any_event &&
        result.finish_reason.empty()) {
        // Stream closed without any SSE data: treat as truncated protocol error.
        result.status = Status::Truncated;
    }
    return result;
}
}  // namespace

LlmResult DeepSeekLlm::chat(const std::vector<ChatMessage>& messages,
                            const LlmCallbacks& callbacks, const LlmOptions& options) {
    LlmResult result;
    if (config_.api_key.empty()) {
        result.status = Status::NoKey;
        return result;
    }
    cJSON* root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "model", config_.model.c_str());
    cJSON* array = cJSON_AddArrayToObject(root, "messages");
    for (const auto& message : messages) {
        cJSON* item = cJSON_CreateObject();
        cJSON_AddStringToObject(item, "role", message.role.c_str());
        if (!message.tool_calls_json.empty()) {
            cJSON* calls = cJSON_Parse(message.tool_calls_json.c_str());
            if (calls) cJSON_AddItemToObject(item, "tool_calls", calls);
        }
        if (message.role == "tool") {
            cJSON_AddStringToObject(item, "tool_call_id", message.tool_call_id.c_str());
        }
        cJSON_AddStringToObject(item, "content", message.content.c_str());
        cJSON_AddItemToArray(array, item);
    }
    cJSON_AddBoolToObject(root, "stream", true);
    cJSON_AddNumberToObject(root, "max_tokens", options.max_tokens);
    // Explicitly disable thinking: the API enables it by default and the device
    // needs short first-token latency (see docs/voice-api-notes.md §3.2).
    cJSON* thinking = cJSON_AddObjectToObject(root, "thinking");
    cJSON_AddStringToObject(thinking, "type", "disabled");
    if (options.safety_check) {
        cJSON* safety = cJSON_AddObjectToObject(root, "safety_check");
        cJSON_AddStringToObject(safety, "level", "low");
    }
    if (options.tools) {
        cJSON* tools = cJSON_Parse(kToolsJson);
        if (tools) cJSON_AddItemToObject(root, "tools", tools);
        cJSON_AddStringToObject(root, "tool_choice", "auto");
    }
    char* printed = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!printed) {
        result.status = Status::NoMemory;
        return result;
    }
    std::string body(printed);
    cJSON_free(printed);
    const int64_t t_start = esp_timer_get_time();

    for (int attempt_no = 0; attempt_no < 2; ++attempt_no) {
        if (options.cancel && options.cancel->load()) {
            result.status = Status::Aborted;
            break;
        }
        result = attempt(config_, body, callbacks, options, t_start);
        if (result.status == Status::Ok) break;
        if (attempt_no == 0 && result.content.empty() && result.tool_calls.empty() &&
            statusRetryable(result.status) && !(options.cancel && options.cancel->load())) {
            ESP_LOGW(kTag, "retrying after %s", statusName(result.status));
            vTaskDelay(pdMS_TO_TICKS(700));
            continue;
        }
        break;
    }
    return result;
}

}  // namespace Ai
