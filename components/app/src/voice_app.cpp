#include "sdkconfig.h"

#include "app_context.h"
#include "app_page.h"
#include "app_services.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <mutex>
#include <string>
#include <vector>

#include "board.h"
#include "cJSON.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "i2c_bus.h"

#if CONFIG_STORYBOX_AI
#include "ai_config.h"
#include "ai_session.h"
#include "ai_status.h"
#include "deepseek_types.h"
#include "eeprom_device.h"
#include "http_client.h"
#include "local_intent.h"
#include "nvs.h"
#include "power_service.h"
#include "sentence_split.h"
#include "voice_prompts.h"
#include "wake_word.h"
#include "wifi_service.h"
#endif

namespace App {
namespace {

constexpr const char* kTag = "voice";

#if CONFIG_STORYBOX_AI

constexpr uint32_t kPromptCooldownMs = 10000;

class EepromStorage final : public Ai::AiStorage {
public:
    explicit EepromStorage(Board::EepromDevice& device) : device_(device) {}
    int read(std::size_t offset, uint8_t* data, std::size_t size) override {
        const esp_err_t result = device_.read(offset, data, size);
        if (result != ESP_OK) {
            ESP_LOGW(kTag, "EEPROM read failed at 0x%04X+%u: %s", static_cast<unsigned>(offset),
                     static_cast<unsigned>(size), esp_err_to_name(result));
        }
        return static_cast<int>(result);
    }
    int write(std::size_t offset, const uint8_t* data, std::size_t size) override {
        const esp_err_t result = device_.write(offset, data, size);
        if (result != ESP_OK) {
            ESP_LOGW(kTag, "EEPROM write failed at 0x%04X+%u: %s", static_cast<unsigned>(offset),
                     static_cast<unsigned>(size), esp_err_to_name(result));
        }
        return static_cast<int>(result);
    }

private:
    Board::EepromDevice& device_;
};

// Adapter for Ai::LocalIntent: immutable catalog snapshots plus a per-session
// parental allowlist snapshot computed on the UI task before recording starts.
class CatalogAdapter final : public Ai::CatalogView {
public:
    CatalogPtr media;
    Video::CatalogPtr videos;
    std::vector<uint8_t> story_ok;
    std::vector<uint8_t> category_ok;

