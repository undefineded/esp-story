#pragma once
// Non-blocking BH1750 sampler: start a one-shot conversion, come back after the
// conversion time, then leave the sensor alone for a second. No task and no
// delay(), so it can be polled from the UI loop.
#include "bh1750.h"

namespace Sensor {

class LightMonitor {
public:
    esp_err_t begin(i2c_master_bus_handle_t bus, uint8_t address = 0x5C);
    bool present() const { return device_.ready(); }

    void poll(uint32_t now_ms);
    bool valid() const { return valid_; }
    float lux() const { return lux_; }

    static constexpr uint32_t kPeriodMs = 1000;

private:
    Bh1750 device_;
    bool measuring_ = false;
    uint32_t started_ms_ = 0;
    uint32_t last_start_ms_ = 0;
    float lux_ = 0;
    bool valid_ = false;
    uint8_t failures_ = 0;
};

}  // namespace Sensor
