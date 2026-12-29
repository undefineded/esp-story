#pragma once
#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <vector>

#include "ai_status.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "deepseek_llm.h"
#include "deepseek_types.h"
#include "local_intent.h"
#include "sentence_split.h"
#include "voice_prompts.h"

namespace Voice {
class TtsPlayer;
}

namespace Ai {

enum class SessionState : uint8_t {
    Idle,
    Listening,
    Recognizing,
    Thinking,
    Speaking,
    LocalIntent,
    Done,
    Error,
    Prompt,
};

struct SessionSnapshot {
    SessionState state = SessionState::Idle;
    bool active = false;
    bool prompt = false;  // fixed local prompt playing (must not be billed)
    Status status_code = Status::Ok;
    char user_text[256]{};
    char reply[1024]{};
    char status[96]{};
};

// Produced once per finished/canceled conversation (not for prompts).
struct SessionOutcome {
    uint32_t generation = 0;
    bool finished = false;
    bool failed = false;
    Status status = Status::Ok;
    bool local_intent = false;
    Intent intent;
};

struct SessionHooks {
    void* ctx = nullptr;
    // Immutable catalog snapshot view for LocalIntent (worker task).
    const CatalogView* (*catalog_view)(void* ctx) = nullptr;
    // Latest gate reason snapshotted by the app (0 none, 1 child lock, 2 other lock).
    uint8_t (*gate_reason)(void* ctx) = nullptr;
    // Current config snapshot (key/base/model/voice/flags).
    void (*get_config)(void* ctx, DeepSeekConfig* out) = nullptr;
    // Executes one LLM tool call on the UI task (thread-safe mailbox) and
    // returns a short textual result for the model.
    std::string (*execute_tool)(void* ctx, const ToolCall& call) = nullptr;
    // Clamped playback volume 0..21 for TTS/prompts.
    int (*volume)(void* ctx) = nullptr;
    // True when tool calling is enabled (P3).
    bool (*tools_enabled)(void* ctx) = nullptr;
    // Optional follow-up resolver used when an ambiguous local intent list is
    // pending (e.g. "第一个" selects candidate 0). Returns true and fills out.
    bool (*resolve_followup)(void* ctx, const std::string& text, Intent* out) = nullptr;
};

// Voice conversation worker: mic -> VAD -> ASR -> LocalIntent | (LLM SSE ->
// sentences -> TTS PCM -> I2S). Also plays the embedded fixed prompts on the
// same worker so the UI task never blocks on audio or network.
class AiSession {
public:
    AiSession();
    ~AiSession();
    AiSession(const AiSession&) = delete;
    AiSession& operator=(const AiSession&) = delete;

    bool begin(SessionHooks hooks);
    bool start();
    void cancel();
    // Ends the current recording early (OK while Listening).
    void finishCapture() { stop_capture_.store(true); }
    // Queues a fixed local prompt on the worker (non-blocking).
    bool playPrompt(VoicePrompt id);
    bool busy() const { return active_.load(); }
    bool promptActive() const { return prompt_active_.load(); }
    SessionSnapshot snapshot();
    bool takeOutcome(SessionOutcome* out);
    void resetHistory();
    static constexpr std::size_t kMaxCaptureFrames = 15u * 16000u;

private:
    enum class CommandType : uint8_t { Start, Prompt };
    struct Command {
        CommandType type = CommandType::Start;
        VoicePrompt prompt = VoicePrompt::ChildLock;
    };
    static void workerEntry(void* arg);
    static void ttsTaskEntry(void* arg);
    void workerLoop();
    void runSession();
    void runConversation(const DeepSeekConfig& config, const std::string& user_text);
    void runPrompt(VoicePrompt id);
    void ttsTaskLoop();
    void ttsSessionBegin();
    void ttsSessionEnd(bool ok_to_drain);
    bool enqueueSentence(const std::string& sentence);
    static bool ttsSink(void* ctx, const int16_t* pcm, std::size_t frames);
    bool onTtsPcm(const int16_t* pcm, std::size_t frames);
    static void onLlmContent(void* ctx, const std::string& delta);
    std::string executeTool(const ToolCall& call);
    void setSnapshot(SessionState state, const char* status);
    void setUserText(const std::string& text);
    void setReplyAppend(const std::string& delta);
    void pushOutcome(SessionOutcome outcome);
    void finishSession(Status status, bool failed, const char* detail);
    void pruneHistoryIfIdle();
    void appendHistory(const std::string& user, const std::string& assistant);
    uint8_t gate() const;
    int volume() const;
    DeepSeekConfig config();

    SessionHooks hooks_{};
    void* queue_ = nullptr;  // QueueHandle_t
    TaskHandle_t worker_ = nullptr;
    TaskHandle_t tts_task_ = nullptr;
    bool started_ = false;
    std::atomic<bool> active_{false};
    std::atomic<bool> prompt_active_{false};
    std::atomic<bool> cancel_{false};
    std::atomic<bool> stop_capture_{false};
    std::atomic<bool> shutdown_{false};
    uint32_t generation_ = 0;
    int16_t* pcm_buffer_ = nullptr;

    std::mutex snapshot_mutex_;
    SessionSnapshot snapshot_{};

    std::mutex outcome_mutex_;
    SessionOutcome pending_outcome_{};
    bool has_outcome_ = false;

    // TTS pipeline between the session worker (LLM callbacks) and tts task.
    std::mutex tts_mutex_;
    std::condition_variable tts_cv_;
    std::deque<std::string> sentence_queue_;
    bool tts_run_ = false;
    bool tts_end_ = false;
    bool tts_done_ = false;
    bool tts_stop_ = false;
    Status tts_error_ = Status::Ok;
    Voice::TtsPlayer* player_ = nullptr;
    SentenceSplitter splitter_;

    // Conversation history (PSRAM strings, bounded 6 turns / ~4 KB).
    std::mutex history_mutex_;
    struct Turn {
        std::string user;
        std::string assistant;
    };
    std::deque<Turn> history_;
    std::size_t history_chars_ = 0;
    int64_t last_activity_us_ = 0;
};

}  // namespace Ai