    void refresh() {
        media = catalog();
        videos = refreshVideoCatalog();
        story_ok.clear();
        category_ok.assign(64, 1);
        for (int c = 0; c < 64; ++c) category_ok[c] = categoryAllowed(c) ? 1 : 0;
        if (media) {
            story_ok.resize(media->stories.size());
            for (std::size_t i = 0; i < media->stories.size(); ++i) {
                story_ok[i] = storyAllowed(i) ? 1 : 0;
            }
        }
    }
    std::size_t trackCount() const override { return media ? media->tracks.size() : 0; }
    const char* trackName(std::size_t i) const override {
        return (media && i < media->tracks.size()) ? media->tracks[i].name.c_str() : "";
    }
    int trackCategory(std::size_t i) const override {
        return (media && i < media->tracks.size()) ? media->tracks[i].category : 0;
    }
    std::size_t storyCount() const override { return media ? media->stories.size() : 0; }
    const char* storyTitle(std::size_t i) const override {
        return (media && i < media->stories.size()) ? media->stories[i].title.c_str() : "";
    }
    const char* storyCategory(std::size_t i) const override {
        return (media && i < media->stories.size()) ? media->stories[i].category.c_str() : "";
    }
    std::size_t videoCount() const override { return videos ? videos->entries.size() : 0; }
    const char* videoTitle(std::size_t i) const override {
        return (videos && i < videos->entries.size()) ? videos->entries[i].title.c_str() : "";
    }
    const char* videoGroup(std::size_t i) const override {
        return (videos && i < videos->entries.size()) ? videos->entries[i].group.c_str() : "";
    }
    std::size_t categoryCount() const override { return media ? media->categories.size() : 0; }
    const char* categoryName(std::size_t i) const override {
        return (media && i < media->categories.size()) ? media->categories[i].c_str() : "";
    }
    bool trackAllowed(int category) const override {
        if (category < 0 || category >= static_cast<int>(category_ok.size())) return true;
        return category_ok[category] != 0;
    }
    bool storyAllowed(std::size_t index) const override {
        return index < story_ok.size() ? story_ok[index] != 0 : true;
    }
    bool videoAllowed(std::size_t) const override { return true; }
};

struct CandidateState {
    bool active = false;
    Ai::IntentType type = Ai::IntentType::None;
    std::vector<int> indices;
    std::vector<int> categories;
    std::vector<std::string> titles;
    int selected = 0;
};

struct ToolJob {
    bool pending = false;
    bool done = false;
    Ai::ToolCall call;
    std::string result;
};

Board::EepromDevice s_eeprom_device(Board::active());
EepromStorage s_eeprom_storage(s_eeprom_device);
std::mutex s_config_mutex;
Ai::AiConfig s_config;
bool s_eeprom_ready = false;

Connectivity::WifiService s_wifi;
bool s_wifi_ready = false;
bool s_wifi_has_credentials = false;
std::string s_wifi_ssid;
std::string s_wifi_password;

Ai::AiSession s_session;
Voice::WakeWord s_wake;
CatalogAdapter s_adapter;
bool s_inited = false;

std::atomic<uint8_t> s_gate_reason{0};
std::atomic<int> s_worker_volume{4};
bool s_conversation_active = false;
std::vector<Ai::Intent> s_deferred_intents;
std::mutex s_candidate_mutex;
CandidateState s_candidates;
Ai::VoicePrompt s_last_prompt = Ai::VoicePrompt::ChildLock;
uint32_t s_last_prompt_at_ms = 0;
uint32_t s_prompt_guard_until_ms = 0;

std::mutex s_tool_mutex;
std::condition_variable s_tool_cv;
ToolJob s_tool_job;

uint32_t nowMs() { return static_cast<uint32_t>(esp_timer_get_time() / 1000); }

const char* wifiStateName(Connectivity::WifiState state) {
    switch (state) {
        case Connectivity::WifiState::Off: return "off";
        case Connectivity::WifiState::Idle: return "idle";
        case Connectivity::WifiState::Connecting: return "connecting";
        case Connectivity::WifiState::Online: return "online";
        case Connectivity::WifiState::RetryWait: return "retry_wait";
        case Connectivity::WifiState::Failed: return "failed";
    }
    return "off";
}

bool topIsVoicePage() {
    Page* top = currentPage();
    return top && std::strcmp(top->id(), "voice") == 0;
}

// ---- NVS Wi-Fi credentials (separate from the 16-byte settings record) ------
// Temporary bring-up default: if NVS has no credentials, fall back to this
// built-in network so the board connects without a BLE/USB setup step. A
// credential written via the ai route (NVS) always takes precedence.
constexpr const char* kBuiltInWifiSsid = "es2016";
constexpr const char* kBuiltInWifiPassword = "wtmwifi520.";

bool loadWifiCredentials(std::string& ssid, std::string& password) {
    nvs_handle_t handle = 0;
    if (nvs_open("storybox_ai", NVS_READONLY, &handle) != ESP_OK) {
        ssid = kBuiltInWifiSsid;
        password = kBuiltInWifiPassword;
        return true;
    }
    char ssid_buf[40] = {};
    size_t ssid_len = sizeof(ssid_buf);
    char pass_buf[72] = {};
    size_t pass_len = sizeof(pass_buf);
    const esp_err_t a = nvs_get_str(handle, "wifi_ssid", ssid_buf, &ssid_len);
    const esp_err_t b = nvs_get_str(handle, "wifi_pass", pass_buf, &pass_len);
    nvs_close(handle);
    if (a != ESP_OK || !ssid_buf[0]) {
        ssid = kBuiltInWifiSsid;
        password = kBuiltInWifiPassword;
        return true;
    }
    ssid = ssid_buf;
    password = (b == ESP_OK) ? pass_buf : "";
    return true;
}

bool saveWifiCredentials(const std::string& ssid, const std::string& password) {
    nvs_handle_t handle = 0;
    if (nvs_open("storybox_ai", NVS_READWRITE, &handle) != ESP_OK) return false;
    esp_err_t result;
    if (ssid.empty()) {
        nvs_erase_key(handle, "wifi_ssid");
        nvs_erase_key(handle, "wifi_pass");
        result = nvs_commit(handle);
    } else {
        result = nvs_set_str(handle, "wifi_ssid", ssid.c_str());
        if (result == ESP_OK) result = nvs_set_str(handle, "wifi_pass", password.c_str());
        if (result == ESP_OK) result = nvs_commit(handle);
    }
    nvs_close(handle);
    return result == ESP_OK;
}

// ---- session hooks (worker task) -------------------------------------------
const Ai::CatalogView* hookCatalog(void*) { return &s_adapter; }
uint8_t hookGate(void*) { return s_gate_reason.load(); }
int hookVolume(void*) { return s_worker_volume.load(); }
bool hookToolsEnabled(void*) { return true; }

void hookConfig(void*, Ai::DeepSeekConfig* out) {
    if (!out) return;
    std::lock_guard<std::mutex> lock(s_config_mutex);
    const auto& s = s_config.settings();
    out->base_url = s.base_url;
    out->api_key = s.api_key;
    out->model = s.model;
    out->voice = s.voice;
    out->flags = s.flags;
}

std::string executeToolOnUi(const Ai::ToolCall& call);
std::string hookExecuteTool(void*, const Ai::ToolCall& call) {
    std::unique_lock<std::mutex> lock(s_tool_mutex);
    s_tool_job = ToolJob{};
    s_tool_job.pending = true;
    s_tool_job.call = call;
    lock.unlock();
    s_tool_cv.wait_for(lock, std::chrono::milliseconds(3000), [] { return s_tool_job.done; });
    if (!s_tool_job.done) {
        s_tool_job.pending = false;
        return "error: timeout";
    }
    return s_tool_job.result;
}

bool resolveFollowup(const std::string& raw, Ai::Intent* out) {
    std::lock_guard<std::mutex> lock(s_candidate_mutex);
    if (!s_candidates.active || !out) return false;
    const std::string text = Ai::normalizeUtf8(raw);
    int choice = -1;
    static const struct {
        const char* text;
        int index;
    } kChoices[] = {
        {"一", 0}, {"1", 0}, {"第一个", 0}, {"第一", 0}, {"第一首", 0}, {"第一集", 0}, {"第一部", 0},
        {"二", 1}, {"2", 1}, {"第二个", 1}, {"第二", 1}, {"第二首", 1}, {"第二集", 1}, {"第二部", 1},
        {"三", 2}, {"3", 2}, {"第三个", 2}, {"第三", 2}, {"第三首", 2}, {"第三集", 2}, {"第三部", 2},
    };
    for (const auto& entry : kChoices) {
        if (text == entry.text) {
            choice = entry.index;
            break;
        }
    }
    if (choice < 0 || static_cast<std::size_t>(choice) >= s_candidates.indices.size()) return false;
    Ai::Intent intent;
    intent.type = s_candidates.type;
    intent.index = s_candidates.indices[static_cast<std::size_t>(choice)];
    intent.category = s_candidates.categories[static_cast<std::size_t>(choice)];
    intent.score = 100;
    const std::string& title = s_candidates.titles[static_cast<std::size_t>(choice)];
    const std::string truncated = Ai::utf8Truncate(title, sizeof(intent.matched) - 1);
    std::memcpy(intent.matched, truncated.data(), truncated.size());
    intent.matched[truncated.size()] = '\0';
    *out = intent;
    return true;
}

bool hookResolveFollowup(void*, const std::string& text, Ai::Intent* out) {
    return resolveFollowup(text, out);
}

// ---- UI-side helpers --------------------------------------------------------
void clearCandidates() {
    std::lock_guard<std::mutex> lock(s_candidate_mutex);
    s_candidates = CandidateState{};
}

void storeCandidates(const Ai::Intent& intent) {
    std::lock_guard<std::mutex> lock(s_candidate_mutex);
    s_candidates = CandidateState{};
    s_candidates.type = intent.type;
    for (int index : intent.candidates) {
        if (index < 0) continue;
        std::string title;
        int category = -1;
        const auto media = s_adapter.media;
        const auto videos = s_adapter.videos;
        if (intent.type == Ai::IntentType::PlayMusic && media &&
            static_cast<std::size_t>(index) < media->tracks.size()) {
            title = media->tracks[static_cast<std::size_t>(index)].name;
            category = media->tracks[static_cast<std::size_t>(index)].category;
        } else if (intent.type == Ai::IntentType::PlayStory && media &&
                   static_cast<std::size_t>(index) < media->stories.size()) {
            title = media->stories[static_cast<std::size_t>(index)].title;
        } else if (intent.type == Ai::IntentType::PlayVideo && videos &&
                   static_cast<std::size_t>(index) < videos->entries.size()) {
            title = videos->entries[static_cast<std::size_t>(index)].title;
        } else {
            continue;
        }
        s_candidates.indices.push_back(index);
        s_candidates.categories.push_back(category);
        s_candidates.titles.push_back(title);
    }
    s_candidates.selected = 0;
    s_candidates.active = !s_candidates.indices.empty();
}

void refreshVoiceContext() { s_adapter.refresh(); }

void replaceVoicePageWith(Page* page) {
    if (topIsVoicePage()) popPage();
    if (page) pushPage(page);
}

void suspendWake();
// Prompts play through the same worker queue; the guard stops the wake listener
// from grabbing I2S RX while a queued prompt is about to open TX.
bool queuePrompt(Ai::VoicePrompt prompt) {
    s_prompt_guard_until_ms = nowMs() + 12000;
    return s_session.playPrompt(prompt);
}
bool playGatePrompt(VoiceGate gate, bool cooldown) {
    if (gate == VoiceGate::None) return false;
    Ai::VoicePrompt prompt = Ai::VoicePrompt::NoKey;
    if (gate == VoiceGate::ChildLock) prompt = Ai::VoicePrompt::ChildLock;
    else if (gate == VoiceGate::TimeLimit) prompt = Ai::VoicePrompt::TimeLimit;
    const uint32_t now = nowMs();
    if (cooldown && s_last_prompt == prompt && now - s_last_prompt_at_ms < kPromptCooldownMs) {
        ESP_LOGI(kTag, "gate prompt %s suppressed by cooldown", Ai::promptName(prompt));
        return false;
    }
    s_last_prompt = prompt;
    s_last_prompt_at_ms = now;
    if (gate == VoiceGate::NoKey) {
        std::lock_guard<std::mutex> lock(s_config_mutex);
        if (s_config.configured() && !(s_config.settings().flags & Ai::kFlagVoiceEnabled)) {
            notify("语音功能已关闭");
        } else {
            notify("请先配置 API Key");
        }
    }
    suspendWake();  // the prompt opens TX; the wake listener must release I2S RX first
    stopPlayback();
    queuePrompt(prompt);
    ESP_LOGI(kTag, "gate prompt %s queued (gate=%d)", Ai::promptName(prompt), static_cast<int>(gate));
    return true;
}

bool executeVoiceIntent(const Ai::Intent& intent, bool navigate) {
    using Ai::IntentType;
    switch (intent.type) {
        case IntentType::PlayMusic: {
            const auto media = catalog();
            if (!media || intent.index < 0 ||
                static_cast<std::size_t>(intent.index) >= media->tracks.size()) {
                notify("没有找到这首歌");
                return false;
            }
            const auto& track = media->tracks[static_cast<std::size_t>(intent.index)];
            if (!playbackAllowed() || !categoryAllowed(track.category)) {
                if (topIsVoicePage()) popPage();
                queuePrompt(Ai::VoicePrompt::ForbiddenContent);
                return false;
            }
            if (!playlist().select(media, track.category) || !playlist().seekId(track.id)) {
                notify("播放列表不可用");
                return false;
            }
            if (navigate && topIsVoicePage()) popPage();
            const bool playing = playCurrent(true);
            if (navigate) {
                Page* top = currentPage();
                if (!top || std::strcmp(top->id(), "player") != 0) pushPage(createPlayerPage());
            }
            return playing;
        }
        case IntentType::PlayStory: {
            if (!playbackAllowed() || !storyAllowed(static_cast<std::size_t>(intent.index))) {
                if (topIsVoicePage()) popPage();
                queuePrompt(Ai::VoicePrompt::ForbiddenContent);
                return false;
            }
            if (navigate && topIsVoicePage()) popPage();
            openStory(static_cast<std::size_t>(intent.index));
            return true;
        }
        case IntentType::PlayVideo: {
            if (!playbackAllowed()) {
                if (topIsVoicePage()) popPage();
                queuePrompt(Ai::VoicePrompt::ForbiddenContent);
                return false;
            }
            const auto videos = navigate ? refreshVideoCatalog() : s_adapter.videos;
            if (!videos || intent.index < 0 ||
                static_cast<std::size_t>(intent.index) >= videos->entries.size()) {
                notify("没有找到这个视频");
                return false;
            }
            if (navigate && topIsVoicePage()) popPage();
            return openVideoAt(static_cast<std::size_t>(intent.index), videos);
        }
        case IntentType::Pause:
            pausePlayback(true);
            if (navigate && topIsVoicePage()) popPage();
            return true;
        case IntentType::Resume:
            pausePlayback(false);
            if (navigate && topIsVoicePage()) popPage();
            return true;
        case IntentType::Stop:
            stopPlayback();
            if (navigate && topIsVoicePage()) popPage();
            return true;
        case IntentType::Next:
        case IntentType::Prev: {
            if (!playbackAllowed()) {
                queuePrompt(Ai::VoicePrompt::TimeLimit);
                return false;
            }
            if (!playlist().move(intent.type == IntentType::Next ? 1 : -1)) return false;
            if (navigate && topIsVoicePage()) popPage();
            const bool playing = playCurrent(true);
            if (navigate) {
                Page* top = currentPage();
                if (!top || std::strcmp(top->id(), "player") != 0) pushPage(createPlayerPage());
            }
            return playing;
        }
        case IntentType::VolumeUp:
        case IntentType::VolumeDown: {
            const int steps = std::max(1, intent.value);
            stepVolume(intent.type == IntentType::VolumeUp ? steps : -steps);
            char text[24];
            std::snprintf(text, sizeof(text), "音量 %d", ctx().volume);
            notify(text, 900);
            if (navigate && topIsVoicePage()) popPage();
            return true;
        }
        case IntentType::Home:
            goHome();
            return true;
        case IntentType::Blocked:
            if (topIsVoicePage()) popPage();
            queuePrompt(Ai::VoicePrompt::ForbiddenContent);
            return false;
        default:
            return false;
    }
}

std::string executeToolOnUi(const Ai::ToolCall& call) {
    cJSON* args = cJSON_Parse(call.arguments.c_str());
    auto argString = [&](const char* name) -> const char* {
        if (!args) return nullptr;
        const cJSON* item = cJSON_GetObjectItemCaseSensitive(args, name);
        return cJSON_IsString(item) ? item->valuestring : nullptr;
    };
    auto finish = [&](std::string result) {
        if (args) cJSON_Delete(args);
        return result;
    };
    if (call.name == "play_local") {
        const char* query = argString("query");
        const char* type = argString("type");
        if (!query || !query[0]) return finish("error: missing query");
        std::string text;
        if (type && std::strcmp(type, "story") == 0) text = std::string("讲个") + query + "的故事";
        else if (type && std::strcmp(type, "video") == 0) text = std::string("我要看") + query;
        else text = std::string("播放") + query;
        const Ai::Intent intent = Ai::parseIntent(text, s_adapter);
        if (intent.type == Ai::IntentType::Blocked) return finish("blocked: 家长限制了这个内容");
        if (intent.type == Ai::IntentType::None) return finish("not_found: 没有找到这个内容");
        if (intent.ambiguous) return finish("ambiguous: 有多个内容，请让小朋友说得更具体一些");
        s_deferred_intents.push_back(intent);
        return finish(std::string("ok: 已安排播放 ") + intent.matched);
    }
    if (call.name == "media_control") {
        const char* action = argString("action");
        if (!action) return finish("error: missing action");
        if (std::strcmp(action, "pause") == 0) {
            pausePlayback(true);
            return finish("ok");
        }
        if (std::strcmp(action, "resume") == 0) {
            pausePlayback(false);
            return finish("ok");
        }
        if (std::strcmp(action, "stop") == 0) {
            stopPlayback();
            return finish("ok");
        }
        if (std::strcmp(action, "next") == 0 || std::strcmp(action, "prev") == 0) {
            Ai::Intent intent;
            intent.type = std::strcmp(action, "next") == 0 ? Ai::IntentType::Next : Ai::IntentType::Prev;
            s_deferred_intents.push_back(intent);
            return finish("ok");
        }
        return finish("error: unknown action");
    }
    if (call.name == "set_volume") {
        const cJSON* delta = args ? cJSON_GetObjectItemCaseSensitive(args, "delta") : nullptr;
        if (!cJSON_IsNumber(delta)) return finish("error: missing delta");
        int value = static_cast<int>(delta->valuedouble);
        value = std::max(-5, std::min(5, value));
        if (value != 0) stepVolume(value);
        char text[32];
        std::snprintf(text, sizeof(text), "ok: 音量 %d", ctx().volume);
        return finish(text);
    }
    if (call.name == "go_home") {
        Ai::Intent intent;
        intent.type = Ai::IntentType::Home;
        s_deferred_intents.push_back(intent);
        return finish("ok");
    }
    return finish("error: unknown tool");
}

void pollToolJob() {
    Ai::ToolCall call;
    bool run = false;
    {
        std::lock_guard<std::mutex> lock(s_tool_mutex);
        if (s_tool_job.pending && !s_tool_job.done) {
            call = s_tool_job.call;
            s_tool_job.pending = false;
            run = true;
        }
    }
    if (!run) return;
    const std::string result = executeToolOnUi(call);
    {
        std::lock_guard<std::mutex> lock(s_tool_mutex);
        s_tool_job.result = result;
        s_tool_job.done = true;
    }
    s_tool_cv.notify_all();
}

void executeDeferredIntents() {
    while (!s_deferred_intents.empty() && !s_session.busy()) {
        Ai::Intent intent = s_deferred_intents.front();
        s_deferred_intents.erase(s_deferred_intents.begin());
        executeVoiceIntent(intent, true);
    }
}

void handleOutcome(const Ai::SessionOutcome& out) {
    s_conversation_active = false;
    if (out.local_intent) {
        if (out.intent.type == Ai::IntentType::Blocked) {
            clearCandidates();
            if (topIsVoicePage()) popPage();
            queuePrompt(Ai::VoicePrompt::ForbiddenContent);
            return;
        }
        if (out.intent.ambiguous) {
            storeCandidates(out.intent);
            ESP_LOGI(kTag, "ambiguous intent: %u candidates", static_cast<unsigned>(s_candidates.indices.size()));
            if (topIsVoicePage()) {
                // Listen again for "第一个/第二个" while the candidates are shown.
                suspendWake();
                s_adapter.refresh();
                if (s_session.start()) s_conversation_active = true;
            }
            return;
        }
        clearCandidates();
        executeVoiceIntent(out.intent, true);
        return;
    }
    if (out.failed && out.status != Ai::Status::Aborted) {
        ESP_LOGW(kTag, "session failed: %s", Ai::statusName(out.status));
        return;
    }
    if (!s_session.busy()) executeDeferredIntents();
}

// ---- status / route helpers ------------------------------------------------
void addAiStatus(cJSON* data) {
    std::lock_guard<std::mutex> lock(s_config_mutex);
    const auto& s = s_config.settings();
    cJSON_AddBoolToObject(data, "configured", s_config.configured());
    cJSON_AddStringToObject(data, "key_tail", s_config.keyTail());
    cJSON_AddStringToObject(data, "base_url", s.base_url);
    cJSON_AddStringToObject(data, "model", s.model);
    cJSON_AddStringToObject(data, "voice", s.voice);
    cJSON_AddStringToObject(data, "wake_word", s.wake_word);
    cJSON_AddBoolToObject(data, "voice_enabled", (s.flags & Ai::kFlagVoiceEnabled) != 0);
    cJSON_AddBoolToObject(data, "safety_check", (s.flags & Ai::kFlagSafetyCheck) != 0);
    cJSON_AddBoolToObject(data, "wake_word_enabled", (s.flags & Ai::kFlagWakeWord) != 0);
    cJSON_AddBoolToObject(data, "eeprom_ready", s_eeprom_ready);
    cJSON_AddStringToObject(data, "wifi_ssid", s_wifi_has_credentials ? s_wifi_ssid.c_str() : "");
    const auto wifi = s_wifi.status();
    cJSON_AddStringToObject(data, "wifi_state", wifiStateName(wifi.state));
    cJSON_AddBoolToObject(data, "wifi_online", wifi.state == Connectivity::WifiState::Online);
    cJSON_AddNumberToObject(data, "wifi_retries", wifi.retries);
}

bool saveConfigLocked(const Ai::AiSettings& next) {
    if (!s_eeprom_ready) return false;
    return s_config.save(s_eeprom_storage, next);
}

const char* handleAiRequest(const cJSON* request, cJSON* data) {
    if (!data) return "BAD_ARG";
    const cJSON* action_item = cJSON_GetObjectItemCaseSensitive(request, "action");
    const char* action = cJSON_IsString(action_item) ? action_item->valuestring : "status";
    if (!action || !action[0]) action = "status";
    if (std::strcmp(action, "status") == 0) {
        addAiStatus(data);
        return nullptr;
    }
    if (std::strcmp(action, "key") == 0) {
        const cJSON* key_item = cJSON_GetObjectItemCaseSensitive(request, "key");
        if (!cJSON_IsString(key_item) || !key_item->valuestring) return "BAD_ARG";
        const std::size_t len = std::strlen(key_item->valuestring);
        if (len < 8 || len >= Ai::kApiKeySize) return "BAD_KEY";
        if (!s_eeprom_ready) return "NO_EEPROM";
        bool ok = false;
        {
            std::lock_guard<std::mutex> lock(s_config_mutex);
            Ai::AiSettings next = s_config.settings();
            std::strncpy(next.api_key, key_item->valuestring, Ai::kApiKeySize - 1);
            next.api_key[Ai::kApiKeySize - 1] = '\0';
            ok = saveConfigLocked(next);
        }
        if (!ok) {
            ESP_LOGW(kTag, "AI config save failed at key update (transport or readback mismatch)");
            return "SAVE_FAILED";
        }
        ESP_LOGI(kTag, "AI key updated via route");
        addAiStatus(data);
        return nullptr;
    }
    if (std::strcmp(action, "clear") == 0) {
        if (!s_eeprom_ready) return "NO_EEPROM";
        bool ok = false;
        {
            std::lock_guard<std::mutex> lock(s_config_mutex);
            ok = s_config.clear(s_eeprom_storage);
        }
        if (!ok) return "SAVE_FAILED";
        ESP_LOGI(kTag, "AI key cleared via route");
        addAiStatus(data);
        return nullptr;
    }
    if (std::strcmp(action, "wake_word") == 0) {
        const cJSON* word = cJSON_GetObjectItemCaseSensitive(request, "wake_word");
        if (!cJSON_IsString(word) || !word->valuestring) return "BAD_ARG";
        const std::size_t len = std::strlen(word->valuestring);
        if (len == 0 || len >= Ai::kWakeWordSize) return "BAD_WAKE_WORD";
        if (!s_eeprom_ready) return "NO_EEPROM";
        bool ok = false;
        {
            std::lock_guard<std::mutex> lock(s_config_mutex);
            Ai::AiSettings next = s_config.settings();
            std::strncpy(next.wake_word, word->valuestring, Ai::kWakeWordSize - 1);
            next.wake_word[Ai::kWakeWordSize - 1] = '\0';
            ok = saveConfigLocked(next);
        }
        if (!ok) return "SAVE_FAILED";
        addAiStatus(data);
        return nullptr;
    }
    if (std::strcmp(action, "flags") == 0) {
        const cJSON* voice = cJSON_GetObjectItemCaseSensitive(request, "voice_enabled");
        const cJSON* safety = cJSON_GetObjectItemCaseSensitive(request, "safety_check");
        const cJSON* wake = cJSON_GetObjectItemCaseSensitive(request, "wake_word_enabled");
        if (!cJSON_IsBool(voice) && !cJSON_IsBool(safety) && !cJSON_IsBool(wake)) return "BAD_ARG";
        if (!s_eeprom_ready) return "NO_EEPROM";
        bool ok = false;
        {
            std::lock_guard<std::mutex> lock(s_config_mutex);
            Ai::AiSettings next = s_config.settings();
            if (cJSON_IsBool(voice)) {
                if (cJSON_IsTrue(voice)) next.flags |= Ai::kFlagVoiceEnabled;
                else next.flags &= ~Ai::kFlagVoiceEnabled;
            }
            if (cJSON_IsBool(safety)) {
                if (cJSON_IsTrue(safety)) next.flags |= Ai::kFlagSafetyCheck;
                else next.flags &= ~Ai::kFlagSafetyCheck;
            }
            if (cJSON_IsBool(wake)) {
                if (cJSON_IsTrue(wake)) next.flags |= Ai::kFlagWakeWord;
                else next.flags &= ~Ai::kFlagWakeWord;
            }
            ok = saveConfigLocked(next);
        }
        if (!ok) return "SAVE_FAILED";
        addAiStatus(data);
        return nullptr;
    }
    if (std::strcmp(action, "wifi") == 0) {
        const cJSON* ssid_item = cJSON_GetObjectItemCaseSensitive(request, "ssid");
        const cJSON* pass_item = cJSON_GetObjectItemCaseSensitive(request, "password");
        if (!cJSON_IsString(ssid_item) || !ssid_item->valuestring) return "BAD_ARG";
        const std::string ssid = ssid_item->valuestring;
        const std::string password =
            (cJSON_IsString(pass_item) && pass_item->valuestring) ? pass_item->valuestring : "";
        if (ssid.size() > 32 || password.size() > 63) return "BAD_ARG";
        if (!s_wifi_ready) return "WIFI_UNAVAILABLE";
        if (!saveWifiCredentials(ssid, password)) return "SAVE_FAILED";
        if (ssid.empty()) {
            s_wifi_has_credentials = false;
            s_wifi_ssid.clear();
            s_wifi_password.clear();
            s_wifi.apply(false, false, "", "");
            ESP_LOGI(kTag, "Wi-Fi credentials cleared");
        } else {
            s_wifi_has_credentials = true;
            s_wifi_ssid = ssid;
            s_wifi_password = password;
            const esp_err_t result = s_wifi.apply(true, false, ssid, password);
            if (result != ESP_OK) {
                ESP_LOGW(kTag, "Wi-Fi apply failed: %s", esp_err_to_name(result));
                return "WIFI_FAILED";
            }
            ESP_LOGI(kTag, "Wi-Fi credentials updated (ssid length %u)", static_cast<unsigned>(ssid.size()));
        }
        addAiStatus(data);
        return nullptr;
    }
    if (std::strcmp(action, "test") == 0) {
        Ai::DeepSeekConfig cfg;
        hookConfig(nullptr, &cfg);
        bool configured = false;
        {
            std::lock_guard<std::mutex> lock(s_config_mutex);
            configured = s_config.configured();
        }
        if (!configured || cfg.api_key.empty()) return "NO_KEY";
        Ai::HttpRequest req;
        req.method = "GET";
        req.url = Ai::joinUrl(cfg.base_url, "/models");
        req.authorization = Ai::bearer(cfg.api_key);
        req.accept = "application/json";
        req.first_byte_ms = 8000;
        req.idle_ms = 8000;
        std::string body;
        Ai::HttpClient http;
        const Ai::HttpOutcome outcome = http.perform(req, [&](const char* chunk, std::size_t len) {
            if (body.size() + len > 4096) return false;
            body.append(chunk, len);
            return true;
        });
        const bool ok = outcome.status == Ai::Status::Ok;
        cJSON_AddBoolToObject(data, "ok", ok);
        cJSON_AddStringToObject(data, "status", Ai::statusName(outcome.status));
        cJSON_AddNumberToObject(data, "http_status", outcome.http_status);
        if (!ok) cJSON_AddStringToObject(data, "error_code", outcome.error_code.c_str());
        cJSON_AddNumberToObject(data, "total_ms", outcome.total_ms);
        return nullptr;
    }
    return "BAD_ACT";
}

bool s_wake_attempted = false;

// P4 power strategy: offline wake word runs only when the config flag is on
// AND the device is charging, battery > 30%, or the screen is on. Without the
// esp-sr model pack the WakeWord backend stays inactive and button entry works.
void updateWakeStrategy() {
    bool flag = false;
    {
        std::lock_guard<std::mutex> lock(s_config_mutex);
        flag = s_config.configured() && (s_config.settings().flags & Ai::kFlagWakeWord) != 0;
    }
    bool allow_power = true;
    if (ctx().battery_valid) {
        allow_power = ctx().battery_charging || ctx().battery_percent > 30;
    }
    if (!allow_power && !Power::screenOff()) allow_power = true;
    // The wake listener and every playback/voice path share I2S_NUM_0: only run
    // while the engine is idle (no playback, no video, no active session).
    const auto pb = playback().snapshot().state;
    const bool engine_free = (pb == Audio::PlaybackState::Stopped ||
                              pb == Audio::PlaybackState::Ended ||
                              pb == Audio::PlaybackState::Failed) &&
                             !videoActive() && !s_session.busy() && !s_conversation_active &&
                             nowMs() > s_prompt_guard_until_ms;
    const bool want = flag && allow_power && engine_free;
    if (!want) {
        if (s_wake.active()) s_wake.end();
        s_wake_attempted = false;
        return;
    }
    if (!s_wake_attempted && !s_wake.active()) {
        s_wake_attempted = true;
        const bool started = s_wake.begin(voiceWakeWordText());
        ESP_LOGI(kTag, "wake word %s (%s); internal=%u largest=%u psram=%u",
                 started ? "started" : "unavailable; button entry only", voiceWakeWordText(),
                 static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL)),
                 static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL)),
                 static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_SPIRAM)));
    }
}

