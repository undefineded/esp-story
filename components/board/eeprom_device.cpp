#include "eeprom_device.h"

#include <algorithm>
#include <cstring>

#include "esp_log.h"
#include "esp_rom_sys.h"

namespace Board {
namespace {
constexpr const char* kTag = "eeprom";
constexpr std::size_t kReadChunk = 64;
constexpr std::size_t kWriteRetries = 12;  // ~5 ms typ, ~10 ms worst case
constexpr int kI2cTimeoutMs = 100;
}

EepromDevice::~EepromDevice() { close(); }

void EepromDevice::close() {
    if (device_ && bus_) {
        i2c_master_bus_rm_device(device_);
    }
    device_ = nullptr;
    bus_ = nullptr;
}

esp_err_t EepromDevice::begin(i2c_master_bus_handle_t bus) {
    if (!profile_.eeprom_address) return ESP_ERR_NOT_SUPPORTED;
    if (!bus) return ESP_ERR_INVALID_ARG;
    if (device_) return ESP_ERR_INVALID_STATE;
    i2c_device_config_t config{};
    config.dev_addr_length = I2C_ADDR_BIT_LEN_7;
    config.device_address = profile_.eeprom_address;
    config.scl_speed_hz = 100000;
    esp_err_t result = i2c_master_bus_add_device(bus, &config, &device_);
    if (result != ESP_OK) return result;
    bus_ = bus;
    // Read-only presence check at offset 0: no write touches the chip here.
    uint8_t probe = 0;
    result = read(0, &probe, 1);
    if (result != ESP_OK) {
        ESP_LOGW(kTag, "AT24C512C probe failed at 0x%02X: %s", profile_.eeprom_address,
                 esp_err_to_name(result));
        close();
        return result;
    }
    ESP_LOGI(kTag, "AT24C512C online at 0x%02X (%u KiB)", profile_.eeprom_address,
             static_cast<unsigned>(kEepromCapacity / 1024));
    return ESP_OK;
}

esp_err_t EepromDevice::read(std::size_t offset, uint8_t* data, std::size_t size) {
    if (!device_) return ESP_ERR_INVALID_STATE;
    if ((!data && size) || !eepromRangeValid(offset, size)) return ESP_ERR_INVALID_ARG;
    while (size) {
        const std::size_t chunk = std::min(size, kReadChunk);
        const uint8_t address[2] = {static_cast<uint8_t>((offset >> 8) & 0xFF),
                                    static_cast<uint8_t>(offset & 0xFF)};
        esp_err_t result = i2c_master_transmit_receive(device_, address, sizeof(address), data,
                                                       chunk, kI2cTimeoutMs);
        if (result != ESP_OK) return result;
        offset += chunk;
        data += chunk;
        size -= chunk;
    }
    return ESP_OK;
}

esp_err_t EepromDevice::waitWriteCycle() {
    // ACK polling: the chip NACKs its address until the internal write cycle
    // (datasheet typ. 5 ms, max ~10 ms) finishes. A one-byte random read at
    // offset 0 is the probe: it NACKs while busy and succeeds once ready, using
    // the same device handle/speed as every other transfer (i2c_master_probe
    // on a shared multi-drop bus proved unreliable on the real board).
    for (std::size_t i = 0; i < kWriteRetries; ++i) {
        const uint8_t address[2] = {0, 0};
        uint8_t probe = 0;
        if (i2c_master_transmit_receive(device_, address, sizeof(address), &probe, 1,
                                        kI2cTimeoutMs) == ESP_OK) {
            return ESP_OK;
        }
        esp_rom_delay_us(1000);
    }
    return ESP_ERR_TIMEOUT;
}

esp_err_t EepromDevice::write(std::size_t offset, const uint8_t* data, std::size_t size) {
    if (!device_) return ESP_ERR_INVALID_STATE;
    if ((!data && size) || !eepromRangeValid(offset, size)) return ESP_ERR_INVALID_ARG;
    while (size) {
        const std::size_t in_page = kEepromPageSize - (offset % kEepromPageSize);
        const std::size_t chunk = std::min(size, in_page);
        uint8_t frame[kEepromAddressBytes + kEepromPageSize];
        frame[0] = static_cast<uint8_t>((offset >> 8) & 0xFF);
        frame[1] = static_cast<uint8_t>(offset & 0xFF);
        std::memcpy(frame + kEepromAddressBytes, data, chunk);
        esp_err_t result = i2c_master_transmit(device_, frame,
                                               kEepromAddressBytes + chunk, kI2cTimeoutMs);
        if (result != ESP_OK) return result;
        result = waitWriteCycle();
        if (result != ESP_OK) {
            ESP_LOGW(kTag, "write cycle timeout at 0x%04X", static_cast<unsigned>(offset));
            return result;
        }
        offset += chunk;
        data += chunk;
        size -= chunk;
    }
    return ESP_OK;
}
}  // namespace Board
