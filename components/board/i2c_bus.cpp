#include "i2c_bus.h"

#include "board.h"
#include "board_profile.h"
#include "esp_log.h"

namespace Board {
namespace {
constexpr const char* kTag = "board";
I2cBus s_shared;
bool s_shared_started = false;
}  // namespace

I2cBus::~I2cBus() { if (bus_) i2c_del_master_bus(bus_); }
esp_err_t I2cBus::begin() {
    if (bus_) return ESP_ERR_INVALID_STATE;
    const Pins& pins = *active().pins;
    i2c_master_bus_config_t config{};
    config.i2c_port = I2C_NUM_0;
    config.sda_io_num = static_cast<gpio_num_t>(pins.i2c_sda);
    config.scl_io_num = static_cast<gpio_num_t>(pins.i2c_scl);
    config.clk_source = I2C_CLK_SRC_DEFAULT;
    config.glitch_ignore_cnt = 7;
    // The new board fits 4.7 k pull-ups on both lines; the internal ones only
    // matter on unpopulated boards and cannot hurt at 100 kHz.
    config.flags.enable_internal_pullup = true;
    return i2c_new_master_bus(&config, &bus_);
}
esp_err_t I2cBus::recover() {
    return bus_ ? i2c_master_bus_reset(bus_) : ESP_ERR_INVALID_STATE;
}

esp_err_t beginSharedI2c() {
    if (s_shared_started) return ESP_OK;
    esp_err_t result = s_shared.begin();
    if (result != ESP_OK) {
        ESP_LOGE(kTag, "I2C bus on SDA%d/SCL%d failed: %s", active().pins->i2c_sda,
                 active().pins->i2c_scl, esp_err_to_name(result));
        return result;
    }
    s_shared_started = true;
    return ESP_OK;
}

i2c_master_bus_handle_t sharedI2c() { return s_shared.handle(); }
}
