#pragma once
#include <cstddef>
#include <cstdint>
#include <mutex>

#include "driver/i2s_std.h"
#include "esp_err.h"

namespace Audio {

enum class EngineMode : uint8_t { Closed, Tx, Rx };

// Single owner of I2S_NUM_0. MAX98357A (TX) and ICS-43434 (RX) share BCLK/WS,
// so only one direction can be open at a time: Playback's PcmOutput and the
// voice stack (MicInput / TtsPlayer / VoicePrompts) take turns through here.
// Callers must quiesce the previous owner before switching (see App::stopPlayback
// and the voice worker), so an open request on a busy engine is an error rather
// than a silent takeover.
class Engine {
public:
    static Engine& instance();

    // ---- TX: interleaved stereo 16-bit; writes are chunked to one DMA
    // descriptor each, so callers may hand over any chunk size. ---------------
    esp_err_t openTx(uint32_t sample_rate, uint32_t total_frames);
    esp_err_t writeTx(const int16_t* interleaved_stereo, std::size_t frames,
                      std::size_t& frames_written, uint32_t timeout_ms);
    esp_err_t closeTx();

    // ---- RX: ICS-43434 on DIN, 32-bit slot left channel -> 16-bit mono. -------
    // The read path shifts by kRxShift, removes the DC offset with a one-pole
    // high-pass and clamps to signed 16-bit. DMA ring = dma_desc * dma_frames.
    static constexpr int kRxShift = 16;
    static constexpr std::size_t kMaxRxFramesPerRead = 480;
    esp_err_t openRx(uint32_t sample_rate = 16000, uint32_t dma_frames = 240,
                     uint32_t dma_desc = 8);
    esp_err_t readRx(int16_t* mono, std::size_t frames, std::size_t& frames_read,
                     uint32_t timeout_ms);
    esp_err_t closeRx();

    // Closes whichever direction is open.
    esp_err_t close();

    EngineMode mode() const;
    uint32_t sampleRate() const;
    uint32_t capacityFrames() const;

    Engine(const Engine&) = delete;
    Engine& operator=(const Engine&) = delete;

private:
    Engine() = default;
    esp_err_t closeTxLocked();
    esp_err_t closeRxLocked();
    mutable std::mutex mutex_;
    i2s_chan_handle_t tx_ = nullptr;
    i2s_chan_handle_t rx_ = nullptr;
    EngineMode mode_ = EngineMode::Closed;
    uint32_t rate_ = 0;
    uint32_t capacity_ = 0;
    // DC blocker state (direct form I, alpha ~= 0.995 -> ~12 Hz @ 16 kHz).
    float dc_x1_ = 0.0f;
    float dc_y1_ = 0.0f;
};

}  // namespace Audio
