#pragma once
#include <cstddef>
#include <cstdint>

#include "board_profile.h"
#include "driver/i2c_master.h"
#include "eeprom_layout.h"

namespace Board {
// AT24C512C at profile.eeprom_address (new board 0x50, capacity 64 KiB).
// The legacy board aliases its MB85RC16 over 0x50..0x57, so begin() refuses to
// touch the bus whenever profile.eeprom_address == 0. Never write-probes at
// begin: a probe byte at 0x50 would land in the legacy FRAM settings region.
// Bus lifetime belongs to the caller; all operations run on the owner task.
class EepromDevice {
public:
    explicit EepromDevice(const Profile& profile) : profile_(profile) {}
    ~EepromDevice();
    EepromDevice(const EepromDevice&) = delete;
    EepromDevice& operator=(const EepromDevice&) = delete;

    esp_err_t begin(i2c_master_bus_handle_t bus);
    bool ready() const { return device_ != nullptr; }
    std::size_t capacity() const { return profile_.eeprom_address ? kEepromCapacity : 0; }

    // Random read across page boundaries; write splits at 128-byte pages and
    // ACK-polls the internal write cycle between chunks.
    esp_err_t read(std::size_t offset, uint8_t* data, std::size_t size);
    esp_err_t write(std::size_t offset, const uint8_t* data, std::size_t size);
private:
    void close();
    esp_err_t waitWriteCycle();
    Profile profile_;
    i2c_master_bus_handle_t bus_ = nullptr;
    i2c_master_dev_handle_t device_ = nullptr;
};
}  // namespace Board
