// The 2026-11-26 board has no hall sensor (GPIO40/41 are unconnected). The app
// still polls Hall::detected() as part of its idle/magnet logic, so this stub
// reports "no field" instead of leaving a link error.
#include "hall.h"

#include "esp_log.h"

namespace Hall {

void begin() { ESP_LOGI("hall", "not fitted on this board"); }

int level() { return 1; }

bool detected() { return false; }

}  // namespace Hall
