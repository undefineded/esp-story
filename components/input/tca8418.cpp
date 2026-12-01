#include "tca8418.h"

#include "esp_log.h"

namespace Board {
namespace {

constexpr const char* kTag = "tca8418";

// Register map, TI SCPS215G.
constexpr uint8_t kRegCfg = 0x01;
constexpr uint8_t kRegIntStat = 0x02;
constexpr uint8_t kRegGpioDatStat1 = 0x14;
constexpr uint8_t kRegGpioIntEn1 = 0x1A;
constexpr uint8_t kRegKpGpio1 = 0x1D;
constexpr uint8_t kRegGpioDir1 = 0x23;
constexpr uint8_t kRegGpioPull1 = 0x2C;

// CFG bit 7: auto-increment the register pointer so a three-byte read starting
// at GPIO_DAT_STAT1 returns rows, columns and COL8..9 in one transaction.
constexpr uint8_t kCfgAutoIncrement = 0x80;
constexpr uint8_t kAllInterrupts = 0x1F;

constexpr int kI2cTimeoutMs = 50;

esp_err_t writeChecked(i2c_master_dev_handle_t device, uint8_t reg, uint8_t value) {
    const uint8_t frame[2] = {reg, value};
    return i2c_master_transmit(device, frame, sizeof(frame), kI2cTimeoutMs);
}

}  // namespace

Tca8418::~Tca8418() { close(); }

void Tca8418::close() {
    if (device_) i2c_master_bus_rm_device(device_);
    device_ = nullptr;
}

esp_err_t Tca8418::writeRegister(uint8_t reg, uint8_t value) {
    return device_ ? writeChecked(device_, reg, value) : ESP_ERR_INVALID_STATE;
}

esp_err_t Tca8418::readRegisters(uint8_t reg, uint8_t* data, std::size_t size) {
    if (!device_ || !data || !size) return ESP_ERR_INVALID_ARG;
    return i2c_master_transmit_receive(device_, &reg, 1, data, size, kI2cTimeoutMs);
}

esp_err_t Tca8418::begin(i2c_master_bus_handle_t bus, uint8_t address, uint32_t scl_hz) {
    if (!bus || device_) return ESP_ERR_INVALID_STATE;

    // The expander sits behind the switched 3V3 rail, so a missing ACK here is
    // either "rail still off" or "chip absent" - both are reportable, not fatal.
    esp_err_t result = i2c_master_probe(bus, address, kI2cTimeoutMs);
    if (result != ESP_OK) {
        ESP_LOGW(kTag, "no ACK at 0x%02X (%s)", address, esp_err_to_name(result));
        return result;
    }

    i2c_device_config_t config{};
    config.dev_addr_length = I2C_ADDR_BIT_LEN_7;
    config.device_address = address;
    config.scl_speed_hz = scl_hz;
    result = i2c_master_bus_add_device(bus, &config, &device_);
    if (result != ESP_OK) {
        ESP_LOGE(kTag, "add device 0x%02X failed: %s", address, esp_err_to_name(result));
        return result;
    }

    struct Step { uint8_t reg; uint8_t value; const char* what; };
    // 0 in KP_GPIO selects GPIO mode for every pin, 0 in GPIO_DIR makes them
    // inputs, 0 in GPIO_PULL keeps the internal pull-ups enabled. Clearing
    // INT_STAT drops any latch left over from the previous power cycle.
    const Step steps[] = {
        {kRegKpGpio1, 0x00, "ROW7..0 to GPIO"},
        {kRegKpGpio1 + 1, 0x00, "COL7..0 to GPIO"},
        {kRegKpGpio1 + 2, 0x00, "COL9..8 to GPIO"},
        {kRegGpioDir1, 0x00, "rows as inputs"},
        {kRegGpioDir1 + 1, 0x00, "cols as inputs"},
        {kRegGpioDir1 + 2, 0x00, "COL9..8 as inputs"},
        {kRegGpioPull1, 0x00, "row pull-ups on"},
        {kRegGpioPull1 + 1, 0x00, "col pull-ups on"},
        {kRegGpioPull1 + 2, 0x00, "COL9..8 pull-ups on"},
        {kRegGpioIntEn1, 0x00, "row interrupts off"},
        {kRegGpioIntEn1 + 1, 0x00, "col interrupts off"},
        {kRegGpioIntEn1 + 2, 0x00, "COL9..8 interrupts off"},
        {kRegIntStat, kAllInterrupts, "clear pending interrupts"},
        {kRegCfg, kCfgAutoIncrement, "auto-increment on, interrupt pin unused"},
    };
    for (const Step& step : steps) {
        result = writeRegister(step.reg, step.value);
        if (result != ESP_OK) {
            ESP_LOGE(kTag, "%s (reg 0x%02X) failed: %s", step.what, step.reg,
                     esp_err_to_name(result));
            close();
            return result;
        }
    }

    uint8_t readback = 0;
    result = readRegisters(kRegCfg, &readback, 1);
    if (result != ESP_OK || (readback & kCfgAutoIncrement) == 0) {
        ESP_LOGE(kTag, "CFG readback 0x%02X (%s)", readback, esp_err_to_name(result));
        close();
        return result == ESP_OK ? ESP_ERR_INVALID_RESPONSE : result;
    }
    result = readRegisters(kRegKpGpio1, &readback, 1);
    if (result != ESP_OK || readback != 0) {
        ESP_LOGE(kTag, "KP_GPIO1 readback 0x%02X (%s); keys stay in matrix mode", readback,
                 esp_err_to_name(result));
        close();
        return result == ESP_OK ? ESP_ERR_INVALID_RESPONSE : result;
    }

    ESP_LOGI(kTag, "0x%02X ready: 8 keys as GPIO inputs, pull-ups on", address);
    return ESP_OK;
}

esp_err_t Tca8418::read(uint8_t& rows, uint8_t& cols) {
    uint8_t buffer[3] = {};
    esp_err_t result = readRegisters(kRegGpioDatStat1, buffer, sizeof(buffer));
    if (result != ESP_OK) return result;
    rows = buffer[0];
    cols = buffer[1];
    return ESP_OK;
}

}  // namespace Board
