#pragma once
#include <cstddef>
#include <cstdint>

namespace Battery {

// Coarse single-cell Li-ion open-circuit estimate. Voltage alone is a poor
// state-of-charge signal under load, so the monitor only uses this after
// smoothing and the UI must not treat it as a fuel gauge. A later revision can
// add coulomb counting on top of the same snapshot.
inline uint8_t percentFromVoltage(float volts) {
    struct Point {
        float volts;
        uint8_t percent;
    };
    // 3.30 V empty .. 4.20 V full, with the flat middle section widened so a
    // small voltage change there does not swing the percentage.
    static constexpr Point kCurve[] = {
        {3.30f, 0},  {3.50f, 8},  {3.62f, 20}, {3.70f, 35}, {3.78f, 50},
        {3.86f, 65}, {3.94f, 78}, {4.02f, 88}, {4.10f, 95}, {4.20f, 100},
    };
    if (volts <= kCurve[0].volts) return kCurve[0].percent;
    constexpr std::size_t count = sizeof(kCurve) / sizeof(kCurve[0]);
    for (std::size_t i = 1; i < count; ++i) {
        if (volts <= kCurve[i].volts) {
            const float span = kCurve[i].volts - kCurve[i - 1].volts;
            const float offset = volts - kCurve[i - 1].volts;
            const int low = kCurve[i - 1].percent;
            const int high = kCurve[i].percent;
            return static_cast<uint8_t>(low + (high - low) * offset / span + 0.5f);
        }
    }
    return 100;
}

}  // namespace Battery
