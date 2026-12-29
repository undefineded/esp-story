// Input backend for the 2026-11-26 board: eight keys behind a TCA8418.
//
// Physical keypad layout (see the PCB and docs/hardware/rev20261126-pinmap.md):
//
//   [音量-] [HOME] [音量+]
//           [ ↑ ]
//     [ ← ] [ OK ] [ → ]
//           [ ↓ ]
//
// The direction keys drive the UI 1:1: Up/Down/Left/Right are reported as
// explicit key events (with hold-to-repeat), OK as click/double/long, HOME as
// a dedicated home key, and MINUS/ADD as volume keys. The old encoder-era
// Input::nextEvent/prevEvent/encEvent/encoderSteps entry points stay at zero
// on this board so the shared app layer can support both hardware revisions
// without guessing which backend produced an event.
#include "input.h"

#include <cstdint>

#include "board.h"
#include "config.h"
#include "esp_err.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "i2c_bus.h"
#include "tca8418.h"

namespace {

constexpr const char* kTag = "input";

// The expander is polled, not interrupt driven (INT# is not connected on this
// board). 8 ms keeps a 25 ms debounce meaningful without loading the 100 kHz bus.
constexpr uint32_t kScanIntervalMs = 8;
constexpr uint32_t kDebounceMs = 25;
// Held navigation/volume keys repeat: 400 ms delay, then every 80 ms.
constexpr uint32_t kRepeatDelayMs = 400;
constexpr uint32_t kRepeatPeriodMs = 80;
constexpr uint32_t kDoubleClickMs = 350;
// Retry cadence for an expander that failed at boot or dropped off the bus.
constexpr uint32_t kRecoveryRetryMs = 2000;
constexpr unsigned kFailureLogLimit = 3;

// TCA8418 bit -> physical key on the assembled rev20261126 board.
// The schematic net names say ROW1=RIGHT/ROW3=LEFT and COL0=MINUS/COL1=HOME/
// COL2=ADD, but the fabricated board is wired differently. Two rounds of
// device testing (2026-12-29) established the real layout:
//   ROW0=DOWN ROW1=LEFT ROW2=OK ROW3=RIGHT ROW4=UP
//   COL0=音量+ COL1=音量- COL2=HOME
enum KeyIndex : uint8_t {
    kDown = 0,   // ROW0
    kLeft = 1,   // ROW1
    kOk = 2,     // ROW2
    kRight = 3,  // ROW3
    kUp = 4,     // ROW4
    kAdd = 5,    // COL0
    kMinus = 6,  // COL1
    kHome = 7,   // COL2
    kKeyCount,
};

struct KeyState {
    bool raw = false;       // last raw sample, before debounce
    bool stable = false;    // state after debounce
    uint32_t rawSince = 0;  // when `raw` last changed
    bool longSent = false;
    uint32_t downMs = 0;
    uint32_t repeatMs = 0;
    bool pendingClick = false;  // OK only
    uint32_t upMs = 0;          // OK only
};

KeyState s_keys[kKeyCount];
Board::Tca8418 s_expander;
bool s_ready = false;
i2c_master_bus_handle_t s_bus = nullptr;
uint8_t s_address = 0;
uint32_t s_recover_at = 0;
unsigned s_read_failures = 0;

// One cache slot for the whole 8-key bank. `at` always advances so a failing
// bus is retried at the scan interval instead of on every call, while `valid`
// records whether that transaction actually produced a sample.
struct Sample {
    uint8_t mask = 0;
    uint32_t at = 0;
    bool valid = false;
};
Sample s_sample;

bool s_locked = false;
uint32_t s_unlockAt = 0;
uint32_t s_activityMs = 0;
uint32_t s_swallowUntil = 0;

uint32_t millis() { return static_cast<uint32_t>(esp_timer_get_time() / 1000); }

void touch(uint32_t now) { s_activityMs = now; }

bool inputsSuppressed() {
    return s_locked || (s_unlockAt && (uint32_t)(millis() - s_unlockAt) < 500) ||
           (int32_t)(s_swallowUntil - millis()) > 0;
}

bool bitSet(uint8_t mask, KeyIndex key) {
    return (mask & (uint8_t{1} << static_cast<uint8_t>(key))) != 0;
}

// Bring the debounce state back in line with what is actually held. The edges
// that happened while the bus was down are gone, so a key that is down at this
// moment must not turn into a press, a click or a long press.
void resyncBaseline(uint8_t mask, uint32_t now) {
    for (uint8_t i = 0; i < kKeyCount; ++i) {
        KeyState& key = s_keys[i];
        const bool pressed = bitSet(mask, static_cast<KeyIndex>(i));
        key.raw = pressed;
        key.stable = pressed;
        key.rawSince = now;
        key.longSent = pressed;
        key.pendingClick = false;
        key.downMs = now;
        key.repeatMs = now;
        key.upMs = now;
    }
}

// Re-attach to an expander that did not answer at boot or dropped off later.
// begin() re-programs every register and closes the device on failure, so this
// is safe to retry; the shared bus itself is never reset from here.
bool ensureExpander(uint32_t now) {
    if (s_ready) return true;
    if (!s_bus || !s_address) return false;
    if (s_recover_at && static_cast<int32_t>(now - s_recover_at) < 0) return false;
    s_recover_at = now + kRecoveryRetryMs;
    if (s_expander.begin(s_bus, s_address) != ESP_OK) {
        ESP_LOGW(kTag, "key expander still unavailable; retrying in %u ms",
                 static_cast<unsigned>(kRecoveryRetryMs));
        return false;
    }
    s_ready = true;
    s_read_failures = 0;
    ESP_LOGI(kTag, "key expander recovered at 0x%02X", static_cast<unsigned>(s_address));
    return true;
}

// Returns false when no valid sample is available. Callers must not advance any
// press/long-press timer on false; they must also not reuse an older mask, which
// is what made a single bad transaction look like a fresh "still pressed" sample
// for the next 8 ms of callers.
bool refresh(uint8_t& mask) {
    const uint32_t now = millis();
    if (s_sample.at && now - s_sample.at < kScanIntervalMs) {
        mask = s_sample.mask;
        return s_sample.valid;
    }
    s_sample.at = now;

    if (!ensureExpander(now)) {
        mask = 0;
        return false;
    }

    uint8_t rows = 0xFF;
    uint8_t cols = 0xFF;
    const esp_err_t result = s_expander.read(rows, cols);
    if (result != ESP_OK) {
        if (s_read_failures < kFailureLogLimit) {
            ESP_LOGW(kTag, "TCA8418 read failed: %s", esp_err_to_name(result));
        }
        ++s_read_failures;
        s_sample.valid = false;
        mask = 0;
        return false;
    }
    if (s_read_failures) {
        ESP_LOGI(kTag, "TCA8418 recovered after %u failed reads", s_read_failures);
        s_read_failures = 0;
    }
    // A pressed key pulls its row/column to ground, so the status bit is 0.
    s_sample.mask = static_cast<uint8_t>((~rows & 0x1F) | ((~cols & 0x07) << 5));
    const bool resync = !s_sample.valid;
    s_sample.valid = true;
    if (resync) {
        // First good sample after a gap (boot, failed read, recovery): adopt it
        // as the baseline instead of manufacturing edges against stale state.
        resyncBaseline(s_sample.mask, now);
    }
    mask = s_sample.mask;
    return true;
}

// Debounced edge detection. bit0 = accepted press, bit1 = accepted release.
//
// The transition is accepted only after the raw state has been held for
// kDebounceMs. Comparing against the last accepted edge (the old behaviour)
// accepted a single glitch on a key that had been idle for seconds, because the
// elapsed time since that edge was already far past the window.
uint8_t updateKey(KeyIndex index, bool current, uint32_t now) {
    KeyState& key = s_keys[index];
    if (current != key.raw) {
        key.raw = current;
        key.rawSince = now;
    }
    if (key.stable == key.raw || now - key.rawSince < kDebounceMs) return 0;

    key.stable = key.raw;
    touch(now);
    if (key.stable) {
        key.downMs = now;
        key.repeatMs = now;
        key.longSent = false;
        return 1;
    }
    key.upMs = now;
    return 2;
}

int8_t navEvent(KeyIndex index) {
    uint8_t mask = 0;
    if (!refresh(mask)) return 0;
    const uint32_t now = millis();
    KeyState& key = s_keys[index];
    const uint8_t edges = updateKey(index, bitSet(mask, index), now);
    int8_t event = 0;
    if ((edges & 2) && !key.longSent) event = 1;
    if (key.stable && !key.longSent && now - key.downMs >= NAV_LONG_MS) {
        key.longSent = true;
        event = 2;
    }
    return inputsSuppressed() ? 0 : event;
}

int8_t okEvent() {
    uint8_t mask = 0;
    if (!refresh(mask)) return 0;
    const uint32_t now = millis();
    KeyState& key = s_keys[kOk];
    const uint8_t edges = updateKey(kOk, bitSet(mask, kOk), now);
    int8_t event = 0;
    if (edges & 1) {
        if (key.pendingClick && now - key.upMs < kDoubleClickMs) {
            key.pendingClick = false;
            event = 2;
        } else {
            key.pendingClick = true;
        }
    }
    if (key.stable && !key.longSent && now - key.downMs >= OK_LONG_MS) {
        key.longSent = true;
        key.pendingClick = false;
        event = 3;
    }
    if (key.pendingClick && !key.stable && now - key.upMs >= kDoubleClickMs) {
        key.pendingClick = false;
        event = 1;
    }
    return inputsSuppressed() ? 0 : event;
}

// Direction/volume keys: 0 = idle, 1 = accepted press, 2 = auto-repeat.
int8_t holdEvent(KeyIndex index) {
    uint8_t mask = 0;
    if (!refresh(mask)) return 0;
    const uint32_t now = millis();
    KeyState& key = s_keys[index];
    const uint8_t edges = updateKey(index, bitSet(mask, index), now);
    if (edges & 1) return 1;
    if (key.stable && now - key.downMs >= kRepeatDelayMs &&
        now - key.repeatMs >= kRepeatPeriodMs) {
        key.repeatMs = now;
        touch(now);
        return 2;
    }
    return 0;
}

int8_t dirEvent(KeyIndex index) {
    return inputsSuppressed() ? 0 : holdEvent(index);
}

}  // namespace

