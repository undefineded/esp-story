#pragma once
// IP5306-I2C charger configuration and status.
//
// The 2026-11-26 board fits the customized IP5306_I2C variant: pin 2/3 (LED1/
// LED2 on the standard part) become SDA/SCL through R3/R16, and the chip answers
// on 7-bit address 0x75. Its registers are volatile - a power cycle restores the
// defaults - so the charge profile has to be written on every boot.
//
// Register map: Injoinic "IP5306 寄存器文档" V1.21.
//   0x20 Charger_CTL0  bits1:0 charge-full stop threshold (manual: use 01 or 00)
//   0x21 Charger_CTL1  bits7:6 termination current, bits4:2 VOUT charge loop
//   0x22 Charger_CTL2  bits3:2 cell voltage, bits1:0 CV boost
//   0x24 CHG_DIG_CTL0  bits4:0 VIN-side charge current (read only here)
//   0x70 / 0x71 / 0x72 status: charging / full / light load
//   0x77 key event flags (write 1 to clear)
#include <cstdint>

#include "driver/i2c_master.h"
#include "esp_err.h"

namespace Power {

struct Ip5306Settings {
    uint8_t ctl0 = 0;  // 0x20
    uint8_t ctl1 = 0;  // 0x21
    uint8_t ctl2 = 0;  // 0x22
};

struct Ip5306Status {
    bool charging = false;    // 0x70 bit3: charge enabled
    bool full = false;        // 0x71 bit3: charge complete
    bool light_load = false;  // 0x72 bit2: output load below threshold
    uint8_t key_flags = 0;    // 0x77 bits2:0: double / long / short press seen
};

class Ip5306 {
public:
    Ip5306() = default;
    Ip5306(const Ip5306&) = delete;
    Ip5306& operator=(const Ip5306&) = delete;
    ~Ip5306();

    // Probe 0x75 and add it to the shared bus. There is no ID register; a
    // successful probe is the only presence check this part offers.
    esp_err_t begin(i2c_master_bus_handle_t bus, uint8_t address = 0x75);
    bool ready() const { return device_ != nullptr; }

    // Charge ceiling used by the current build. The cell is a 4.4 V semi-solid
    // type, but the ceiling is deliberately held at 4.35 V (+14 mV CV boost,
    // so 4.364 V) for cycle life, and the full-stop threshold follows the
    // manual's 01 recommendation (4.32 V) rather than the 10 reset value.
    // Reserved bits are preserved with read-modify-write.
    esp_err_t configure4350();
    // Same profile at the cell's nominal 4.4 V, kept for comparison builds.
    esp_err_t configure4400();

    // Same as above for a cell whose charge cutoff is one of 4.2/4.3/4.35/4.4 V.
    // Returns ESP_ERR_NOT_SUPPORTED for any other voltage.
    esp_err_t configure(float cutoff_v);

    esp_err_t readStatus(Ip5306Status& out);
    esp_err_t readSettings(Ip5306Settings& out);
    esp_err_t readRegister(uint8_t reg, uint8_t& value);
    esp_err_t writeRegister(uint8_t reg, uint8_t value);

    void close();

private:
    esp_err_t update(uint8_t reg, uint8_t mask, uint8_t value);

    i2c_master_dev_handle_t device_ = nullptr;
};

}  // namespace Power
