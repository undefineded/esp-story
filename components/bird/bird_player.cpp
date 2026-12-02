#include "bird_player.h"

#include <cmath>
#include <cstddef>
#include <cstdio>

#include "bird_names_en.h"
#include "bird_names_zh.h"
#include "chorus.h"
#include "esp_err.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "syrinx.h"

namespace Bird {
namespace {

constexpr const char* kTag = "bird";

static_assert(SPECIES_ZH_COUNT == 2423, "Chinese name table must cover every species");
static_assert(SPECIES_EN_COUNT == SPECIES_ZH_COUNT, "name tables must stay aligned");

constexpr uint32_t kSampleRate = 22050;
constexpr int kBlockFrames = 256;                  // 11.6 ms at 22.05 kHz
constexpr uint32_t kRingFrames = 8 * 480;          // ~174 ms of slack
constexpr float kBlockUs = static_cast<float>(kBlockFrames) * 1e6f / kSampleRate;
constexpr float kMaxGain = 0.9f;
constexpr float kFadeStep = static_cast<float>(kBlockFrames) / (kSampleRate * 0.02f);

Player s_player;

}  // namespace

Player& player() { return s_player; }

int Player::slotCount() const { return SPECIES_ZH_COUNT + 1; }

const char* Player::slotName(int slot) const {
    if (slot <= 0) return "群鸟合唱";
    if (slot <= SPECIES_ZH_COUNT && SPECIES_ZH[slot - 1]) return SPECIES_ZH[slot - 1];
    return "未知鸟种";
}

const char* Player::englishName(int slot) const {
    if (slot <= 0) return "All birds";
    if (slot <= SPECIES_EN_COUNT && SPECIES_EN[slot - 1]) return SPECIES_EN[slot - 1];
    return "";
}

void Player::setVolume(uint8_t percent) {
    volume_ = percent > 100 ? 100 : percent;
}

bool Player::start(int slot) {
    if (running_ || task_) {
        stop();
        if (running_ || task_) {
            ESP_LOGE(kTag, "previous synth task is still busy");
            return false;
        }
    }
    if (slot < 0 || slot >= slotCount()) return false;

    if (!chorus_ready_) {
        syrinxInit(static_cast<float>(kSampleRate));
        chorusInit();
        chorus_ready_ = true;
    }

    const esp_err_t opened = output_.begin(kSampleRate, kRingFrames);
    if (opened != ESP_OK) {
        ESP_LOGE(kTag, "I2S open failed: %s", esp_err_to_name(opened));
        return false;
    }

    slot_ = slot;
    chorusSetEnabled(false);
    chorusSetSlot(slot);
    // A single species is more legible as a solo; slot 0 is the mixed chorus.
    chorusSetMode(slot == 0 ? MODE_CHORUS : MODE_SOLO);
    chorusSetEnabled(true);

    stop_requested_ = false;
    running_ = true;
    if (xTaskCreatePinnedToCore(taskEntry, "bird-synth", 8192, this, 5, &task_, 1) != pdPASS) {
        ESP_LOGE(kTag, "cannot create synth task");
        running_ = false;
        output_.stop();
        chorusSetEnabled(false);
        return false;
    }
    ESP_LOGI(kTag, "slot %d (%s)", slot, slotName(slot));
    return true;
}

void Player::stop() {
    if (!running_ && !task_) {
        output_.stop();
        return;
    }
    stop_requested_ = true;
    // A block is 11.6 ms; two fade-out blocks plus a blocking write fit easily
    // in this window. Waiting also guarantees output_.stop() does not race the
    // task's i2s_channel_write().
    for (int i = 0; i < 120 && running_; ++i) vTaskDelay(pdMS_TO_TICKS(5));
    if (running_) {
        // Do not delete the task or touch I2S while it may still be writing.
        ESP_LOGE(kTag, "synth task did not stop in 600 ms");
        return;
    }
    output_.stop();
    chorusSetEnabled(false);
    task_ = nullptr;
}

void Player::taskEntry(void* arg) { static_cast<Player*>(arg)->run(); }

void Player::run() {
    float mono[kBlockFrames];
    int16_t pcm[kBlockFrames * 2];
    float fade = 0;
    bool write_failed = false;

    while (!stop_requested_) {
        const int64_t started = esp_timer_get_time();
        chorusTick();
        syrinxRender(mono, kBlockFrames);

        fade = fminf(1.0f, fade + kFadeStep);
        const float gain = (static_cast<float>(volume_) / 100.0f) * kMaxGain * fade;
        for (int i = 0; i < kBlockFrames; ++i) {
            float sample = mono[i] * gain;
            if (sample > 1.0f) sample = 1.0f;
            else if (sample < -1.0f) sample = -1.0f;
            const int16_t value = static_cast<int16_t>(lroundf(sample * 32767.0f));
            pcm[i * 2] = value;
            pcm[i * 2 + 1] = value;
        }

        load_ = load_ * 0.9f +
                (static_cast<float>(esp_timer_get_time() - started) / kBlockUs) * 0.1f;

        std::size_t written = 0;
        if (output_.write(pcm, kBlockFrames, written, 100) != ESP_OK ||
            written != sizeof(pcm)) {
            write_failed = true;
            break;
        }
    }

    // Two short fade-out blocks so stopping the page does not click.
    if (!write_failed) {
        for (int block = 0; block < 2; ++block) {
            fade *= 0.5f;
            syrinxRender(mono, kBlockFrames);
            const float gain = (static_cast<float>(volume_) / 100.0f) * kMaxGain * fade;
            for (int i = 0; i < kBlockFrames; ++i) {
                float sample = mono[i] * gain;
                if (sample > 1.0f) sample = 1.0f;
                else if (sample < -1.0f) sample = -1.0f;
                const int16_t value = static_cast<int16_t>(lroundf(sample * 32767.0f));
                pcm[i * 2] = value;
                pcm[i * 2 + 1] = value;
            }
            std::size_t written = 0;
            if (output_.write(pcm, kBlockFrames, written, 100) != ESP_OK) break;
        }
    }

    syrinxPanic();
    chorusSetEnabled(false);
    running_ = false;
    task_ = nullptr;
    vTaskDelete(nullptr);
}

}  // namespace Bird
