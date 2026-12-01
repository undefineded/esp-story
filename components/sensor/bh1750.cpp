#include "bh1750.h"

#include "esp_log.h"

namespace Sensor {
namespace {
constexpr const char* kTag = "bh1750";

constexpr uint8_t kCommandPowerOn = 0x01;
constexpr uint8_t kCommandOneShotHighRes = 0x20;
constexpr int kI2cTimeoutMs = 50;
}  // namespace

Bh1750::~Bh1750() { close(); }

void Bh1750::close() {
    if (device_) i2c_master_bus_rm_device(device_);
    device_ = nullptr;
}

esp_err_t Bh1750::begin(i2c_master_bus_handle_t bus, uint8_t address) {
    if (!bus || device_) return ESP_ERR_INVALID_STATE;
    esp_err_t result = i2c_master_probe(bus, address, kI2cTimeoutMs);
    if (result != ESP_OK) return result;

    i2c_device_config_t config{};
    config.dev_addr_length = I2C_ADDR_BIT_LEN_7;
    config.device_address = address;
    config.scl_speed_hz = 100000;
    result = i2c_master_bus_add_device(bus, &config, &device_);
    if (result != ESP_OK) return result;

    // One power-on command proves the part accepts writes; the measurement
    // itself stays with LightMonitor so this call never sleeps.
    const uint8_t power_on = kCommandPowerOn;
    result = i2c_master_transmit(device_, &power_on, 1, kI2cTimeoutMs);
    if (result != ESP_OK) {
        ESP_LOGE(kTag, "power-on failed: %s", esp_err_to_name(result));
        close();
        return result;
    }
    ESP_LOGI(kTag, "0x%02X ready (one-shot high-resolution mode)", address);
    return ESP_OK;
}

esp_err_t Bh1750::startMeasurement() {
    if (!device_) return ESP_ERR_INVALID_STATE;
    const uint8_t command = kCommandOneShotHighRes;
    return i2c_master_transmit(device_, &command, 1, kI2cTimeoutMs);
}

esp_err_t Bh1750::readLux(float& lux) {
    if (!device_) return ESP_ERR_INVALID_STATE;
    uint8_t bytes[2] = {};
    const esp_err_t result = i2c_master_receive(device_, bytes, sizeof(bytes), kI2cTimeoutMs);
    if (result != ESP_OK) return result;
    const uint16_t raw = static_cast<uint16_t>((bytes[0] << 8) | bytes[1]);
    // High-resolution counts are 1.2 per lux.
    lux = static_cast<float>(raw) / 1.2f;
    return ESP_OK;
}

}  // namespace Sensor
