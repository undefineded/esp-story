#include "sdkconfig.h"

#if CONFIG_STORYBOX_VOICE_RECORD_DIAG
#include "voice_record_probe.h"

#include <cmath>
#include <cstdio>
#include <cstring>

#include "audio_engine.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

namespace {
constexpr const char* kTag = "voice-probe";
constexpr uint32_t kSampleRate = 16000;
constexpr std::size_t kChunkFrames = 480;

void put16(uint8_t* out, uint16_t value) {
    out[0] = static_cast<uint8_t>(value & 0xFF);
    out[1] = static_cast<uint8_t>((value >> 8) & 0xFF);
}
void put32(uint8_t* out, uint32_t value) {
    out[0] = static_cast<uint8_t>(value & 0xFF);
    out[1] = static_cast<uint8_t>((value >> 8) & 0xFF);
    out[2] = static_cast<uint8_t>((value >> 16) & 0xFF);
    out[3] = static_cast<uint8_t>((value >> 24) & 0xFF);
}

void writeWavHeader(uint8_t* header, uint32_t data_bytes) {
    std::memcpy(header, "RIFF", 4);
    put32(header + 4, 36 + data_bytes);
    std::memcpy(header + 8, "WAVEfmt ", 8);
    put32(header + 16, 16);              // fmt chunk size
    put16(header + 20, 1);               // PCM
    put16(header + 22, 1);               // mono
    put32(header + 24, kSampleRate);
    put32(header + 28, kSampleRate * 2); // byte rate
    put16(header + 32, 2);               // block align
    put16(header + 34, 16);              // bits per sample
    std::memcpy(header + 36, "data", 4);
    put32(header + 40, data_bytes);
}
}  // namespace

bool runVoiceRecordProbe(uint32_t seconds) {
    if (!seconds || seconds > 30) seconds = 5;
    auto& engine = Audio::Engine::instance();
    const esp_err_t opened = engine.openRx(kSampleRate);
    if (opened != ESP_OK) {
        ESP_LOGE(kTag, "openRx failed: %s", esp_err_to_name(opened));
        return false;
    }
    const char* path = "/sdcard/voice_probe_16k.wav";
    FILE* file = std::fopen(path, "wb");
    if (!file) {
        ESP_LOGE(kTag, "cannot open %s for writing; is the SD card mounted?", path);
        engine.closeRx();
        return false;
    }
    uint8_t header[44] = {};
    writeWavHeader(header, 0);
    std::fwrite(header, 1, sizeof(header), file);

    const uint32_t target_frames = seconds * kSampleRate;
    uint32_t frames = 0;
    int32_t peak = 0;
    uint32_t clipped = 0;
    double sumsq = 0.0;
    int16_t pcm[kChunkFrames];
    const int64_t started_ms = xTaskGetTickCount() * portTICK_PERIOD_MS;
    while (frames < target_frames) {
        std::size_t want = target_frames - frames;
        if (want > kChunkFrames) want = kChunkFrames;
        std::size_t got = 0;
        const esp_err_t result = engine.readRx(pcm, want, got, 200);
        if (got) {
            for (std::size_t i = 0; i < got; ++i) {
                const int32_t v = pcm[i];
                const int32_t a = v < 0 ? -v : v;
                if (a > peak) peak = a;
                if (v >= 32767 || v <= -32768) ++clipped;
                sumsq += static_cast<double>(v) * v;
            }
            std::fwrite(pcm, sizeof(int16_t), got, file);
            frames += static_cast<uint32_t>(got);
        }
        if (result != ESP_OK) {
            ESP_LOGW(kTag, "readRx stopped at frame %u: %s", static_cast<unsigned>(frames),
                     esp_err_to_name(result));
            break;
        }
    }
    const uint32_t data_bytes = frames * 2;
    writeWavHeader(header, data_bytes);
    std::fseek(file, 0, SEEK_SET);
    std::fwrite(header, 1, sizeof(header), file);
    std::fclose(file);
    engine.closeRx();

    const double rms = frames ? std::sqrt(sumsq / frames) : 0.0;
    auto dbfs = [](double value) {
        return value > 0 ? 20.0 * std::log10(value / 32768.0) : -120.0;
    };
    const int64_t elapsed_ms = xTaskGetTickCount() * portTICK_PERIOD_MS - started_ms;
    ESP_LOGI(kTag, "saved %s: %u frames (%.1f ms audio, %lld ms wall), peak=%.1f dBFS rms=%.1f dBFS clipped=%u",
             path, static_cast<unsigned>(frames),
             static_cast<double>(frames) * 1000.0 / kSampleRate,
             static_cast<long long>(elapsed_ms), dbfs(peak), dbfs(rms),
             static_cast<unsigned>(clipped));
    ESP_LOGI(kTag, "heap: internal=%u largest=%u psram=%u",
             static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL)),
             static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL)),
             static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_SPIRAM)));
    return frames > 0;
}
#endif  // CONFIG_STORYBOX_VOICE_RECORD_DIAG
