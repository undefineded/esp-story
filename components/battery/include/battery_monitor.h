#pragma once
// Periodic INA226 sampling with light smoothing. Runs on the caller's task:
// poll() never blocks longer than one I2C transaction and returns immediately
// when the 2 s window has not elapsed.
#include "battery_curve.h"
#include "ina226.h"

namespace Battery {

struct Snapshot {
    bool valid = false;
    bool charging = false;
    float voltage_v = 0;
    float current_a = 0;  // positive = charging
    float power_w = 0;    // positive = charging
    uint8_t percent = 0;
};

class Monitor {
public:
    esp_err_t begin(i2c_master_bus_handle_t bus, uint8_t address = 0x40);
    bool present() const { return ina_.ready(); }

    // Call every UI frame; reads at most every kPeriodMs.
    void poll(uint32_t now_ms);
    Snapshot snapshot() const { return state_; }

    static constexpr uint32_t kPeriodMs = 2000;

private:
    Ina226 ina_;
    Snapshot state_;
    uint32_t last_ms_ = 0;
    bool have_sample_ = false;
    uint8_t failures_ = 0;
};

}  // namespace Battery
