#pragma once
// BH1750 ambient-light sensor on the shared I2C bus.
//
// The 2026-11-26 board pulls ADDR to 3V3, so the part answers on 0x5C. There is
// no ID register and no configuration state worth keeping: each reading is a
// one-shot high-resolution conversion followed by an automatic power-down.
#include <cstdint>

#include "driver/i2c_master.h"
#include "esp_err.h"

namespace Sensor {

class Bh1750 {
public:
    Bh1750() = default;
    Bh1750(const Bh1750&) = delete;
    Bh1750& operator=(const Bh1750&) = delete;
    ~Bh1750();

    esp_err_t begin(i2c_master_bus_handle_t bus, uint8_t address = 0x5C);
    bool ready() const { return device_ != nullptr; }

    // Power on + one-shot high-resolution conversion. Wait kConversionMs before
    // readLux(); the part powers itself down after the measurement.
    esp_err_t startMeasurement();
    esp_err_t readLux(float& lux);

    void close();

    static constexpr uint32_t kConversionMs = 180;  // datasheet max 180 ms

private:
    i2c_master_dev_handle_t device_ = nullptr;
};

}  // namespace Sensor
