#include "pcm_output.h"
#include <algorithm>
#include <limits>
#include "board.h"
#include "esp_log.h"
#include "esp_timer.h"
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
    if (channel_) {
        // A channel left behind by a stop() the driver refused would make every
        // later request fail with INVALID_STATE for the rest of the boot, so try
        // the teardown once more before reporting the port as busy.
        ESP_LOGW(kTag, "begin: channel still open, retrying stop");
        stop();
        if (channel_) {
            ESP_LOGE(kTag, "begin: I2S port still owned; playback needs a reboot");
            return ESP_ERR_INVALID_STATE;
        }
    }
    if (sample_rate < 8000 || sample_rate > 48000) return ESP_ERR_INVALID_ARG;
    if (total_frames < kChunkFrames || total_frames % kChunkFrames) return ESP_ERR_INVALID_ARG;
    i2s_chan_config_t channel = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    channel.auto_clear = true;
    channel.dma_desc_num = total_frames / kChunkFrames;
    channel.dma_frame_num = kChunkFrames;
    auto result = i2s_new_channel(&channel, &channel_, nullptr);
    if (result != ESP_OK) {
        ESP_LOGE(kTag, "i2s_new_channel: %s (desc=%u frames=%u)",
                 esp_err_to_name(result), (unsigned)channel.dma_desc_num,
                 (unsigned)channel.dma_frame_num);
        return result;
    }
    i2s_std_config_t config{};
    config.clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(sample_rate);
    config.slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO);
    const Board::Pins& pins = *Board::active().pins;
    config.gpio_cfg.mclk = I2S_GPIO_UNUSED;
    config.gpio_cfg.bclk = static_cast<gpio_num_t>(pins.i2s_bclk);
    config.gpio_cfg.ws = static_cast<gpio_num_t>(pins.i2s_ws);
    config.gpio_cfg.dout = static_cast<gpio_num_t>(pins.i2s_dout);
    // RX (ICS-43434) is not opened yet: the microphone joins when AudioEngine
    // owns both directions, not with a second channel on I2S_NUM_0.
    config.gpio_cfg.din = I2S_GPIO_UNUSED;
    result = i2s_channel_init_std_mode(channel_, &config);
    // SD_MODE is pulled low on the board; raise it only now, so the amplifier
    // cannot pop while the channel is still being configured.
    if (result == ESP_OK) result = Board::setAmplifierEnabled(true);
    if (result == ESP_OK) result = i2s_channel_enable(channel_);
    if (result != ESP_OK) {
        ESP_LOGE(kTag, "i2s setup: %s", esp_err_to_name(result));
        Board::setAmplifierEnabled(false);
        i2s_del_channel(channel_);
        channel_ = nullptr;
        return result;
    }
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
    // One descriptor per call. A chunk larger than the ring makes every write wait
    // for the whole chunk to drain, which folds decode time into the audio clock;
    // callers keep partial progress so a timeout is retried with the remainder.
    std::size_t sent = 0;
    while (sent < frames) {
        const std::size_t chunk = std::min<std::size_t>(frames - sent, kChunkFrames);
        std::size_t done = 0;
        const auto result = i2s_channel_write(channel_, samples + sent * 2, chunk * 4,
                                              &done, timeout_ms);
        sent += done / 4;
        written = sent * 4;
        if (result != ESP_OK) return result;
        if (!done) return ESP_ERR_TIMEOUT;
    }
    return ESP_OK;
}
esp_err_t PcmOutput::stop() {
    if (!channel_) {
        Board::setAmplifierEnabled(false);
        return ESP_OK;
    }
    if (enabled_) {
        const auto result = i2s_channel_disable(channel_);
        // INVALID_STATE means the channel is not running any more: refusing to
        // delete it there is what used to leak the I2S port until a reboot.
        if (result != ESP_OK && result != ESP_ERR_INVALID_STATE) {
            ESP_LOGE(kTag, "i2s disable: %s", esp_err_to_name(result));
            return result;
        }
        enabled_ = false;
    }
    const auto result = i2s_del_channel(channel_);
    if (result == ESP_OK) {
        channel_ = nullptr;
        capacity_ = 0;
    } else {
        ESP_LOGE(kTag, "i2s delete: %s", esp_err_to_name(result));
    }
    // Mute after the channel is gone: cutting SD_MODE mid-waveform is audible.
    Board::setAmplifierEnabled(false);
    return result;
}
}
