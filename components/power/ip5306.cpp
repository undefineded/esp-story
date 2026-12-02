#include "ip5306.h"

#include <cmath>

#include "esp_log.h"

namespace Power {
namespace {

constexpr const char* kTag = "ip5306";
constexpr int kI2cTimeoutMs = 50;

constexpr uint8_t kRegCtl0 = 0x20;
constexpr uint8_t kRegCtl1 = 0x21;
constexpr uint8_t kRegCtl2 = 0x22;
constexpr uint8_t kRegStatus0 = 0x70;
constexpr uint8_t kRegStatus1 = 0x71;
constexpr uint8_t kRegStatus2 = 0x72;
constexpr uint8_t kRegKeyFlags = 0x77;

// 0x21 bits7:6 termination current (00 = 200 mA, 01 = 400 mA reset),
// bits4:2 VOUT charge loop (111 = 4.8 V). A running device loads the 5V rail,
// so the highest loop keeps the system alive before the battery.
constexpr uint8_t kCtl1Value = (0 << 6) | (7 << 2);  // 0x1C
constexpr uint8_t kCtl1Mask = 0xC0 | 0x1C;

struct CellProfile {
    float cutoff_v;
    float stop_v;
    uint8_t voltage_code;  // 0x22 bits3:2: 00 4.2, 01 4.3, 10 4.35, 11 4.4
    uint8_t boost_code;    // 0x22 bits1:0: 11 +42 mV, 10 +28, 01 +14, 00 off
    uint8_t stop_code;     // 0x20 bits1:0: 11 .. 00, around 20 mV below target
};

// The datasheet recommends +14 mV CV boost for 4.30/4.35/4.4 V cells and
// +28 mV for 4.2 V. The full-stop code 10 keeps ~20 mV of headroom below the
// nominal cutoff (4.185/4.29/4.335/4.38 V, 15-20 mV), a compromise between the
// recommended conservative 01/00 codes and full capacity.
constexpr CellProfile kCells[] = {
    {4.20f, 4.185f, 0b00, 0b10, 0b10},
    {4.30f, 4.290f, 0b01, 0b01, 0b10},
    {4.35f, 4.335f, 0b10, 0b01, 0b10},
    {4.40f, 4.380f, 0b11, 0b01, 0b10},
};

const CellProfile* profileFor(float cutoff_v) {
    for (const auto& cell : kCells) {
        if (std::fabs(cell.cutoff_v - cutoff_v) < 0.005f) return &cell;
    }
    return nullptr;
}

}  // namespace

Ip5306::~Ip5306() { close(); }

void Ip5306::close() {
    if (device_) i2c_master_bus_rm_device(device_);
    device_ = nullptr;
}

esp_err_t Ip5306::readRegister(uint8_t reg, uint8_t& value) {
    if (!device_) return ESP_ERR_INVALID_STATE;
    return i2c_master_transmit_receive(device_, &reg, 1, &value, 1, kI2cTimeoutMs);
}

esp_err_t Ip5306::writeRegister(uint8_t reg, uint8_t value) {
    if (!device_) return ESP_ERR_INVALID_STATE;
    const uint8_t frame[2] = {reg, value};
    return i2c_master_transmit(device_, frame, sizeof(frame), kI2cTimeoutMs);
}

esp_err_t Ip5306::update(uint8_t reg, uint8_t mask, uint8_t value) {
    uint8_t current = 0;
    esp_err_t result = readRegister(reg, current);
    if (result != ESP_OK) return result;
    const uint8_t next = static_cast<uint8_t>((current & ~mask) | (value & mask));
    if (next == current) return ESP_OK;
    return writeRegister(reg, next);
}

esp_err_t Ip5306::begin(i2c_master_bus_handle_t bus, uint8_t address) {
    if (!bus || device_) return ESP_ERR_INVALID_STATE;

    // No ID register: a probe is the only way to tell whether the I2C variant
    // is fitted and whether LED1/LED2 really reach SDA/SCL.
    esp_err_t result = i2c_master_probe(bus, address, kI2cTimeoutMs);
    if (result != ESP_OK) {
        // The app reports presence per board; keep the driver quiet so a legacy
        // build without this part does not warn on every boot.
        ESP_LOGD(kTag, "no ACK at 0x%02X (%s)", static_cast<unsigned>(address),
                 esp_err_to_name(result));
        return result;
    }

    i2c_device_config_t config{};
    config.dev_addr_length = I2C_ADDR_BIT_LEN_7;
    config.device_address = address;
    config.scl_speed_hz = 100000;
    result = i2c_master_bus_add_device(bus, &config, &device_);
    if (result != ESP_OK) {
        ESP_LOGE(kTag, "add device 0x%02X failed: %s", static_cast<unsigned>(address),
                 esp_err_to_name(result));
        return result;
    }

    Ip5306Settings settings;
    if (readSettings(settings) == ESP_OK) {
        ESP_LOGI(kTag, "0x%02X ready, defaults ctl0=0x%02X ctl1=0x%02X ctl2=0x%02X",
                 static_cast<unsigned>(address), settings.ctl0, settings.ctl1, settings.ctl2);
    }
    return ESP_OK;
}

esp_err_t Ip5306::configure(float cutoff_v) {
    const CellProfile* cell = profileFor(cutoff_v);
    if (!cell) return ESP_ERR_NOT_SUPPORTED;
    if (!device_) return ESP_ERR_INVALID_STATE;

    // 0x22: cell voltage + CV boost. 0x20: full-stop threshold. 0x21: 200 mA
    // termination and 4.8 V charge loop. Keep every reserved bit as found.
    esp_err_t result = update(kRegCtl2, 0x0F,
                              static_cast<uint8_t>((cell->voltage_code << 2) | cell->boost_code));
    if (result == ESP_OK) result = update(kRegCtl0, 0x03, cell->stop_code);
    if (result == ESP_OK) result = update(kRegCtl1, kCtl1Mask, kCtl1Value);
    if (result != ESP_OK) {
        ESP_LOGE(kTag, "charge profile write failed: %s", esp_err_to_name(result));
        return result;
    }

    Ip5306Settings check;
    result = readSettings(check);
    if (result != ESP_OK) return result;
    const uint8_t expected_ctl2 = static_cast<uint8_t>((cell->voltage_code << 2) | cell->boost_code);
    if ((check.ctl2 & 0x0F) != expected_ctl2 || (check.ctl0 & 0x03) != cell->stop_code ||
        (check.ctl1 & kCtl1Mask) != kCtl1Value) {
        ESP_LOGE(kTag, "readback mismatch: ctl0=0x%02X ctl1=0x%02X ctl2=0x%02X", check.ctl0,
                 check.ctl1, check.ctl2);
        return ESP_ERR_INVALID_RESPONSE;
    }

    ESP_LOGI(kTag, "cell %.2f V: stop %.3f V, CV +%u mV, 200 mA term, 4.8 V loop",
             static_cast<double>(cell->cutoff_v), static_cast<double>(cell->stop_v),
             cell->boost_code == 0b10 ? 28u : cell->boost_code == 0b01 ? 14u : 0u);
    return ESP_OK;
}

esp_err_t Ip5306::configure4350() { return configure(4.35f); }

esp_err_t Ip5306::configure4400() { return configure(4.40f); }

esp_err_t Ip5306::readSettings(Ip5306Settings& out) {
    esp_err_t result = readRegister(kRegCtl0, out.ctl0);
    if (result == ESP_OK) result = readRegister(kRegCtl1, out.ctl1);
    if (result == ESP_OK) result = readRegister(kRegCtl2, out.ctl2);
    return result;
}

esp_err_t Ip5306::readStatus(Ip5306Status& out) {
    uint8_t status0 = 0;
    uint8_t status1 = 0;
    uint8_t status2 = 0;
    uint8_t keys = 0;
    esp_err_t result = readRegister(kRegStatus0, status0);
    if (result == ESP_OK) result = readRegister(kRegStatus1, status1);
    if (result == ESP_OK) result = readRegister(kRegStatus2, status2);
    if (result == ESP_OK) result = readRegister(kRegKeyFlags, keys);
    if (result != ESP_OK) return result;
    out.charging = (status0 & 0x08) != 0;
    out.full = (status1 & 0x08) != 0;
    out.light_load = (status2 & 0x04) != 0;
    out.key_flags = static_cast<uint8_t>(keys & 0x07);
    return ESP_OK;
}

}  // namespace Power
