#include "app.h"
#include "board.h"
#include "diagnostics.h"
#include "usb_transport.h"
#include "sdkconfig.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_psram.h"
#include "esp_system.h"
#include "esp_flash.h"
#include "nvs_flash.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

// Product entry point. Peripheral diagnostics take precedence when enabled:
// those sdkconfig fragments are hardware acceptance builds, not products.
namespace {

// A freshly flashed OTA image boots in PENDING_VERIFY. Confirm it only once the
// product has said it is usable: confirming earlier turned every later failure
// (display, keys, power rail) into an unrecoverable one, because the bootloader
// had already been told the image was good.
void confirmRunningImage()
{
#if CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE
    const esp_partition_t *running = esp_ota_get_running_partition();
    esp_ota_img_states_t image_state = ESP_OTA_IMG_UNDEFINED;
    if (!running || esp_ota_get_state_partition(running, &image_state) != ESP_OK ||
        image_state != ESP_OTA_IMG_PENDING_VERIFY) {
        return;
    }
    if (esp_ota_mark_app_valid_cancel_rollback() == ESP_OK) {
        ESP_LOGI("storybox", "OTA image confirmed; rollback cancelled");
    } else {
        ESP_LOGE("storybox", "OTA image confirmation failed; next reset rolls back");
    }
#endif
}

}  // namespace

extern "C" void app_main()
{
    constexpr const char *tag = "storybox";
    // NimBLE keeps its bonding/CCCD state and the RF calibration cache in NVS.
    // Nothing initialised NVS in the product path before, which showed up on the
    // first real board as "NVS has not been initialized" from phy_init followed
    // by a full RF calibration on every boot.
    esp_err_t nvs = nvs_flash_init();
    if (nvs == ESP_ERR_NVS_NO_FREE_PAGES || nvs == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(tag, "NVS unusable (%s); erasing", esp_err_to_name(nvs));
        ESP_ERROR_CHECK(nvs_flash_erase());
        nvs = nvs_flash_init();
    }
    if (nvs != ESP_OK) {
        ESP_LOGE(tag, "NVS init failed: %s; Bluetooth will not work", esp_err_to_name(nvs));
    }
#if CONFIG_STORYBOX_USB_PROTOCOL
    ESP_ERROR_CHECK(Host::startUsb());
#endif
    ESP_LOGI(tag, "board=%s; IDF=%s; reset=%d",
             Board::active().name, esp_get_idf_version(),
             static_cast<int>(esp_reset_reason()));
    uint32_t flash_bytes = 0;
    const esp_err_t result = esp_flash_get_size(nullptr, &flash_bytes);
    if (result == ESP_OK) {
        ESP_LOGI(tag, "Flash=%lu bytes", static_cast<unsigned long>(flash_bytes));
    } else {
        ESP_LOGE(tag, "Flash query failed: %s", esp_err_to_name(result));
    }
    ESP_LOGI(tag, "PSRAM=%u bytes; internal free=%u; largest=%u",
             static_cast<unsigned>(esp_psram_get_size()),
             static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
             static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)));
#if CONFIG_STORYBOX_PERIPHERAL_DIAGNOSTICS
    // Acceptance build: it is flashed by hand and never delivered over OTA, so it
    // does not participate in rollback and leaves the image state untouched.
    ESP_LOGW(tag, "Peripheral diagnostics build; product UI is not started");
    if (xTaskCreate([](void*) { runDiagnostics(); vTaskDelete(nullptr); },
                    "diagnostics", 12288, nullptr, 2, nullptr) != pdPASS) {
        ESP_LOGE(tag, "Cannot start diagnostics: insufficient memory");
    }
#elif CONFIG_STORYBOX_APP_UI
    if (App::start()) {
        confirmRunningImage();
    } else {
        ESP_LOGE(tag, "Product UI did not reach its boot checkpoint; image left unconfirmed");
    }
#else
    ESP_LOGW(tag, "No UI selected (CONFIG_STORYBOX_APP_UI is off)");
#endif
}