void suspendWake() {
    if (s_wake.active()) s_wake.end();
    s_wake_attempted = false;
}

void refreshWifiOnEntry() {
    if (!s_wifi_ready || !s_wifi_has_credentials) return;
    const auto state = s_wifi.status();
    if (state.state == Connectivity::WifiState::Off ||
        state.state == Connectivity::WifiState::Failed ||
        state.state == Connectivity::WifiState::Idle) {
        s_wifi.apply(true, false, s_wifi_ssid, s_wifi_password);
    }
}

#endif  // CONFIG_STORYBOX_AI

}  // namespace

// ---- public API ------------------------------------------------------------
bool voiceAvailable() {
#if CONFIG_STORYBOX_AI
    return true;
#else
    return false;
#endif
}

VoiceGate voiceGate() {
#if CONFIG_STORYBOX_AI
    if (!parentalReady()) return VoiceGate::ChildLock;
    if (ctx().child_locked || (parentalRecord().flags & 0x20)) return VoiceGate::ChildLock;
    if (parentalLock() != Persistence::PolicyLock::None) return VoiceGate::TimeLimit;
    if (!voiceConfigured()) return VoiceGate::NoKey;
    if (!voiceEnabledFlag()) return VoiceGate::NoKey;
    return VoiceGate::None;
#else
    return VoiceGate::NoKey;
#endif
}

