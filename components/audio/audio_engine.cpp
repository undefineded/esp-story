#include "audio_engine.h"

#include <algorithm>
#include <cstring>
#include <limits>

#include "board.h"
#include "esp_log.h"
#include "esp_timer.h"

namespace Audio {
namespace {
constexpr const char* kTag = "audio-engine";
constexpr uint32_t kTxChunkFrames = 480;
constexpr float kDcAlpha = 0.995f;
}  // namespace

Engine& Engine::instance() {
    static Engine engine;
    return engine;
}

EngineMode Engine::mode() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return mode_;
}

uint32_t Engine::sampleRate() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return rate_;
}

uint32_t Engine::capacityFrames() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return capacity_;
}

esp_err_t Engine::openTx(uint32_t sample_rate, uint32_t total_frames) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (mode_ != EngineMode::Closed) return ESP_ERR_INVALID_STATE;
    if (sample_rate < 8000 || sample_rate > 48000) return ESP_ERR_INVALID_ARG;
    if (total_frames < kTxChunkFrames || total_frames % kTxChunkFrames) return ESP_ERR_INVALID_ARG;

    i2s_chan_config_t channel = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    channel.auto_clear = true;
    channel.dma_desc_num = total_frames / kTxChunkFrames;
    channel.dma_frame_num = kTxChunkFrames;
    i2s_chan_handle_t tx = nullptr;
    esp_err_t result = i2s_new_channel(&channel, &tx, nullptr);
    if (result != ESP_OK) {
        ESP_LOGE(kTag, "tx i2s_new_channel: %s (desc=%u frames=%u)", esp_err_to_name(result),
                 (unsigned)channel.dma_desc_num, (unsigned)channel.dma_frame_num);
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
    config.gpio_cfg.din = I2S_GPIO_UNUSED;
    result = i2s_channel_init_std_mode(tx, &config);
    // Raise SD_MODE only after the channel is configured so the amplifier
    // cannot pop while the clock is still settling.
    if (result == ESP_OK) result = Board::setAmplifierEnabled(true);
    if (result == ESP_OK) result = i2s_channel_enable(tx);
    if (result != ESP_OK) {
        ESP_LOGE(kTag, "tx setup: %s", esp_err_to_name(result));
        Board::setAmplifierEnabled(false);
        i2s_del_channel(tx);
        return result;
    }
    tx_ = tx;
    mode_ = EngineMode::Tx;
    rate_ = sample_rate;
    capacity_ = total_frames;
    return ESP_OK;
}

esp_err_t Engine::writeTx(const int16_t* interleaved_stereo, std::size_t frames,
                          std::size_t& frames_written, uint32_t timeout_ms) {
    std::lock_guard<std::mutex> lock(mutex_);
    frames_written = 0;
    if (mode_ != EngineMode::Tx || !tx_) return ESP_ERR_INVALID_STATE;
    if ((!interleaved_stereo && frames) || frames > std::numeric_limits<std::size_t>::max() / 4)
        return ESP_ERR_INVALID_ARG;
    std::size_t sent = 0;
    while (sent < frames) {
        const std::size_t chunk = std::min<std::size_t>(frames - sent, kTxChunkFrames);
        std::size_t bytes = 0;
        const esp_err_t result = i2s_channel_write(tx_, interleaved_stereo + sent * 2, chunk * 4,
                                                   &bytes, timeout_ms);
        sent += bytes / 4;
        frames_written = sent;
        if (result != ESP_OK) return result;
        if (!bytes) return ESP_ERR_TIMEOUT;
    }
    return ESP_OK;
}

esp_err_t Engine::closeTxLocked() {
    if (!tx_) {
        Board::setAmplifierEnabled(false);
        if (mode_ == EngineMode::Tx) mode_ = EngineMode::Closed;
        return ESP_OK;
    }
    esp_err_t result = ESP_OK;
    const esp_err_t disabled = i2s_channel_disable(tx_);
    if (disabled != ESP_OK && disabled != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(kTag, "tx disable: %s", esp_err_to_name(disabled));
    }
    const esp_err_t deleted = i2s_del_channel(tx_);
    if (deleted == ESP_OK) {
        tx_ = nullptr;
    } else {
        ESP_LOGE(kTag, "tx delete: %s", esp_err_to_name(deleted));
        result = deleted;
    }
    // Mute only after the channel is gone: cutting SD_MODE mid-waveform is audible.
    Board::setAmplifierEnabled(false);
    if (!tx_) {
        if (!rx_) mode_ = EngineMode::Closed;
        rate_ = rx_ ? rate_ : 0;
        capacity_ = rx_ ? capacity_ : 0;
    }
    return result;
}

esp_err_t Engine::closeTx() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (mode_ != EngineMode::Tx) return ESP_OK;
    return closeTxLocked();
}

