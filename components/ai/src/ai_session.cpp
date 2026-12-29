#include "ai_session.h"

#include <algorithm>
#include <chrono>
#include <cstring>

#include "cJSON.h"
#include "deepseek_asr.h"
#include "deepseek_llm.h"
#include "deepseek_tts.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "mic_input.h"
#include "prompt.h"
#include "tts_player.h"
#include "voice_prompts.h"

namespace Ai {
namespace {
constexpr const char* kTag = "ai-session";
constexpr uint32_t kWorkerStack = 16384;
constexpr uint32_t kTtsTaskStack = 8192;
constexpr std::size_t kMaxHistoryTurns = 6;
constexpr std::size_t kMaxHistoryChars = 4000;
constexpr int64_t kHistoryIdleUs = 10LL * 60 * 1000000;

void copyUtf8(char* dst, std::size_t capacity, const std::string& src) {
    if (!dst || !capacity) return;
    const std::string truncated = utf8Truncate(src, capacity - 1);
    std::memcpy(dst, truncated.data(), truncated.size());
    dst[truncated.size()] = '\0';
}

std::string toolCallsJson(const std::vector<ToolCall>& calls) {
    cJSON* array = cJSON_CreateArray();
    for (const auto& call : calls) {
        cJSON* item = cJSON_CreateObject();
        cJSON_AddStringToObject(item, "id", call.id.c_str());
        cJSON_AddStringToObject(item, "type", "function");
        cJSON* fn = cJSON_AddObjectToObject(item, "function");
        cJSON_AddStringToObject(fn, "name", call.name.c_str());
        cJSON_AddStringToObject(fn, "arguments", call.arguments.c_str());
        cJSON_AddItemToArray(array, item);
    }
    char* printed = cJSON_PrintUnformatted(array);
    cJSON_Delete(array);
    if (!printed) return "[]";
    std::string out(printed);
    cJSON_free(printed);
    return out;
}
}  // namespace

AiSession::AiSession() = default;
AiSession::~AiSession() {
    shutdown_.store(true);
    cancel_.store(true);
    {
        std::lock_guard<std::mutex> lock(tts_mutex_);
        tts_stop_ = true;
        tts_cv_.notify_all();
    }
    if (queue_) {
        Command cmd{};
        cmd.type = CommandType::Start;
        xQueueSend(static_cast<QueueHandle_t>(queue_), &cmd, pdMS_TO_TICKS(10));
    }
}

bool AiSession::begin(SessionHooks hooks) {
    if (started_) return false;
    hooks_ = hooks;
    pcm_buffer_ = static_cast<int16_t*>(
        heap_caps_malloc(kMaxCaptureFrames * sizeof(int16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!pcm_buffer_) {
        ESP_LOGE(kTag, "no PSRAM for capture buffer (%u B)",
                 static_cast<unsigned>(kMaxCaptureFrames * sizeof(int16_t)));
        return false;
    }
    player_ = new Voice::TtsPlayer();
    auto queue = xQueueCreate(6, sizeof(Command));
    if (!queue) return false;
    queue_ = queue;
    if (xTaskCreateWithCaps(workerEntry, "voice", kWorkerStack, this, 4, &worker_,
                            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        ESP_LOGE(kTag, "cannot create worker task");
        return false;
    }
    if (xTaskCreateWithCaps(ttsTaskEntry, "voice-tts", kTtsTaskStack, this, 3, &tts_task_,
                            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        ESP_LOGE(kTag, "cannot create tts task");
        return false;
    }
    started_ = true;
    return true;
}

bool AiSession::start() {
    if (!started_ || active_.load()) return false;
    Command cmd{};
    cmd.type = CommandType::Start;
    return xQueueSend(static_cast<QueueHandle_t>(queue_), &cmd, 0) == pdTRUE;
}

void AiSession::cancel() {
    cancel_.store(true);
    if (player_) player_->stop();
    {
        std::lock_guard<std::mutex> lock(tts_mutex_);
        tts_cv_.notify_all();
    }
}

bool AiSession::playPrompt(VoicePrompt id) {
    if (!started_) return false;
    Command cmd{};
    cmd.type = CommandType::Prompt;
    cmd.prompt = id;
    return xQueueSend(static_cast<QueueHandle_t>(queue_), &cmd, 0) == pdTRUE;
}

SessionSnapshot AiSession::snapshot() {
    std::lock_guard<std::mutex> lock(snapshot_mutex_);
    return snapshot_;
}

bool AiSession::takeOutcome(SessionOutcome* out) {
    std::lock_guard<std::mutex> lock(outcome_mutex_);
    if (!has_outcome_) return false;
    if (out) *out = pending_outcome_;
    has_outcome_ = false;
    return true;
}

void AiSession::resetHistory() {
    std::lock_guard<std::mutex> lock(history_mutex_);
    history_.clear();
    history_chars_ = 0;
}

uint8_t AiSession::gate() const {
    return hooks_.gate_reason ? hooks_.gate_reason(hooks_.ctx) : 0;
}

int AiSession::volume() const {
    int v = hooks_.volume ? hooks_.volume(hooks_.ctx) : 4;
    return std::max(0, std::min(21, v));
}

DeepSeekConfig AiSession::config() {
    DeepSeekConfig cfg;
    if (hooks_.get_config) hooks_.get_config(hooks_.ctx, &cfg);
    return cfg;
}

void AiSession::setSnapshot(SessionState state, const char* status) {
    std::lock_guard<std::mutex> lock(snapshot_mutex_);
    snapshot_.state = state;
    snapshot_.active = active_.load();
    snapshot_.prompt = prompt_active_.load();
    snapshot_.status_code = Status::Ok;
    copyUtf8(snapshot_.status, sizeof(snapshot_.status), status ? status : "");
}

void AiSession::setUserText(const std::string& text) {
    std::lock_guard<std::mutex> lock(snapshot_mutex_);
    copyUtf8(snapshot_.user_text, sizeof(snapshot_.user_text), text);
}

void AiSession::setReplyAppend(const std::string& delta) {
    std::lock_guard<std::mutex> lock(snapshot_mutex_);
    std::string combined = snapshot_.reply;
    combined += delta;
    copyUtf8(snapshot_.reply, sizeof(snapshot_.reply), combined);
}

void AiSession::pushOutcome(SessionOutcome outcome) {
    std::lock_guard<std::mutex> lock(outcome_mutex_);
    pending_outcome_ = std::move(outcome);
    has_outcome_ = true;
}

void AiSession::finishSession(Status status, bool failed, const char* detail) {
    active_.store(false);
    {
        std::lock_guard<std::mutex> lock(snapshot_mutex_);
        snapshot_.active = false;
        snapshot_.state = failed ? SessionState::Error : SessionState::Idle;
        snapshot_.status_code = status;
        if (failed) {
            copyUtf8(snapshot_.status, sizeof(snapshot_.status),
                     (detail && detail[0]) ? detail : statusUserText(status));
        } else {
            snapshot_.status[0] = '\0';
        }
    }
    SessionOutcome out;
    out.generation = generation_;
    out.finished = true;
    out.failed = failed;
    out.status = status;
    pushOutcome(out);
}

void AiSession::workerEntry(void* arg) {
    static_cast<AiSession*>(arg)->workerLoop();
    vTaskDelete(nullptr);
}

void AiSession::ttsTaskEntry(void* arg) {
    static_cast<AiSession*>(arg)->ttsTaskLoop();
    vTaskDelete(nullptr);
}

void AiSession::workerLoop() {
    for (;;) {
        Command cmd{};
        if (xQueueReceive(static_cast<QueueHandle_t>(queue_), &cmd, portMAX_DELAY) != pdTRUE) continue;
        if (shutdown_.load()) break;
        if (cmd.type == CommandType::Prompt) {
            runPrompt(cmd.prompt);
        } else {
            runSession();
        }
    }
}

void AiSession::runPrompt(VoicePrompt id) {
    cancel_.store(false);
    active_.store(true);
    prompt_active_.store(true);
    {
        std::lock_guard<std::mutex> lock(snapshot_mutex_);
        snapshot_.state = SessionState::Prompt;
        snapshot_.active = true;
        snapshot_.prompt = true;
        snapshot_.status[0] = '\0';
        snapshot_.user_text[0] = '\0';
        snapshot_.reply[0] = '\0';
    }
    Voice::TtsPlayer player;
    const PromptClip* clip = promptClip(id);
    if (clip && clip->pcm && clip->frames && clip->sample_rate == Voice::TtsPlayer::kSampleRate) {
        if (player.begin(static_cast<unsigned>(volume())) == ESP_OK) {
            std::size_t offset = 0;
            while (offset < clip->frames && !cancel_.load()) {
                const std::size_t chunk = std::min<std::size_t>(clip->frames - offset, 4800);
                if (!player.push(clip->pcm + offset, chunk)) break;
                offset += chunk;
            }
            if (cancel_.load()) player.stop();
            else player.finish(15000);
        } else {
            ESP_LOGW(kTag, "prompt %s: TX unavailable", promptName(id));
        }
    } else {
        ESP_LOGW(kTag, "prompt %s missing", promptName(id));
    }
    prompt_active_.store(false);
    active_.store(false);
    {
        std::lock_guard<std::mutex> lock(snapshot_mutex_);
        snapshot_.state = SessionState::Idle;
        snapshot_.active = false;
        snapshot_.prompt = false;
        snapshot_.status[0] = '\0';
    }
}

void AiSession::runSession() {
    ++generation_;
    cancel_.store(false);
    stop_capture_.store(false);
    active_.store(true);
    pruneHistoryIfIdle();
    {
        std::lock_guard<std::mutex> lock(snapshot_mutex_);
        snapshot_ = SessionSnapshot{};
        snapshot_.active = true;
        snapshot_.state = SessionState::Listening;
        copyUtf8(snapshot_.status, sizeof(snapshot_.status), "我在听…");
    }
    if (gate() != 0) {
        finishSession(Status::Aborted, false, "");
        return;
    }

    // ---- 1) record with VAD ------------------------------------------------
    Voice::MicInput mic;
    Voice::RecordRequest request;
    request.buffer = pcm_buffer_;
    request.capacity_frames = kMaxCaptureFrames;
    request.cancel = &cancel_;
    request.stop = &stop_capture_;
    const Voice::RecordResult recorded = mic.record(request);
    if (cancel_.load() || recorded.canceled) {
        finishSession(Status::Aborted, false, "");
        return;
    }
    if (!recorded.ok || recorded.no_speech) {
        finishSession(Status::BadRequest, true, "没听清，请再说一次");
        return;
    }
    if (gate() != 0) {
        finishSession(Status::Aborted, false, "");
        return;
    }

    // ---- 2) ASR ------------------------------------------------------------
    setSnapshot(SessionState::Recognizing, "正在识别…");
    const DeepSeekConfig cfg = config();
    if (cfg.api_key.empty()) {
        finishSession(Status::NoKey, true, statusUserText(Status::NoKey));
        return;
    }
    DeepSeekAsr asr(cfg);
    const AsrResult heard = asr.recognize(pcm_buffer_, recorded.frames, 16000, &cancel_);
    if (cancel_.load()) {
        finishSession(Status::Aborted, false, "");
        return;
    }
    if (heard.status != Status::Ok) {
        finishSession(heard.status, true, statusUserText(heard.status));
        return;
    }
    setUserText(heard.text);
    if (heard.text.empty()) {
        finishSession(Status::BadRequest, true, "没听清，请再说一次");
        return;
    }
    ESP_LOGI(kTag, "heard: %s", heard.text.c_str());

    // ---- 3) local intent (direct playback / control, no LLM/TTS) ----------
    const CatalogView* view = hooks_.catalog_view ? hooks_.catalog_view(hooks_.ctx) : nullptr;
    if (view) {
        Intent intent = parseIntent(heard.text, *view);
        if (intent.type == IntentType::None && hooks_.resolve_followup) {
            Intent follow;
            if (hooks_.resolve_followup(hooks_.ctx, heard.text, &follow)) intent = follow;
        }
        if (intent.type != IntentType::None) {
            SessionOutcome out;
            out.generation = generation_;
            out.finished = true;
            out.status = Status::Ok;
            out.local_intent = true;
            out.intent = intent;
            active_.store(false);
            {
                std::lock_guard<std::mutex> lock(snapshot_mutex_);
                snapshot_.active = false;
                snapshot_.state = SessionState::LocalIntent;
                copyUtf8(snapshot_.status, sizeof(snapshot_.status),
                         intent.type == IntentType::Blocked ? "这个不能听哦" :
                         intent.ambiguous ? "找到了几个，请选择" : "");
            }
            pushOutcome(out);
            last_activity_us_ = esp_timer_get_time();
            return;
        }
    }

    // ---- 4) LLM SSE -> sentence -> TTS ------------------------------------
    runConversation(cfg, heard.text);
}

void AiSession::onLlmContent(void* ctx, const std::string& delta) {
    auto* self = static_cast<AiSession*>(ctx);
    {
        std::lock_guard<std::mutex> lock(self->snapshot_mutex_);
        if (self->snapshot_.state == SessionState::Thinking) {
            self->snapshot_.state = SessionState::Speaking;
            copyUtf8(self->snapshot_.status, sizeof(self->snapshot_.status), "我在回答…");
        }
    }
    self->setReplyAppend(delta);
    std::vector<std::string> sentences;
    self->splitter_.feed(delta, sentences);
    for (const auto& sentence : sentences) {
        if (!self->enqueueSentence(sentence)) break;
    }
}

std::string AiSession::executeTool(const ToolCall& call) {
    if (!hooks_.execute_tool) return "error: tool execution unavailable";
    ESP_LOGI(kTag, "tool call %s(%s)", call.name.c_str(), call.arguments.c_str());
    return hooks_.execute_tool(hooks_.ctx, call);
}

void AiSession::runConversation(const DeepSeekConfig& cfg, const std::string& user_text) {
    setSnapshot(SessionState::Thinking, "我想一想…");
    splitter_.reset();
    ttsSessionBegin();

    std::vector<ChatMessage> messages;
    messages.push_back(ChatMessage{"system", systemPrompt(true), "", ""});
    {
        std::lock_guard<std::mutex> lock(history_mutex_);
        for (const auto& turn : history_) {
            messages.push_back(ChatMessage{"user", turn.user, "", ""});
            messages.push_back(ChatMessage{"assistant", turn.assistant, "", ""});
        }
    }
    messages.push_back(ChatMessage{"user", user_text, "", ""});

    const bool tools_enabled = hooks_.tools_enabled ? hooks_.tools_enabled(hooks_.ctx) : true;
    Status final_status = Status::Ok;
    std::string detail;
    std::string full_answer;
    for (int round = 0; round < 3 && !cancel_.load(); ++round) {
        LlmCallbacks cb;
        cb.ctx = this;
        cb.on_content = onLlmContent;
        LlmOptions opt;
        opt.max_tokens = 200;
        opt.tools = tools_enabled;
        opt.safety_check = true;
        opt.cancel = &cancel_;
        DeepSeekLlm llm(cfg);
        const LlmResult reply = llm.chat(messages, cb, opt);
        if (cancel_.load()) {
            final_status = Status::Aborted;
            break;
        }
        if (reply.status != Status::Ok) {
            final_status = reply.status;
            detail = statusUserText(reply.status);
            break;
        }
        if (!reply.content.empty()) full_answer += reply.content;
        if (!reply.tool_calls.empty() && tools_enabled && round < 2) {
            messages.push_back(ChatMessage{"assistant", reply.content, "", toolCallsJson(reply.tool_calls)});
            for (const auto& call : reply.tool_calls) {
                const std::string result = executeTool(call);
                messages.push_back(ChatMessage{"tool", result, call.id, ""});
            }
            continue;
        }
        if (reply.finish_reason == "content_filter" && reply.content.empty()) {
            final_status = Status::BadRequest;
            detail = "这个不能聊哦，换个话题吧";
        }
        break;
    }
    if (!cancel_.load() && final_status == Status::Ok) {
        std::vector<std::string> remaining;
        splitter_.flush(remaining);
        for (const auto& sentence : remaining) {
            if (!enqueueSentence(sentence)) break;
        }
    }
    ttsSessionEnd(!cancel_.load() && final_status == Status::Ok);
    if (cancel_.load()) final_status = Status::Aborted;
    if (final_status == Status::Ok && tts_error_ != Status::Ok) final_status = tts_error_;
    if (final_status == Status::Ok && !cancel_.load() && !full_answer.empty()) {
        appendHistory(user_text, full_answer);
    }
    last_activity_us_ = esp_timer_get_time();
    if (final_status == Status::Ok) finishSession(Status::Ok, false, "");
    else if (final_status == Status::Aborted) finishSession(Status::Aborted, false, "");
    else finishSession(final_status, true, detail.empty() ? statusUserText(final_status) : detail.c_str());
}

bool AiSession::enqueueSentence(const std::string& sentence) {
    if (sentence.empty()) return true;
    std::unique_lock<std::mutex> lock(tts_mutex_);
    while (!cancel_.load() && sentence_queue_.size() >= 3) {
        tts_cv_.wait_for(lock, std::chrono::milliseconds(20));
    }
    if (cancel_.load()) return false;
    sentence_queue_.push_back(sentence);
    tts_cv_.notify_all();
    return true;
}

void AiSession::ttsSessionBegin() {
    std::lock_guard<std::mutex> lock(tts_mutex_);
    sentence_queue_.clear();
    tts_run_ = true;
    tts_end_ = false;
    tts_done_ = false;
    tts_stop_ = false;
    tts_error_ = Status::Ok;
    tts_cv_.notify_all();
}

void AiSession::ttsSessionEnd(bool ok_to_drain) {
    {
        std::lock_guard<std::mutex> lock(tts_mutex_);
        tts_end_ = true;
        if (!ok_to_drain) {
            tts_stop_ = true;
            sentence_queue_.clear();
        }
        tts_cv_.notify_all();
    }
    {
        std::unique_lock<std::mutex> lock(tts_mutex_);
        tts_cv_.wait_for(lock, std::chrono::milliseconds(15000), [this] { return tts_done_; });
    }
    if (player_) player_->stop();
}

void AiSession::ttsTaskLoop() {
    for (;;) {
        {
            std::unique_lock<std::mutex> lock(tts_mutex_);
            tts_cv_.wait(lock, [this] { return shutdown_.load() || tts_run_; });
            if (shutdown_.load()) return;
        }
        bool clean_finish = true;
        for (;;) {
            std::string sentence;
            {
                std::unique_lock<std::mutex> lock(tts_mutex_);
                tts_cv_.wait(lock, [this] {
                    return shutdown_.load() || cancel_.load() || tts_stop_ ||
                           !sentence_queue_.empty() || tts_end_;
                });
                if (shutdown_.load() || cancel_.load() || tts_stop_) {
                    sentence_queue_.clear();
                    clean_finish = false;
                    break;
                }
                if (sentence_queue_.empty()) break;  // tts_end_ reached and drained
                sentence = sentence_queue_.front();
                sentence_queue_.pop_front();
                tts_cv_.notify_all();
            }
            if (!player_) continue;
            if (!player_->active()) {
                const esp_err_t opened = player_->begin(static_cast<unsigned>(volume()));
                if (opened != ESP_OK) {
                    tts_error_ = Status::Internal;
                    ESP_LOGW(kTag, "TTS player open failed: %s", esp_err_to_name(opened));
                    clean_finish = false;
                    std::lock_guard<std::mutex> lock(tts_mutex_);
                    tts_stop_ = true;
                    tts_cv_.notify_all();
                    break;
                }
            }
            DeepSeekTts tts(config());
            const TtsResult result = tts.synth(sentence, ttsSink, this, &cancel_);
            if (result.status != Status::Ok) {
                if (result.status != Status::Aborted) {
                    tts_error_ = result.status;
                    ESP_LOGW(kTag, "TTS failed: %s", statusName(result.status));
                }
                clean_finish = false;
                std::lock_guard<std::mutex> lock(tts_mutex_);
                if (result.status != Status::Aborted || !cancel_.load()) {
                    tts_stop_ = true;
                    sentence_queue_.clear();
                }
                tts_cv_.notify_all();
                break;
            }
        }
        if (clean_finish && player_ && player_->active()) {
            player_->finish(15000);
        }
        if (player_ && player_->active()) player_->stop();
        {
            std::lock_guard<std::mutex> lock(tts_mutex_);
            tts_run_ = false;
            tts_done_ = true;
            tts_stop_ = false;
            tts_cv_.notify_all();
        }
    }
}

bool AiSession::ttsSink(void* ctx, const int16_t* pcm, std::size_t frames) {
    return static_cast<AiSession*>(ctx)->onTtsPcm(pcm, frames);
}

bool AiSession::onTtsPcm(const int16_t* pcm, std::size_t frames) {
    if (cancel_.load() || !player_) return false;
    return player_->push(pcm, frames);
}

void AiSession::pruneHistoryIfIdle() {
    const int64_t now = esp_timer_get_time();
    std::lock_guard<std::mutex> lock(history_mutex_);
    if (last_activity_us_ && now - last_activity_us_ > kHistoryIdleUs) {
        history_.clear();
        history_chars_ = 0;
    }
}

void AiSession::appendHistory(const std::string& user, const std::string& assistant) {
    if (user.empty() || assistant.empty()) return;
    std::lock_guard<std::mutex> lock(history_mutex_);
    history_.push_back(Turn{user, assistant});
    history_chars_ += user.size() + assistant.size();
    while (history_.size() > kMaxHistoryTurns ||
           (history_chars_ > kMaxHistoryChars && history_.size() > 1)) {
        history_chars_ -= history_.front().user.size() + history_.front().assistant.size();
        history_.pop_front();
    }
}

}  // namespace Ai
