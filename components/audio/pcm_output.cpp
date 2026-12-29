#include "pcm_output.h"
#include <algorithm>
#include <limits>
#include "audio_engine.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
namespace Audio {
namespace {
constexpr const char* kTag = "pcm";

#if CONFIG_STORYBOX_VIDEO_DIAG
// Diagnostic counters: how long a caller is parked inside write(), and whether
// the producer still delivers real-time audio. A healthy pipeline blocks on
// backpressure (blocked == calls, realtime ~100%); a starved one barely blocks
// at all and falls below 100% (see docs/ram-and-video-fps-log.md).
uint32_t s_calls = 0, s_blocked = 0, s_block_max_us = 0;
uint64_t s_block_total_us = 0;
uint64_t s_frames = 0;
int64_t s_report_us = 0;
constexpr int64_t kBlockUs = 2000;      // below this a write did not wait
constexpr int64_t kReportUs = 2000000;  // 2 s summary

void account(int64_t elapsed_us, std::size_t frames, uint32_t rate) {
    ++s_calls;
    s_frames += frames;
    if (elapsed_us >= kBlockUs) {
        ++s_blocked;
        s_block_total_us += static_cast<uint64_t>(elapsed_us);
        if (elapsed_us > s_block_max_us) s_block_max_us = static_cast<uint32_t>(elapsed_us);
    }
    const int64_t now = esp_timer_get_time();
    if (!s_report_us) { s_report_us = now; return; }
    if (now - s_report_us < kReportUs) return;
    if (s_calls) {
        // realtime = delivered audio seconds / wall seconds. Below ~95% the
        // pipeline is starving the I2S ring, which is what a "stutter" sounds
        // like: auto_clear fills the gaps with silence.
        const auto window_us = static_cast<uint64_t>(now - s_report_us);
        const auto audio_us = rate ? s_frames * 1000000ULL / rate : 0ULL;
        ESP_LOGI(kTag, "write calls=%u blocked=%u avg=%ums max=%ums frames=%llu realtime=%llu%%",
                 static_cast<unsigned>(s_calls), static_cast<unsigned>(s_blocked),
                 static_cast<unsigned>(s_blocked ? s_block_total_us / s_blocked / 1000 : 0),
                 static_cast<unsigned>(s_block_max_us / 1000),
                 static_cast<unsigned long long>(s_frames),
                 static_cast<unsigned long long>(window_us ? audio_us * 100 / window_us : 0));
    }
    s_calls = s_blocked = s_block_max_us = 0;
    s_block_total_us = 0;
    s_frames = 0;
    s_report_us = now;
}

struct WriteTimer {
    int64_t started = esp_timer_get_time();
    const std::size_t& bytes;
    uint32_t rate = 0;
    ~WriteTimer() { account(esp_timer_get_time() - started, bytes / 4, rate); }
};
#endif  // CONFIG_STORYBOX_VIDEO_DIAG
}
PcmOutput::~PcmOutput() { stop(); }
esp_err_t PcmOutput::begin(uint32_t sample_rate, uint32_t total_frames) {
    if (channel_owned_) {
        // A channel left behind by a stop() the driver refused would make every
        // later request fail with INVALID_STATE for the rest of the boot, so try
        // the teardown once more before reporting the port as busy.
        ESP_LOGW(kTag, "begin: channel still open, retrying stop");
        stop();
        if (channel_owned_) {
            ESP_LOGE(kTag, "begin: I2S port still owned; playback needs a reboot");
            return ESP_ERR_INVALID_STATE;
        }
    }
    esp_err_t result = Engine::instance().openTx(sample_rate, total_frames);
    // While the offline wake listener owns I2S RX, the UI stops it on the next
    // frame (<=20 ms) and the AFE teardown may take another ~100-300 ms. Retry
    // briefly instead of failing the very first track/segment of a session.
    for (int attempt = 0;
         result == ESP_ERR_INVALID_STATE && attempt < 50 &&
         Engine::instance().mode() == EngineMode::Rx;
         ++attempt) {
        vTaskDelay(pdMS_TO_TICKS(10));
        result = Engine::instance().openTx(sample_rate, total_frames);
    }
    if (result != ESP_OK) return result;
    channel_owned_ = true;
    capacity_ = total_frames;
    rate_ = sample_rate;
    enabled_ = true;
#if CONFIG_STORYBOX_VIDEO_DIAG
    // A new playback session must not inherit the previous window, otherwise the
    // first report after a clip switch shows a gap from before the switch.
    s_calls = s_blocked = s_block_max_us = 0;
    s_block_total_us = 0;
    s_frames = 0;
    s_report_us = 0;
#endif
    return ESP_OK;
}
esp_err_t PcmOutput::write(const int16_t* samples, std::size_t frames,
                         std::size_t& written, uint32_t timeout_ms) {
#if CONFIG_STORYBOX_VIDEO_DIAG
    WriteTimer timer{esp_timer_get_time(), written, rate_};
#endif
    written = 0;
    if (!enabled_) return ESP_ERR_INVALID_STATE;
    if ((!samples && frames) || frames > std::numeric_limits<std::size_t>::max() / 4)
        return ESP_ERR_INVALID_ARG;
    if (!frames) return ESP_OK;
    std::size_t frames_written = 0;
    const auto result = Engine::instance().writeTx(samples, frames, frames_written, timeout_ms);
    written = frames_written * 4;
    if (result != ESP_OK) return result;
    if (frames_written < frames) return ESP_ERR_TIMEOUT;
    return ESP_OK;
}
esp_err_t PcmOutput::stop() {
    if (!channel_owned_) {
        rate_ = 0;
        capacity_ = 0;
        enabled_ = false;
        return ESP_OK;
    }
    enabled_ = false;
    const auto result = Engine::instance().closeTx();
    if (result == ESP_OK) {
        channel_owned_ = false;
        capacity_ = 0;
        rate_ = 0;
    } else {
        ESP_LOGE(kTag, "i2s close: %s", esp_err_to_name(result));
    }
    return result;
}
}
