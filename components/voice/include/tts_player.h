#pragma once
#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <mutex>

#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

namespace Voice {

struct TtsPlayerStats {
    uint32_t frames_played = 0;
    uint32_t underruns = 0;
    uint32_t pushes = 0;
};

// Streams mono 16-bit PCM at 24 kHz to the shared I2S TX (Audio::Engine) with
// a PSRAM jitter buffer and a dedicated drain task, so HTTP chunk arrival
// jitter does not turn into audible underruns. push() blocks while the ring is
// full, which is the backpressure that slows the HTTP reader in weak networks.
// Volume goes through the same Audio::applyGain curve as playback and is
// expected to be pre-clamped by App::clampVolume().
class TtsPlayer {
public:
    static constexpr uint32_t kSampleRate = 24000;
    static constexpr std::size_t kRingFrames = 24000;  // 1.0 s slack

    esp_err_t begin(unsigned volume);
    bool push(const int16_t* mono, std::size_t frames);
    // Marks end of stream, waits for the ring to drain, then closes TX.
    bool finish(uint32_t timeout_ms = 15000);
    // Aborts immediately, discards buffered audio and closes TX.
    void stop();
    bool active() const { return active_; }
    TtsPlayerStats stats();
    bool draining() const { return draining_; }

private:
    static void taskEntry(void* arg);
    void taskLoop();
    void joinTask(uint32_t timeout_ms);
    int16_t* ring_ = nullptr;
    std::size_t write_ = 0, read_ = 0, count_ = 0;
    std::mutex mutex_;
    std::condition_variable cv_;
    TaskHandle_t task_ = nullptr;
    bool stop_ = false, eof_ = false, active_ = false, draining_ = false;
    std::atomic<bool> task_done_{false};
    unsigned volume_ = 4;
    TtsPlayerStats stats_{};
};

}  // namespace Voice
