#pragma once
#include <cstddef>
#include <cstdint>

#include "board_pins.h"

namespace Board {
enum class FramModel { Mb85rc16, Fm24cl64b };

// One board revision: which pin table applies plus the parts that move between
// revisions. Nothing here depends on sdkconfig so the host tests can include it;
// the compile-time selection lives in board.h/board.cpp.
struct Profile {
    const char* name;
    const Pins* pins;
    FramModel fram;
    std::size_t fram_capacity;
    uint8_t fram_address;
    // AT24C512C on the new board; 0 when the board has no EEPROM. The EEPROM is
    // never write-probed: its 0x50 address collides with the legacy FRAM banks.
    uint8_t eeprom_address;
    // TCA8418 7-bit address; 0 when the keys are discrete GPIO inputs.
    uint8_t key_expander;
    // 1 or 4 data lines. The new board is wired for 4-bit but bring-up starts at
    // 1-bit, so the width stays a profile field rather than a compile-time guess.
    uint8_t sd_width;
};

// Oldest board: MB85RC16 aliased over 0x50..0x57, discrete keys, encoder.
constexpr Profile legacy{"legacy", &legacyPins, FramModel::Mb85rc16, 2048, 0x50, 0, 0, 1};
// Superseded "V2" board. Amplifier enable and USB presence moved, but this
// firmware has never driven that netlist, so it keeps the legacy input path.
constexpr Profile rev20261028{"rev_20261028", &rev20261028Pins, FramModel::Fm24cl64b, 8192,
                               0x51, 0, 0, 1};
// Board being fabricated in December 2026. FM24CL64B at 0x51 stays the settings
// store; the AT24C512C at 0x50 is reserved for lower-frequency backups later.
constexpr Profile rev20261126{"rev_20261126", &rev20261126Pins, FramModel::Fm24cl64b, 8192,
                               0x51, 0x50, 0x34, 1};

struct Address {
    uint8_t device;
    uint8_t bytes[2];
    std::size_t length;
    std::size_t contiguous;
};
inline bool encode(const Profile& profile, std::size_t offset,
                   std::size_t size, Address& result) {
    if (offset >= profile.fram_capacity || size > profile.fram_capacity - offset) return false;
    if (profile.fram == FramModel::Mb85rc16) {
        result = {static_cast<uint8_t>(0x50 | (offset >> 8)),
                  {static_cast<uint8_t>(offset), 0}, 1, 256 - (offset & 255)};
    } else {
        result = {profile.fram_address,
                  {static_cast<uint8_t>(offset >> 8), static_cast<uint8_t>(offset)},
                  2, profile.fram_capacity - offset};
    }
    return true;
}
}  // namespace Board