bool voiceConfigured() {
#if CONFIG_STORYBOX_AI
    std::lock_guard<std::mutex> lock(s_config_mutex);
    return s_config.configured();
#else
    return false;
#endif
}

bool voiceEnabledFlag() {
#if CONFIG_STORYBOX_AI
    std::lock_guard<std::mutex> lock(s_config_mutex);
    return (s_config.settings().flags & Ai::kFlagVoiceEnabled) != 0;
#else
    return false;
#endif
}

bool voiceSafetyFlag() {
#if CONFIG_STORYBOX_AI
    std::lock_guard<std::mutex> lock(s_config_mutex);
    return (s_config.settings().flags & Ai::kFlagSafetyCheck) != 0;
#else
    return false;
#endif
}

const char* voiceKeySummary() {
#if CONFIG_STORYBOX_AI
    static thread_local char summary[32] = {};
    std::lock_guard<std::mutex> lock(s_config_mutex);
    if (!s_eeprom_ready) {
        std::snprintf(summary, sizeof(summary), "无 EEPROM");
    } else if (s_config.configured()) {
        std::snprintf(summary, sizeof(summary), "已配置(…%s)", s_config.keyTail());
    } else {
        std::snprintf(summary, sizeof(summary), "未配置");
    }
    return summary;
#else
    return "未启用";
#endif
}

