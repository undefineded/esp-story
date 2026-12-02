#pragma once
// Bird-call synthesizer player: owns the I2S output while a bird page is open.
//
// The synthesis engine (syrinx/chorus) comes from PERCH / Lyrebird; this class
// only provides the ESP-IDF audio path. The caller must stop normal playback
// first: PcmOutput owns I2S_NUM_0 exclusively.
#include <cstdint>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "pcm_output.h"

namespace Bird {

class Player {
public:
    // Slot 0 is the all-birds chorus, 1..2423 are individual species.
    int slotCount() const;
    const char* slotName(int slot) const;
    const char* englishName(int slot) const;

    bool start(int slot);
    void stop();
    bool running() const { return running_; }
    int slot() const { return slot_; }

    void setVolume(uint8_t percent);
    uint8_t volume() const { return volume_; }

    // Fraction of one 11.6 ms render block spent synthesizing, smoothed.
    float load() const { return load_; }

private:
    static void taskEntry(void* arg);
    void run();

    Audio::PcmOutput output_;
    volatile bool running_ = false;
    volatile bool stop_requested_ = false;
    volatile int slot_ = 0;
    volatile uint8_t volume_ = 40;
    volatile float load_ = 0;
    bool chorus_ready_ = false;
    TaskHandle_t task_ = nullptr;
};

Player& player();

}  // namespace Bird
