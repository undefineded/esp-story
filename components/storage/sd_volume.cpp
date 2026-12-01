#include "sd_volume.h"

#include "board.h"
#include "driver/sdmmc_host.h"
#include "esp_log.h"
#include "esp_vfs_fat.h"
#include "sdkconfig.h"

namespace Storage {
namespace {
constexpr const char* kTag = "sd";
}

// Bus width comes from the board profile. The 2026-11-26 board wires DAT1..3 but
// bring-up starts at 1-bit; enabling CONFIG_STORYBOX_SD_4BIT is a deliberate
// step once single-line reads and writes have survived a long session.
esp_err_t SdVolume::mount() {
    if (card_) return ESP_ERR_INVALID_STATE;
    const Board::Profile& profile = Board::active();
    const Board::Pins& pins = *profile.pins;
    if (pins.sd_clk < 0 || pins.sd_cmd < 0 || pins.sd_d0 < 0) {
        ESP_LOGE(kTag, "%s has no SD pins in its profile", profile.name);
        return ESP_ERR_INVALID_STATE;
    }

    sdmmc_host_t host = SDMMC_HOST_DEFAULT();
    sdmmc_slot_config_t slot = SDMMC_SLOT_CONFIG_DEFAULT();
    slot.clk = static_cast<gpio_num_t>(pins.sd_clk);
    slot.cmd = static_cast<gpio_num_t>(pins.sd_cmd);
    slot.d0 = static_cast<gpio_num_t>(pins.sd_d0);
    slot.width = profile.sd_width ? profile.sd_width : 1;
#if CONFIG_STORYBOX_SD_4BIT
    if (pins.sd_d1 >= 0 && pins.sd_d2 >= 0 && pins.sd_d3 >= 0) slot.width = 4;
#endif
    if (slot.width == 4) {
        slot.d1 = static_cast<gpio_num_t>(pins.sd_d1);
        slot.d2 = static_cast<gpio_num_t>(pins.sd_d2);
        slot.d3 = static_cast<gpio_num_t>(pins.sd_d3);
    }
    // DAT3 is a data line on both boards, never a mechanical card-detect switch.
    slot.cd = GPIO_NUM_NC;
    slot.wp = GPIO_NUM_NC;
    // DAT1/DAT2 carry 10 k pull-ups on the board (R32/R33), so the lines stay
    // defined in 1-bit mode without reconfiguring them as GPIO here.
    esp_vfs_fat_sdmmc_mount_config_t config{};
    config.format_if_mount_failed = false;
    config.max_files = 8;
    config.allocation_unit_size = 16 * 1024;
    sdmmc_card_t* card = nullptr;
    const auto result = esp_vfs_fat_sdmmc_mount(root, &host, &slot, &config, &card);
    if (result == ESP_OK) {
        card_ = card;
        ESP_LOGI(kTag, "mounted at %d-bit (CLK%d CMD%d D0%d)", slot.width, pins.sd_clk,
                 pins.sd_cmd, pins.sd_d0);
    }
    return result;
}
esp_err_t SdVolume::unmount() {
    if (!card_) return ESP_ERR_INVALID_STATE;
    const auto result = esp_vfs_fat_sdcard_unmount(root, card_);
    if (result == ESP_OK) card_ = nullptr;
    return result;
}
}
