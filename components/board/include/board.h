#pragma once
#include <cstdint>

#include "board_profile.h"
#include "esp_err.h"

namespace Board {

// Board selected at compile time (CONFIG_STORYBOX_BOARD_*). Never returns a
// pointer into a temporary: the profiles are constexpr objects.
const Profile& active();

// Raises the switched 3V3 rail (U10 EN) and waits for it to settle. Must run
// before the panel, SD card, microphone or any I2C device is touched; on the new
// board those are all powered from that rail.
esp_err_t powerAcquire();

// Drops the switched rail. Callers must already have muted the amplifier,
// stopped the panel and quiesced I2C traffic.
void powerRelease();

bool powerEnabled();

// MAX98357A SD_MODE. High enables the amplifier; the board pulls it low with
// 10 k so the speaker stays silent until playback actually starts.
esp_err_t setAmplifierEnabled(bool enabled);

}  // namespace Board
