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
    // 4.4 V semi-solid cell with the charge ceiling held at 4.35 V: 3.40 V
    // empty .. 4.35 V shown as full. The plateau is wider than a 4.2 V liquid
    // cell, so re-fit this table from a real discharge log before treating the
    // percentage as anything more than a hint.
    static constexpr Point kCurve[] = {
        {3.40f, 0},  {3.55f, 5},  {3.65f, 12}, {3.75f, 25}, {3.85f, 40},
        {3.95f, 55}, {4.02f, 70}, {4.10f, 82}, {4.18f, 91}, {4.28f, 97},
        {4.35f, 100},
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