const char* voiceWakeWordText() {
#if CONFIG_STORYBOX_AI
    static thread_local char word[24] = {};
    std::lock_guard<std::mutex> lock(s_config_mutex);
    const char* src = s_config.settings().wake_word;
    std::strncpy(word, src[0] ? src : Ai::kDefaultWakeWord, sizeof(word) - 1);
    word[sizeof(word) - 1] = '\0';
    return word;
#else
    return "";
#endif
}

bool voiceSetEnabled(bool enabled) {
#if CONFIG_STORYBOX_AI
    if (!s_eeprom_ready) return false;
    std::lock_guard<std::mutex> lock(s_config_mutex);
    Ai::AiSettings next = s_config.settings();
    if (enabled) next.flags |= Ai::kFlagVoiceEnabled;
    else next.flags &= ~Ai::kFlagVoiceEnabled;
    return saveConfigLocked(next);
#else
    (void)enabled;
    return false;
#endif
}

bool voiceSetSafety(bool enabled) {
#if CONFIG_STORYBOX_AI
    if (!s_eeprom_ready) return false;
    std::lock_guard<std::mutex> lock(s_config_mutex);
    Ai::AiSettings next = s_config.settings();
    if (enabled) next.flags |= Ai::kFlagSafetyCheck;
    else next.flags &= ~Ai::kFlagSafetyCheck;
    return saveConfigLocked(next);
#else
    (void)enabled;
    return false;
#endif
}

