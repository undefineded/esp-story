#include "light_monitor.h"

#include "esp_log.h"

namespace Sensor {
namespace {
constexpr const char* kTag = "light";
constexpr float kAlpha = 0.35f;
constexpr uint8_t kMaxFailures = 3;
}  // namespace

esp_err_t LightMonitor::begin(i2c_master_bus_handle_t bus, uint8_t address) {
    const esp_err_t result = device_.begin(bus, address);
    if (result != ESP_OK) return result;
    measuring_ = false;
    started_ms_ = 0;
    last_start_ms_ = 0;
    lux_ = 0;
    valid_ = false;
    failures_ = 0;
    return ESP_OK;
}

void LightMonitor::poll(uint32_t now_ms) {
    if (!device_.ready()) return;

    if (!measuring_) {
        if (last_start_ms_ && now_ms - last_start_ms_ < kPeriodMs) return;
        if (device_.startMeasurement() != ESP_OK) {
            if (failures_ < 255) ++failures_;
            last_start_ms_ = now_ms;
            return;
        }
        measuring_ = true;
        started_ms_ = now_ms;
        return;
    }

    if (now_ms - started_ms_ < Bh1750::kConversionMs) return;

    float sample = 0;
    const esp_err_t result = device_.readLux(sample);
    measuring_ = false;
    last_start_ms_ = now_ms;
    if (result != ESP_OK) {
        if (failures_ < 255) ++failures_;
        if (failures_ >= kMaxFailures && valid_) {
            valid_ = false;
            ESP_LOGW(kTag, "read failed %u times (%s); ambient light hidden", static_cast<unsigned>(failures_),
                     esp_err_to_name(result));
        }
        return;
    }
    failures_ = 0;
    lux_ = valid_ ? lux_ + (sample - lux_) * kAlpha : sample;
    valid_ = true;
}

}  // namespace Sensor
