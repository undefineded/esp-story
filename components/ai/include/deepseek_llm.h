#pragma once
#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

#include "ai_status.h"
#include "deepseek_types.h"
#include "sse_parser.h"

namespace Ai {

struct ChatMessage {
    std::string role;       // system | user | assistant | tool
    std::string content;
    std::string tool_call_id;    // role == tool
    std::string tool_calls_json; // role == assistant with tool_calls (JSON array text)
};

struct ToolCall {
    std::string id;
    std::string name;
    std::string arguments;  // JSON object text
};

struct LlmCallbacks {
    void (*on_content)(void* ctx, const std::string& delta) = nullptr;
    void* ctx = nullptr;
};

struct LlmOptions {
    int max_tokens = 200;
    bool tools = false;         // P3 tool-calling fallback
    bool safety_check = true;   // send safety_check:{level:"low"}
    const std::atomic<bool>* cancel = nullptr;
};

struct LlmResult {
    Status status = Status::Internal;
    int http_status = 0;
    std::string content;
    std::string finish_reason;
    std::vector<ToolCall> tool_calls;
    int prompt_tokens = 0;
    int completion_tokens = 0;
    int cached_tokens = 0;
    int reasoning_tokens = 0;
    uint32_t first_content_ms = 0;
    uint32_t total_ms = 0;
    std::string error_code;
    std::string error_message;
};

// POST /chat/completions with stream:true and thinking:{type:"disabled"}.
// Parses SSE incrementally; ignores delta.reasoning_content; accumulates
// tool_calls when requested. One retry when nothing has been streamed yet.
class DeepSeekLlm {
public:
    explicit DeepSeekLlm(const DeepSeekConfig& config) : config_(config) {}
    LlmResult chat(const std::vector<ChatMessage>& messages, const LlmCallbacks& callbacks,
                   const LlmOptions& options = {});

private:
    DeepSeekConfig config_;
};

}  // namespace Ai