void openVoiceEntry() {
#if CONFIG_STORYBOX_AI
    if (!s_inited) return;
    if (!voiceAvailable()) return;
    refreshWifiOnEntry();
    const VoiceGate gate = voiceGate();
    if (gate != VoiceGate::None) {
        playGatePrompt(gate, true);
        return;
    }
    if (s_conversation_active) {
        voiceToggleKey();
        return;
    }
    suspendWake();
    stopPlayback();
    clearCandidates();
    s_deferred_intents.clear();
    refreshVoiceContext();
    if (!topIsVoicePage()) pushPage(createVoicePage());
    if (s_session.start()) {
        s_conversation_active = true;
    } else {
        notify("语音忙，请稍后再试");
    }
#else
    notify("当前固件未启用语音功能");
#endif
}

void voiceToggleKey() {
#if CONFIG_STORYBOX_AI
    if (!s_inited) return;
    {
        std::lock_guard<std::mutex> lock(s_candidate_mutex);
        if (s_candidates.active) {
            // handled below after releasing the lock
        } else {
            const auto snap = s_session.snapshot();
            if (snap.active) {
                if (snap.state == Ai::SessionState::Listening) {
                    s_session.finishCapture();
                } else {
                    s_session.cancel();
                }
                return;
            }
        }
    }
    if (voiceCandidateConfirm()) return;
    const VoiceGate gate = voiceGate();
    if (gate != VoiceGate::None) {
        playGatePrompt(gate, true);
        return;
    }
    if (s_conversation_active) return;
    refreshWifiOnEntry();
    suspendWake();
    stopPlayback();
    refreshVoiceContext();
    if (s_session.start()) {
        s_conversation_active = true;
    } else {
        notify("语音忙，请稍后再试");
    }
#else
    notify("当前固件未启用语音功能");
#endif
}

