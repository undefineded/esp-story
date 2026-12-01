#pragma once
// INA226 bidirectional current/power monitor on the shared I2C bus.
//
// Wiring on the 2026-11-26 board: A0/A1 tied low (0x40), 10 mOhm shunt (R31)
// between VIN+ = BAT+ and VIN- = the battery connector. With that orientation a
// charging current flows VIN+ -> VIN-, so a positive reading means charging and
// a negative one means the device is running from the battery.
#include <cstdint>

#include "driver/i2c_master.h"
#include "esp_err.h"

namespace Battery {

struct Reading {
    float bus_voltage_v = 0;   // 1.25 mV per LSB
    float shunt_voltage_mv = 0;  // 2.5 uV per LSB, signed
    float current_a = 0;       // positive = charging
    float power_w = 0;         // positive = charging
};

class Ina226 {
public:
    Ina226() = default;
    Ina226(const Ina226&) = delete;
    Ina226& operator=(const Ina226&) = delete;
    ~Ina226();

    // Probes the ID registers, writes CONFIG and CALIBRATION. A missing or
    // mismatched chip leaves ready() false; the bus stays owned by the caller.
    esp_err_t begin(i2c_master_bus_handle_t bus, uint8_t address = 0x40,
                    float shunt_ohms = 0.01f, float max_current_a = 5.0f);
    bool ready() const { return device_ != nullptr; }
    esp_err_t read(Reading& out);

    void close();

private:
    esp_err_t write16(uint8_t reg, uint16_t value);
    esp_err_t read16(uint8_t reg, uint16_t& value);
    esp_err_t readSigned16(uint8_t reg, int16_t& value);

    i2c_master_dev_handle_t device_ = nullptr;
    float current_lsb_a_ = 0;
    float power_lsb_w_ = 0;
};

}  // namespace Battery
