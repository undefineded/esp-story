#pragma once

namespace App {
// Creates the product UI task (display, input, settings, media services) and
// waits for its boot checkpoint. Returns false when the task could not be
// created, when it never reached the checkpoint within the timeout, or when it
// came up without a usable local input path - in every one of those cases the
// image has not proven itself and should not be confirmed for OTA rollback.
// Call once from app_main after logging/NVS is available.
bool start();
}