namespace Input {

void begin() {
    s_activityMs = millis();
    s_address = Board::active().key_expander;
    if (!s_address) {
        ESP_LOGE(kTag, "%s has no key expander in its profile", Board::active().name);
        return;
    }
    s_bus = Board::sharedI2c();
    if (!s_bus) {
        ESP_LOGE(kTag, "shared I2C bus missing; call Board::beginSharedI2c() first");
        return;
    }
    s_ready = s_expander.begin(s_bus, s_address) == ESP_OK;
    if (!s_ready) {
        // The eight keys are the only local control path on this board: staying
        // deaf until a power cycle is not an acceptable failure mode, so hand the
        // retry to the scan path instead of giving up here.
        s_recover_at = millis() + kRecoveryRetryMs;
        ESP_LOGW(kTag, "keys unavailable at boot; retrying every %u ms",
                 static_cast<unsigned>(kRecoveryRetryMs));
        return;
    }
    ESP_LOGI(kTag, "keys: 上/下/左/右=方向 OK=确定 HOME=主页 音量-/+=音量");
}

int8_t nextEvent() { return 0; }
int8_t prevEvent() { return 0; }
int8_t encEvent() { return 0; }
int8_t okEvent() { return ::okEvent(); }

int8_t upEvent() { return dirEvent(kUp); }
int8_t downEvent() { return dirEvent(kDown); }
int8_t leftEvent() { return dirEvent(kLeft); }
int8_t rightEvent() { return dirEvent(kRight); }
int8_t homeEvent() { return navEvent(kHome); }

int encoderSteps() { return 0; }

int volumeSteps() {
    const int8_t add = dirEvent(kAdd);
    const int8_t minus = dirEvent(kMinus);
    return (add ? 1 : 0) - (minus ? 1 : 0);
}

// Screen-off loop: consume every key so long-press timers stay in sync and only
// the activity timestamp escapes.
void poll() {
    uint8_t mask = 0;
    if (!refresh(mask)) return;
    const uint32_t now = millis();
    for (uint8_t i = 0; i < kKeyCount; ++i) {
        updateKey(static_cast<KeyIndex>(i), bitSet(mask, static_cast<KeyIndex>(i)), now);
    }
    s_keys[kOk].pendingClick = false;
}

uint32_t lastActivityMs() { return s_activityMs; }

void swallowFor(uint32_t ms) { s_swallowUntil = millis() + ms; }

void setLocked(bool locked) {
    if (locked == s_locked) return;
    s_locked = locked;
    if (locked) {
        s_unlockAt = 0;
    } else {
        s_unlockAt = millis();
    }
    ESP_LOGI(kTag, "%s", locked ? "child lock" : "unlock");
}

bool childUnlockHeld() {
    static bool comboDown = false;
    static bool fired = false;
    static uint32_t comboAt = 0;

    if (!s_locked) {
        comboDown = false;
        fired = false;
        return false;
    }
    uint8_t mask = 0;
    if (!refresh(mask)) return false;
    const bool both = bitSet(mask, kOk) && bitSet(mask, kRight);
    const uint32_t now = millis();
    if (!both) {
        comboDown = false;
        fired = false;
        return false;
    }
    if (!comboDown) {
        comboDown = true;
        comboAt = now;
        fired = false;
        return false;
    }
    if (!fired && now - comboAt >= CHILD_UNLOCK_MS) {
        fired = true;
        return true;
    }
    return false;
}

}  // namespace Input