void voiceLeavePage() {
#if CONFIG_STORYBOX_AI
    if (s_conversation_active) {
        s_session.cancel();
        s_conversation_active = false;
    }
    clearCandidates();
    s_deferred_intents.clear();
#endif
}

Ai::SessionSnapshot voiceSnapshot() {
#if CONFIG_STORYBOX_AI
    return s_session.snapshot();
#else
    return Ai::SessionSnapshot{};
#endif
}

bool voiceSessionActive() {
#if CONFIG_STORYBOX_AI
    return s_conversation_active && s_session.busy();
#else
    return false;
#endif
}

bool voicePromptActive() {
#if CONFIG_STORYBOX_AI
    return s_session.promptActive();
#else
    return false;
#endif
}

int voiceCandidateCount() {
#if CONFIG_STORYBOX_AI
    std::lock_guard<std::mutex> lock(s_candidate_mutex);
    return s_candidates.active ? static_cast<int>(s_candidates.titles.size()) : 0;
#else
    return 0;
#endif
}

const char* voiceCandidateTitle(int index) {
#if CONFIG_STORYBOX_AI
    static thread_local char text[72] = {};
    std::lock_guard<std::mutex> lock(s_candidate_mutex);
    if (!s_candidates.active || index < 0 ||
        static_cast<std::size_t>(index) >= s_candidates.titles.size()) {
        return "";
    }
    std::strncpy(text, s_candidates.titles[static_cast<std::size_t>(index)].c_str(), sizeof(text) - 1);
    text[sizeof(text) - 1] = '\0';
    return text;
#else
    (void)index;
    return "";
#endif
}

int voiceCandidateSelected() {
#if CONFIG_STORYBOX_AI
    std::lock_guard<std::mutex> lock(s_candidate_mutex);
    return s_candidates.active ? s_candidates.selected : -1;
#else
    return -1;
#endif
}

