#include "tts_player.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstring>

#include "audio_engine.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "pcm_gain.h"

namespace Voice {
namespace {
constexpr const char* kTag = "tts";
constexpr std::size_t kWriteChunkFrames = 480;
}

esp_err_t TtsPlayer::begin(unsigned volume) {
    stop();
    std::lock_guard<std::mutex> lock(mutex_);
    ring_ = static_cast<int16_t*>(
        heap_caps_malloc(kRingFrames * sizeof(int16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!ring_) {
        ESP_LOGE(kTag, "no PSRAM for jitter ring (%u B)",
                 static_cast<unsigned>(kRingFrames * sizeof(int16_t)));
        return ESP_ERR_NO_MEM;
    }
    const esp_err_t opened = Audio::Engine::instance().openTx(kSampleRate, 8 * 480);
    if (opened != ESP_OK) {
        ESP_LOGE(kTag, "openTx: %s", esp_err_to_name(opened));
        heap_caps_free(ring_);
        ring_ = nullptr;
        return opened;
    }
    write_ = read_ = count_ = 0;
    stop_ = false;
    eof_ = false;
    active_ = true;
    draining_ = false;
    task_done_.store(false);
    volume_ = volume > 21 ? 21 : volume;
    stats_ = {};
    if (xTaskCreateWithCaps(taskEntry, "tts-out", 8192, this, 4, &task_,
                            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        ESP_LOGE(kTag, "cannot create tts-out task");
        Audio::Engine::instance().closeTx();
        heap_caps_free(ring_);
        ring_ = nullptr;
        active_ = false;
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

bool TtsPlayer::push(const int16_t* mono, std::size_t frames) {
    if (!mono || !frames) return true;
    std::unique_lock<std::mutex> lock(mutex_);
    std::size_t offset = 0;
    while (offset < frames) {
        if (stop_ || !active_) return false;
        const std::size_t free_frames = kRingFrames - count_;
        if (!free_frames) {
            cv_.wait_for(lock, std::chrono::milliseconds(20));
            continue;
        }
        const std::size_t chunk = std::min(free_frames, frames - offset);
        const std::size_t first = std::min(chunk, kRingFrames - write_);
        std::memcpy(ring_ + write_, mono + offset, first * sizeof(int16_t));
        if (chunk > first) {
            std::memcpy(ring_, mono + offset + first, (chunk - first) * sizeof(int16_t));
        }
        write_ = (write_ + chunk) % kRingFrames;
        count_ += chunk;
        offset += chunk;
        ++stats_.pushes;
        cv_.notify_all();
    }
    return true;
}

bool TtsPlayer::finish(uint32_t timeout_ms) {
    {
        std::unique_lock<std::mutex> lock(mutex_);
        if (!active_) return false;
        eof_ = true;
        cv_.notify_all();
        draining_ = true;
        if (!cv_.wait_for(lock, std::chrono::milliseconds(timeout_ms),
                          [this] { return count_ == 0 && task_done_.load(); })) {
            ESP_LOGW(kTag, "finish timeout: %u frozen frames remain", static_cast<unsigned>(count_));
            stop_ = true;
            cv_.notify_all();
            lock.unlock();
            stop();
            return false;
        }
    }
    joinTask(500);
    {
        std::lock_guard<std::mutex> lock(mutex_);
        active_ = false;
        draining_ = false;
        eof_ = false;
        if (ring_) {
            heap_caps_free(ring_);
            ring_ = nullptr;
        }
    }
    Audio::Engine::instance().closeTx();
    return true;
}

void TtsPlayer::stop() {
    bool was_active = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        was_active = active_;
        stop_ = true;
        cv_.notify_all();
    }
    if (task_) joinTask(500);
    {
        std::lock_guard<std::mutex> lock(mutex_);
        active_ = false;
        draining_ = false;
        stop_ = false;
        eof_ = false;
        count_ = write_ = read_ = 0;
        if (ring_) {
            heap_caps_free(ring_);
            ring_ = nullptr;
        }
    }
    if (was_active) {
        Audio::Engine::instance().closeTx();
    }
}

void TtsPlayer::joinTask(uint32_t timeout_ms) {
    TaskHandle_t handle = nullptr;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        handle = task_;
    }
    if (!handle) return;
    const uint32_t deadline = static_cast<uint32_t>(esp_timer_get_time() / 1000) + timeout_ms;
    while (!task_done_.load()) {
        if (static_cast<uint32_t>(esp_timer_get_time() / 1000) > deadline) {
            ESP_LOGW(kTag, "tts-out task did not exit in %u ms", static_cast<unsigned>(timeout_ms));
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(2));
    }
    std::lock_guard<std::mutex> lock(mutex_);
    task_ = nullptr;
}

void TtsPlayer::taskEntry(void* arg) {
    static_cast<TtsPlayer*>(arg)->taskLoop();
    vTaskDelete(nullptr);
}

void TtsPlayer::taskLoop() {
    int16_t mono[kWriteChunkFrames];
    int16_t stereo[kWriteChunkFrames * 2];
    for (;;) {
        std::size_t n = 0;
        unsigned volume = 0;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            cv_.wait_for(lock, std::chrono::milliseconds(50),
                         [this] { return stop_ || count_ > 0 || (eof_ && count_ == 0); });
            if (stop_) break;
            if (count_ == 0 && eof_) break;
            if (count_ == 0) continue;
            n = std::min(count_, kWriteChunkFrames);
            const std::size_t first = std::min(n, kRingFrames - read_);
            std::memcpy(mono, ring_ + read_, first * sizeof(int16_t));
            if (n > first) std::memcpy(mono + first, ring_, (n - first) * sizeof(int16_t));
            read_ = (read_ + n) % kRingFrames;
            count_ -= n;
            volume = volume_;
            cv_.notify_all();
        }
        const int32_t gain = Audio::volumeGainQ15(volume);
        for (std::size_t i = 0; i < n; ++i) {
            const int32_t scaled = static_cast<int32_t>(mono[i]) * gain / 32768;
            const int16_t value = static_cast<int16_t>(
                std::max<int32_t>(-32768, std::min<int32_t>(32767, scaled)));
            stereo[i * 2] = value;
            stereo[i * 2 + 1] = value;
        }
        std::size_t written = 0;
        const esp_err_t result =
            Audio::Engine::instance().writeTx(stereo, n, written, 20);
        if (result != ESP_OK && result != ESP_ERR_TIMEOUT) {
            ESP_LOGW(kTag, "writeTx: %s", esp_err_to_name(result));
            break;
        }
        {
            std::lock_guard<std::mutex> lock(mutex_);
            stats_.frames_played += static_cast<uint32_t>(n);
        }
    }
    task_done_.store(true);
    std::lock_guard<std::mutex> lock(mutex_);
    cv_.notify_all();
}

TtsPlayerStats TtsPlayer::stats() {
    std::lock_guard<std::mutex> lock(mutex_);
    return stats_;
}

}  // namespace Voice
