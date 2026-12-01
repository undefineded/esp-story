#include "battery_monitor.h"

#include "esp_log.h"

namespace Battery {
namespace {
constexpr const char* kTag = "battery";

// The panel and the amplifier both draw pulsed current, so the raw current
// jumps by hundreds of mA between samples. Smooth voltage hard and current a
// little softer so the percentage does not flicker on the status line.
constexpr float kVoltageAlpha = 0.20f;
constexpr float kCurrentAlpha = 0.30f;
constexpr float kChargingThresholdA = 0.03f;
constexpr uint8_t kMaxFailures = 3;
}  // namespace

esp_err_t Monitor::begin(i2c_master_bus_handle_t bus, uint8_t address) {
    const esp_err_t result = ina_.begin(bus, address);
    if (result != ESP_OK) return result;
    last_ms_ = 0;
    have_sample_ = false;
    failures_ = 0;
    state_ = {};
    return ESP_OK;
}

void Monitor::poll(uint32_t now_ms) {
    if (!ina_.ready()) return;
    if (last_ms_ && now_ms - last_ms_ < kPeriodMs) return;
    last_ms_ = now_ms;

    Reading reading;
    const esp_err_t result = ina_.read(reading);
    if (result != ESP_OK) {
        if (failures_ < 255) ++failures_;
        if (failures_ >= kMaxFailures && state_.valid) {
            state_.valid = false;
            ESP_LOGW(kTag, "read failed %u times (%s); battery hidden", static_cast<unsigned>(failures_),
                     esp_err_to_name(result));
        }
        return;
    }
    failures_ = 0;

    if (!have_sample_) {
        state_.voltage_v = reading.bus_voltage_v;
        state_.current_a = reading.current_a;
        have_sample_ = true;
    } else {
        state_.voltage_v += (reading.bus_voltage_v - state_.voltage_v) * kVoltageAlpha;
        state_.current_a += (reading.current_a - state_.current_a) * kCurrentAlpha;
    }
    state_.power_w = state_.voltage_v * state_.current_a;
    state_.charging = state_.current_a > kChargingThresholdA;
    state_.percent = percentFromVoltage(state_.voltage_v);
    state_.valid = true;
}

}  // namespace Battery
