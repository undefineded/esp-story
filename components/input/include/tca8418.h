#pragma once
// Minimal TCA8418 driver for the eight discrete keys on the 2026-11-26 board.
//
// The keys are wired as independent switches to ground on ROW0..ROW4 and
// COL0..COL2, not as a scanned matrix, and INT# is not connected. The chip is
// therefore configured as 18 GPIO inputs with the internal pull-ups enabled and
// polled through GPIO_DAT_STAT1..3. A pressed key reads back as 0.
#include <cstddef>
#include <cstdint>

#include "driver/i2c_master.h"
#include "esp_err.h"

namespace Board {

class Tca8418 {
public:
    Tca8418() = default;
    Tca8418(const Tca8418&) = delete;
    Tca8418& operator=(const Tca8418&) = delete;
    ~Tca8418();

    // Adds the device to an existing bus and puts it in GPIO-input mode.
    // The bus stays owned by the caller.
    esp_err_t begin(i2c_master_bus_handle_t bus, uint8_t address, uint32_t scl_hz = 100000);

    bool ready() const { return device_ != nullptr; }

    // Raw status: bit set means the line is high (released), so callers invert.
    // rows covers ROW0..ROW7, cols covers COL0..COL7.
    esp_err_t read(uint8_t& rows, uint8_t& cols);

    void close();

private:
    esp_err_t writeRegister(uint8_t reg, uint8_t value);
    esp_err_t readRegisters(uint8_t reg, uint8_t* data, std::size_t size);

    i2c_master_dev_handle_t device_ = nullptr;
};

}  // namespace Board