void voiceCandidateMove(int delta) {
#if CONFIG_STORYBOX_AI
    std::lock_guard<std::mutex> lock(s_candidate_mutex);
    if (!s_candidates.active || s_candidates.titles.empty()) return;
    const int count = static_cast<int>(s_candidates.titles.size());
    s_candidates.selected = (s_candidates.selected + delta + count) % count;
#endif
}

bool voiceCandidateConfirm() {
#if CONFIG_STORYBOX_AI
    Ai::Intent intent;
    {
        std::lock_guard<std::mutex> lock(s_candidate_mutex);
        if (!s_candidates.active || s_candidates.titles.empty()) return false;
        const std::size_t at = static_cast<std::size_t>(s_candidates.selected);
        intent.type = s_candidates.type;
        intent.index = s_candidates.indices[at];
        intent.category = s_candidates.categories[at];
        intent.score = 100;
        const std::string truncated = Ai::utf8Truncate(s_candidates.titles[at], sizeof(intent.matched) - 1);
        std::memcpy(intent.matched, truncated.data(), truncated.size());
        intent.matched[truncated.size()] = '\0';
        s_candidates.active = false;
    }
    // Drop any follow-up listening session before jumping to the player page.
    if (s_conversation_active) {
        s_session.cancel();
        s_conversation_active = false;
    }
    executeVoiceIntent(intent, true);
    return true;
#else
    return false;
#endif
}

void voiceAppInit() {
#if CONFIG_STORYBOX_AI
    if (s_inited) return;
    s_inited = true;
    // Wi-Fi station (credentials from NVS; never logged).
    s_wifi_ready = s_wifi.begin() == ESP_OK;
    if (!s_wifi_ready) {
        ESP_LOGW(kTag, "Wi-Fi service unavailable");
    } else if (loadWifiCredentials(s_wifi_ssid, s_wifi_password)) {
        s_wifi_has_credentials = true;
        const esp_err_t applied = s_wifi.apply(true, false, s_wifi_ssid, s_wifi_password);
        ESP_LOGI(kTag, "Wi-Fi station configured (%u-char SSID): %s",
                 static_cast<unsigned>(s_wifi_ssid.size()), esp_err_to_name(applied));
    } else {
        ESP_LOGI(kTag, "Wi-Fi credentials not configured; use the ai route to set ssid/password");
    }
    // AT24C512C + SBAI double-slot config. Legacy boards have eeprom_address==0
    // and never touch 0x50 (their FRAM lives there).
    if (Board::active().eeprom_address == 0) {
        ESP_LOGI(kTag, "no EEPROM on %s; AI key storage disabled", Board::active().name);
    } else if (s_eeprom_device.begin(Board::sharedI2c()) == ESP_OK) {
        s_eeprom_ready = true;
        std::lock_guard<std::mutex> lock(s_config_mutex);
        s_config.load(s_eeprom_storage);
        ESP_LOGI(kTag, "AI config: %s slot=%u seq=%u configured=%d tail=%s",
                 s_config.ready() ? "valid" : "empty/default", s_config.activeSlot(),
                 static_cast<unsigned>(s_config.seq()), s_config.configured() ? 1 : 0,
                 s_config.keyTail());
    } else {
        ESP_LOGW(kTag, "EEPROM unavailable; AI key cannot be saved");
    }
    Ai::SessionHooks hooks{};
    hooks.ctx = nullptr;
    hooks.catalog_view = hookCatalog;
    hooks.gate_reason = hookGate;
    hooks.get_config = hookConfig;
    hooks.execute_tool = hookExecuteTool;
    hooks.volume = hookVolume;
    hooks.tools_enabled = hookToolsEnabled;
    hooks.resolve_followup = hookResolveFollowup;
    if (!s_session.begin(hooks)) {
        ESP_LOGE(kTag, "voice session init failed (PSRAM?)");
    }
    // The wake listener is started lazily by updateWakeStrategy() only when the
    // config flag and the power/engine policy allow it (AFE costs ~100 KB RAM).
    ESP_LOGI(kTag, "voice stack ready (build AI=1, session=%s)", s_session.busy() ? "busy" : "idle");
#endif
}

void voiceAppLoop(uint32_t now) {
#if CONFIG_STORYBOX_AI
    (void)now;
    if (!s_inited) return;
    s_worker_volume.store(clampVolume(ctx().volume));
    const VoiceGate gate = voiceGate();
    s_gate_reason.store(static_cast<uint8_t>(gate));

    // Mid-session lock/quota: abort HTTP/audio, play the local prompt, leave
    // the voice page. Fixed prompts are never billed.
    if (s_conversation_active && s_session.busy() && !s_session.promptActive() &&
        (gate == VoiceGate::ChildLock || gate == VoiceGate::TimeLimit)) {
        s_conversation_active = false;
        s_session.cancel();
        clearCandidates();
        queuePrompt(gate == VoiceGate::ChildLock ? Ai::VoicePrompt::ChildLock
                                                 : Ai::VoicePrompt::TimeLimit);
        if (topIsVoicePage()) {
            // Leaving the page calls voiceLeavePage(), which must not cancel the
            // queued prompt: clear the conversation flag first (already done).
            popPage();
        }
        ESP_LOGI(kTag, "session aborted by gate change (%d)", static_cast<int>(gate));
    }
    pollToolJob();
    Ai::SessionOutcome out;
    while (s_session.takeOutcome(&out)) handleOutcome(out);
    if (!s_session.busy() && !s_conversation_active && !s_deferred_intents.empty()) {
        executeDeferredIntents();
    }
    // Run the wake strategy after outcomes/navigation settled this frame, so a
    // button/voice session that just started or a freshly queued prompt keeps
    // the I2S engine to itself. Wake events feed the same gate-checked entry.
    updateWakeStrategy();
    if (s_wake.active() && s_wake.poll() == Voice::WakeEvent::Detected) {
        openVoiceEntry();
    }
#endif
}

const char* voiceAppHandleRequest(const cJSON* request, cJSON* data) {
#if CONFIG_STORYBOX_AI
    return handleAiRequest(request, data);
#else
    (void)request;
    (void)data;
    return "NOT_SUPPORTED";
#endif
}

}  // namespace App
