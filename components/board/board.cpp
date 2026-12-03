#include "board.h"

#include "driver/gpio.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdkconfig.h"

namespace Board {
namespace {

constexpr const char* kTag = "board";

// U10 needs to charge the 3V3 bulk capacitance before the panel and SD card draw
// current. 20 ms is deliberately generous for bring-up; tighten it only after
// measuring the rail on the real board.
constexpr uint32_t kRailSettleMs = 20;

bool s_power_enabled = false;
bool s_logged_always_on = false;
bool s_amp_configured = false;

esp_err_t configureOutput(int pin, int level) {
    if (pin < 0) return ESP_OK;
    gpio_config_t config{};
    config.pin_bit_mask = 1ULL << static_cast<uint32_t>(pin);
    config.mode = GPIO_MODE_OUTPUT;
    config.pull_down_en = GPIO_PULLDOWN_DISABLE;
    config.pull_up_en = GPIO_PULLUP_DISABLE;
    config.intr_type = GPIO_INTR_DISABLE;
    esp_err_t result = gpio_config(&config);
    if (result != ESP_OK) return result;
    return gpio_set_level(static_cast<gpio_num_t>(pin), level);
}

}  // namespace

const Profile& active() {
#if CONFIG_STORYBOX_BOARD_REV_20261126
    return rev20261126;
#elif CONFIG_STORYBOX_BOARD_REV_20261028
    return rev20261028;
#else
    return legacy;
#endif
}

esp_err_t powerAcquire() {
    const int pin = active().pins->peripheral_power_en;
    if (pin < 0) {
        // Legacy board: the 3V3 rail is permanently on, nothing to switch.
        if (!s_logged_always_on) {
            s_logged_always_on = true;
            ESP_LOGI(kTag, "%s: no switched peripheral rail", active().name);
        }
        s_power_enabled = true;
        return ESP_OK;
    }
    if (s_power_enabled) return ESP_OK;

    // Drive low first so a warm reset cannot leave the rail in an unknown state,
    // then raise it. The board has a 100 k pulldown, so the low phase is short.
    esp_err_t result = configureOutput(pin, 0);
    if (result != ESP_OK) {
        ESP_LOGE(kTag, "peripheral rail GPIO%d config failed: %s", pin, esp_err_to_name(result));
        return result;
    }
    vTaskDelay(pdMS_TO_TICKS(2));
    result = gpio_set_level(static_cast<gpio_num_t>(pin), 1);
    if (result != ESP_OK) {
        ESP_LOGE(kTag, "peripheral rail GPIO%d enable failed: %s", pin, esp_err_to_name(result));
        return result;
    }
    vTaskDelay(pdMS_TO_TICKS(kRailSettleMs));
    s_power_enabled = true;
    ESP_LOGI(kTag, "%s: peripheral 3V3 on (GPIO%d)", active().name, pin);
    // SD_MODE sits on GPIO15. This is not a strapping pin (ESP32-S3 straps are
    // GPIO0/3/45/46), but every GPIO comes up as an input with the internal
    // pull-up enabled after reset, so the amplifier can be half-enabled before
    // the app starts. The board's 10 k pulldown is the real default-off
    // guarantee; drive the pin low as soon as the rail is stable, and let
    // playback raise it explicitly.
    if (active().pins->amp_sd_mode >= 0) setAmplifierEnabled(false);
    return ESP_OK;
}

void powerRelease() {
    const int pin = active().pins->peripheral_power_en;
    if (pin < 0) return;
    if (!s_power_enabled) return;
    gpio_set_level(static_cast<gpio_num_t>(pin), 0);
    s_power_enabled = false;
    ESP_LOGI(kTag, "peripheral 3V3 off (GPIO%d)", pin);
}

bool powerEnabled() { return s_power_enabled; }

esp_err_t setAmplifierEnabled(bool enabled) {
    const int pin = active().pins->amp_sd_mode;
    if (pin < 0) return ESP_OK;
    if (!s_amp_configured) {
        esp_err_t result = configureOutput(pin, 0);
        if (result != ESP_OK) {
            ESP_LOGE(kTag, "amplifier SD_MODE GPIO%d config failed: %s", pin,
                     esp_err_to_name(result));
            return result;
        }
        s_amp_configured = true;
    }
    esp_err_t result = gpio_set_level(static_cast<gpio_num_t>(pin), enabled ? 1 : 0);
    if (result != ESP_OK) return result;
    if (enabled) {
        // MAX98357A needs a few milliseconds to leave shutdown; enabling it after
        // the first PCM write would clip the start of every track.
        vTaskDelay(pdMS_TO_TICKS(5));
    }
    return ESP_OK;
}

}  // namespace Board
