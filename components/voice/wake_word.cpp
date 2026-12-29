#include "wake_word.h"

#include <atomic>
#include <cstring>

#include "audio_engine.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_partition.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdkconfig.h"

#if defined(CONFIG_STORYBOX_AI_WAKE_WORD) && CONFIG_STORYBOX_AI_WAKE_WORD && \
    __has_include("esp_afe_sr_iface.h") && __has_include("model_path.h") && \
    __has_include("esp_wn_iface.h")
#define STORYBOX_HAS_ESP_SR 1
extern "C" {
#include "esp_afe_config.h"
#include "esp_afe_sr_iface.h"
#include "esp_afe_sr_models.h"
#include "esp_wn_iface.h"
#include "esp_wn_models.h"
#include "model_path.h"
}
#else
#define STORYBOX_HAS_ESP_SR 0
#endif

namespace Voice {
namespace {
constexpr const char* kTag = "wake";

#if STORYBOX_HAS_ESP_SR
struct SrContext {
    std::atomic<bool> stop{false};
    std::atomic<bool> detected{false};
    std::atomic<bool> feed_done{false};
    std::atomic<bool> fetch_done{false};
    srmodel_list_t* models = nullptr;
    const esp_afe_sr_iface_t* afe = nullptr;
    esp_afe_sr_data_t* data = nullptr;
    TaskHandle_t feed_task = nullptr;
    TaskHandle_t fetch_task = nullptr;
    int chunksize = 0;
    int channels = 1;
};
SrContext s_sr;

// An erased/unrelated assets partition starts with 0xFFFFFFFF; letting
// srmodel_load() parse that as model_num would run off the partition. Only
// attempt the mmap load when the first word looks like a packed model count.
bool assetsHasModelPack() {
    const esp_partition_t* part = esp_partition_find_first(
        ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, "assets");
    if (!part) return false;
    uint8_t header[4] = {};
    if (esp_partition_read(part, 0, header, sizeof(header)) != ESP_OK) return false;
    const uint32_t count = uint32_t(header[0]) | (uint32_t(header[1]) << 8) |
                           (uint32_t(header[2]) << 16) | (uint32_t(header[3]) << 24);
    return count >= 1 && count <= 16;
}

void feedTask(void*) {
    auto& engine = Audio::Engine::instance();
    const int chunksize = s_sr.chunksize;
    const int channels = s_sr.channels > 0 ? s_sr.channels : 1;
    if (engine.openRx(16000) != ESP_OK) {
        ESP_LOGE(kTag, "openRx failed; wake word task exiting");
        s_sr.feed_done.store(true);
        vTaskDelete(nullptr);
        return;
    }
    int16_t* mono = static_cast<int16_t*>(
        heap_caps_malloc(static_cast<std::size_t>(chunksize) * sizeof(int16_t),
                         MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    int16_t* feed = static_cast<int16_t*>(
        heap_caps_malloc(static_cast<std::size_t>(chunksize) * channels * sizeof(int16_t),
                         MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!mono || !feed) {
        ESP_LOGE(kTag, "no PSRAM for wake word buffers");
        if (mono) heap_caps_free(mono);
        if (feed) heap_caps_free(feed);
        engine.closeRx();
        s_sr.feed_done.store(true);
        vTaskDelete(nullptr);
        return;
    }
    while (!s_sr.stop.load() && !s_sr.detected.load()) {
        std::size_t got = 0;
        const esp_err_t result = engine.readRx(mono, static_cast<std::size_t>(chunksize), got, 100);
        if (result != ESP_OK || got < static_cast<std::size_t>(chunksize)) {
            vTaskDelay(pdMS_TO_TICKS(2));
            continue;
        }
        // Single-microphone board: replicate mono to every AFE input channel.
        for (int c = 0; c < channels; ++c) {
            std::memcpy(feed + static_cast<std::size_t>(c) * chunksize, mono,
                        static_cast<std::size_t>(chunksize) * sizeof(int16_t));
        }
        if (s_sr.afe && s_sr.data) s_sr.afe->feed(s_sr.data, feed);
    }
    heap_caps_free(mono);
    heap_caps_free(feed);
    engine.closeRx();
    s_sr.feed_done.store(true);
    vTaskDelete(nullptr);
}

void fetchTask(void*) {
    while (!s_sr.stop.load() && !s_sr.detected.load()) {
        if (!s_sr.afe || !s_sr.data) break;
        afe_fetch_result_t* result = s_sr.afe->fetch_with_delay(s_sr.data, pdMS_TO_TICKS(100));
        if (!result) continue;
        if (result->wakeup_state == WAKENET_DETECTED) {
            ESP_LOGI(kTag, "wake word detected (index=%d)", result->wake_word_index);
            s_sr.detected.store(true);
            break;
        }
    }
    s_sr.fetch_done.store(true);
    vTaskDelete(nullptr);
}
#endif
}  // namespace

bool WakeWord::begin(const char* phrase) {
    pending_ = false;
    active_ = false;
    phrase_[0] = '\0';
    if (phrase) {
        std::strncpy(phrase_, phrase, sizeof(phrase_) - 1);
        phrase_[sizeof(phrase_) - 1] = '\0';
    }
#if STORYBOX_HAS_ESP_SR
    // 1) Standard esp-sr "model" partition (when the partition table provides one).
    // 2) Fallback: raw srmodels.bin resource pack flashed at offset 0 of the
    //    existing "assets" partition (ESP_PARTITION_SUBTYPE_ANY, no table change).
    //    esp_srmodel_init() mmaps the whole partition and reads the pack at 0.
    srmodel_list_t* models = nullptr;
    const esp_partition_t* model_part = esp_partition_find_first(
        ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, "model");
    if (model_part) models = esp_srmodel_init("model");
    if (!models && assetsHasModelPack()) models = esp_srmodel_init("assets");
    if (!models || models->num <= 0) {
        ESP_LOGW(kTag, "no esp-sr model partition (model/assets); wake word unavailable (button entry still works)");
        if (models) esp_srmodel_deinit(models);
        return false;
    }
    char* wn = esp_srmodel_filter(models, ESP_WN_PREFIX, "nihaoxiaoan");
    if (!wn) {
        ESP_LOGW(kTag, "model 'wn9_nihaoxiaoan_tts2' not found in resource pack; wake word unavailable");
        esp_srmodel_deinit(models);
        return false;
    }
    ESP_LOGI(kTag, "wake model: %s", wn);
    afe_config_t* config = afe_config_init("M", models, AFE_TYPE_SR, AFE_MODE_LOW_COST);
    if (!config) {
        esp_srmodel_deinit(models);
        return false;
    }
    config->wakenet_mode = DET_MODE_90;
    config->vad_init = false;  // wake word only; MicInput owns VAD for the utterance
    // Keep AFE work buffers out of internal RAM where possible; internal RAM is
    // the scarce resource while UI/video/playback run.
    config->memory_alloc_mode = AFE_MEMORY_ALLOC_MORE_PSRAM;
    const esp_afe_sr_iface_t* afe = esp_afe_handle_from_config(config);
    if (!afe) {
        afe_config_free(config);
        esp_srmodel_deinit(models);
        return false;
    }
    esp_afe_sr_data_t* data = afe->create_from_config(config);
    afe_config_free(config);
    if (!data) {
        esp_srmodel_deinit(models);
        return false;
    }
    s_sr.stop.store(false);
    s_sr.detected.store(false);
    s_sr.feed_done.store(false);
    s_sr.fetch_done.store(false);
    s_sr.feed_task = nullptr;
    s_sr.fetch_task = nullptr;
    s_sr.models = models;
    s_sr.afe = afe;
    s_sr.data = data;
    s_sr.chunksize = afe->get_feed_chunksize(data);
    s_sr.channels = afe->get_feed_channel_num(data);
    if (s_sr.chunksize <= 0 || s_sr.chunksize > 2048) {
        ESP_LOGE(kTag, "unexpected AFE chunksize %d", s_sr.chunksize);
        afe->destroy(data);
        esp_srmodel_deinit(models);
        return false;
    }
    active_ = true;  // set first so end() can clean up a partial start
    if (xTaskCreate(feedTask, "wake-feed", 6144, nullptr, 3, &s_sr.feed_task) != pdPASS ||
        xTaskCreate(fetchTask, "wake-fetch", 6144, nullptr, 3, &s_sr.fetch_task) != pdPASS) {
        ESP_LOGE(kTag, "cannot create wake word tasks");
        s_sr.stop.store(true);
        end();
        return false;
    }
    ESP_LOGI(kTag, "wake word '%s' ready (chunksize=%d channels=%d, partition=%s)", phrase_,
             s_sr.chunksize, s_sr.channels, models->partition ? models->partition->label : "unknown");
    return true;
#else
    ESP_LOGW(kTag, "offline wake word not enabled in this build; button entry only");
    return false;
#endif
}

void WakeWord::end() {
    pending_ = false;
#if STORYBOX_HAS_ESP_SR
    if (!active_) return;
    active_ = false;
    s_sr.stop.store(true);
    // Feed/fetch tasks poll stop every <=100 ms; wait for both to release I2S.
    for (int i = 0; i < 30 && !(s_sr.feed_done.load() && s_sr.fetch_done.load()); ++i) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    if (s_sr.data && s_sr.afe) s_sr.afe->destroy(s_sr.data);
    s_sr.data = nullptr;
    s_sr.afe = nullptr;
    if (s_sr.models) {
        esp_srmodel_deinit(s_sr.models);
        s_sr.models = nullptr;
    }
    s_sr.feed_task = nullptr;
    s_sr.fetch_task = nullptr;
#else
    active_ = false;
#endif
}

WakeEvent WakeWord::poll() {
#if STORYBOX_HAS_ESP_SR
    if (s_sr.detected.exchange(false)) {
        // Release I2S before the caller opens the conversation microphone.
        end();
        return WakeEvent::Detected;
    }
#endif
    if (pending_) {
        pending_ = false;
        return WakeEvent::Detected;
    }
    return WakeEvent::None;
}

bool WakeWord::active() const { return active_; }
const char* WakeWord::phrase() const { return phrase_; }

}  // namespace Voice
