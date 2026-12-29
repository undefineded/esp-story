#include "mic_input.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "audio_engine.h"
#include "esp_log.h"
#include "esp_timer.h"

namespace Voice {
namespace {
constexpr const char* kTag = "mic";
constexpr std::size_t kFrameFrames = 320;  // 20 ms at 16 kHz
constexpr std::size_t kFrameMs = 20;
}

RecordResult MicInput::record(const RecordRequest& request) {
    RecordResult result{};
    if (!request.buffer || !request.capacity_frames) return result;
    auto& engine = Audio::Engine::instance();
    const esp_err_t opened = engine.openRx(kSampleRate);
    if (opened != ESP_OK) {
        ESP_LOGW(kTag, "openRx failed: %s", esp_err_to_name(opened));
        return result;
    }

    const std::size_t max_frames = std::min<std::size_t>(
        request.capacity_frames, (request.max_ms ? request.max_ms : 15000) * kSampleRate / 1000);
    const std::size_t max_chunks = max_frames / kFrameFrames;
    const std::size_t pre_roll_chunks = (request.pre_roll_ms * kSampleRate / 1000) / kFrameFrames;
    const std::size_t min_chunks = std::max<std::size_t>(
        std::size_t{2}, (request.min_ms * kSampleRate / 1000) / kFrameFrames);
    const std::size_t tail_chunks = std::max<std::size_t>(
        std::size_t{5}, (request.tail_silence_ms * kSampleRate / 1000) / kFrameFrames);

    int16_t frame[kFrameFrames];
    std::size_t chunks = 0;
    std::size_t speech_start_chunk = 0;
    bool speech_started = false;
    int consecutive_loud = 0;
    int noise_floor = -1;
    int threshold = 180;
    std::size_t silent_chunks = 0;
    bool truncated = false;
    bool canceled = false;
    bool stopped_by_user = false;

    while (chunks < max_chunks) {
        if (request.cancel && request.cancel->load()) {
            canceled = true;
            break;
        }
        std::size_t got = 0;
        const esp_err_t read = engine.readRx(frame, kFrameFrames, got, 100);
        if (read != ESP_OK) {
            ESP_LOGW(kTag, "readRx: %s", esp_err_to_name(read));
            break;
        }
        if (got < kFrameFrames) continue;

        double sumsq = 0.0;
        for (std::size_t i = 0; i < kFrameFrames; ++i) {
            const int v = frame[i];
            sumsq += static_cast<double>(v) * v;
            const int a = v < 0 ? -v : v;
            if (a > result.peak) result.peak = a;
        }
        const int rms = static_cast<int>(std::sqrt(sumsq / kFrameFrames));

        if (!speech_started) {
            // Calibrate on quiet frames; a loud first frame must not raise it.
            if (noise_floor < 0) noise_floor = rms;
            else if (rms < noise_floor) noise_floor = rms;
            const int floored = std::max(noise_floor * 5 / 2, 120);
            threshold = std::max(180, floored);
            if (rms > threshold) {
                if (++consecutive_loud >= 2) {
                    speech_started = true;
                    speech_start_chunk = chunks >= 1 ? chunks - 1 : 0;
                }
            } else {
                consecutive_loud = 0;
            }
        } else {
            if (rms < threshold / 2) ++silent_chunks;
            else silent_chunks = 0;
        }

        std::memcpy(request.buffer + chunks * kFrameFrames, frame,
                    kFrameFrames * sizeof(int16_t));
        ++chunks;

        if (speech_started && silent_chunks >= tail_chunks) break;
        if (chunks >= max_chunks) truncated = true;
        if (request.stop && request.stop->load() && chunks >= min_chunks) {
            stopped_by_user = true;
            break;
        }
    }
    engine.closeRx();
    result.noise_rms = noise_floor < 0 ? 0 : noise_floor;
    result.truncated = truncated;

    if (canceled) {
        result.canceled = true;
        return result;
    }
    if (!speech_started) {
        result.no_speech = true;
        result.frames = chunks * kFrameFrames;
        return result;
    }
    if (chunks < min_chunks && !stopped_by_user) {
        result.no_speech = true;
        result.frames = chunks * kFrameFrames;
        return result;
    }

    std::size_t keep_from = 0;
    if (speech_start_chunk > pre_roll_chunks) keep_from = speech_start_chunk - pre_roll_chunks;
    std::size_t frames = chunks * kFrameFrames;
    if (keep_from) {
        const std::size_t drop = keep_from * kFrameFrames;
        std::memmove(request.buffer, request.buffer + drop, (frames - drop) * sizeof(int16_t));
        frames -= drop;
    }
    result.frames = frames;
    result.speech_end_ms = static_cast<uint32_t>(frames * 1000 / kSampleRate);
    result.ok = true;
    ESP_LOGI(kTag, "captured %.2f s (peak=%d noise=%d threshold=%d)", frames / 16000.0,
             result.peak, result.noise_rms, threshold);
    return result;
}

}  // namespace Voice