esp_err_t Engine::openRx(uint32_t sample_rate, uint32_t dma_frames, uint32_t dma_desc) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (mode_ != EngineMode::Closed) return ESP_ERR_INVALID_STATE;
    if (sample_rate != 16000) return ESP_ERR_INVALID_ARG;
    if (dma_frames == 0 || dma_desc == 0 || dma_frames > kMaxRxFramesPerRead * 4) return ESP_ERR_INVALID_ARG;
    // The microphone shares BCLK/WS with the amplifier; keep SD_MODE low.
    Board::setAmplifierEnabled(false);

    i2s_chan_config_t channel = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    channel.auto_clear = true;
    channel.dma_desc_num = dma_desc;
    channel.dma_frame_num = dma_frames;
    i2s_chan_handle_t rx = nullptr;
    esp_err_t result = i2s_new_channel(&channel, nullptr, &rx);
    if (result != ESP_OK) {
        ESP_LOGE(kTag, "rx i2s_new_channel: %s (desc=%u frames=%u)", esp_err_to_name(result),
                 (unsigned)dma_desc, (unsigned)dma_frames);
        return result;
    }
    i2s_std_config_t config{};
    config.clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(sample_rate);
    // ICS-43434 outputs 24-bit left-justified data; read it in a 32-bit mono
    // slot on the left channel and shift down to 16-bit in readRx().
    config.slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_32BIT, I2S_SLOT_MODE_MONO);
    config.slot_cfg.slot_mask = I2S_STD_SLOT_LEFT;
    const Board::Pins& pins = *Board::active().pins;
    config.gpio_cfg.mclk = I2S_GPIO_UNUSED;
    config.gpio_cfg.bclk = static_cast<gpio_num_t>(pins.i2s_bclk);
    config.gpio_cfg.ws = static_cast<gpio_num_t>(pins.i2s_ws);
    config.gpio_cfg.dout = I2S_GPIO_UNUSED;
    config.gpio_cfg.din = static_cast<gpio_num_t>(pins.i2s_din);
    if (pins.i2s_din < 0) {
        i2s_del_channel(rx);
        return ESP_ERR_NOT_SUPPORTED;
    }
    result = i2s_channel_init_std_mode(rx, &config);
    if (result == ESP_OK) result = i2s_channel_enable(rx);
    if (result != ESP_OK) {
        ESP_LOGE(kTag, "rx setup: %s", esp_err_to_name(result));
        i2s_del_channel(rx);
        return result;
    }
    rx_ = rx;
    mode_ = EngineMode::Rx;
    rate_ = sample_rate;
    capacity_ = dma_frames * dma_desc;
    dc_x1_ = 0.0f;
    dc_y1_ = 0.0f;
    return ESP_OK;
}

esp_err_t Engine::readRx(int16_t* mono, std::size_t frames, std::size_t& frames_read,
                         uint32_t timeout_ms) {
    frames_read = 0;
    if (!mono && frames) return ESP_ERR_INVALID_ARG;
    if (!frames) return ESP_OK;
    // Keep the lock only around the driver call through a small chunk loop:
    // a blocking read holds the mutex at most timeout_ms, which bounds how long
    // a concurrent close() waits.
    std::lock_guard<std::mutex> lock(mutex_);
    if (mode_ != EngineMode::Rx || !rx_) return ESP_ERR_INVALID_STATE;
    int32_t raw[kMaxRxFramesPerRead];
    std::size_t done = 0;
    while (done < frames) {
        const std::size_t want = std::min(frames - done, kMaxRxFramesPerRead);
        std::size_t bytes = 0;
        const esp_err_t result =
            i2s_channel_read(rx_, raw, want * sizeof(int32_t), &bytes, timeout_ms);
        const std::size_t got = bytes / sizeof(int32_t);
        for (std::size_t i = 0; i < got; ++i) {
            // Shift-first then DC-block: remove the 24-bit bias before clamping.
            const int32_t shifted = raw[i] >> kRxShift;
            const float x = static_cast<float>(shifted);
            // y[n] = x[n] - x[n-1] + alpha * y[n-1]
            const float y = x - dc_x1_ + kDcAlpha * dc_y1_;
            dc_x1_ = x;
            dc_y1_ = y;
            const float clamped = std::max(-32768.0f, std::min(32767.0f, y));
            mono[done + i] = static_cast<int16_t>(clamped);
        }
        done += got;
        frames_read = done;
        if (result != ESP_OK) return result;
        if (!got) return ESP_ERR_TIMEOUT;
    }
    return ESP_OK;
}

esp_err_t Engine::closeRxLocked() {
    if (!rx_) {
        if (mode_ == EngineMode::Rx) mode_ = EngineMode::Closed;
        return ESP_OK;
    }
    esp_err_t result = ESP_OK;
    const esp_err_t disabled = i2s_channel_disable(rx_);
    if (disabled != ESP_OK && disabled != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(kTag, "rx disable: %s", esp_err_to_name(disabled));
    }
    const esp_err_t deleted = i2s_del_channel(rx_);
    if (deleted == ESP_OK) {
        rx_ = nullptr;
    } else {
        ESP_LOGE(kTag, "rx delete: %s", esp_err_to_name(deleted));
        result = deleted;
    }
    if (!rx_) {
        if (!tx_) mode_ = EngineMode::Closed;
        rate_ = tx_ ? rate_ : 0;
        capacity_ = tx_ ? capacity_ : 0;
    }
    return result;
}

esp_err_t Engine::closeRx() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (mode_ != EngineMode::Rx) return ESP_OK;
    return closeRxLocked();
}

esp_err_t Engine::close() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (mode_ == EngineMode::Tx) return closeTxLocked();
    if (mode_ == EngineMode::Rx) return closeRxLocked();
    return ESP_OK;
}

}  // namespace Audio
