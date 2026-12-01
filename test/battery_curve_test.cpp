// Host check for the battery percentage curve. Build with:
//   g++ -std=c++17 test/battery_curve_test.cpp -o battery_curve_test
#include "../components/battery/include/battery_curve.h"

#include <cassert>

int main() {
    using Battery::percentFromVoltage;
    assert(percentFromVoltage(3.00f) == 0);
    assert(percentFromVoltage(3.30f) == 0);
    assert(percentFromVoltage(3.78f) == 50);
    assert(percentFromVoltage(4.20f) == 100);
    assert(percentFromVoltage(4.30f) == 100);

    // Monotonic over the whole range, so a rising voltage never lowers the
    // percentage shown to the user.
    int previous = 0;
    for (int millivolts = 3000; millivolts <= 4300; ++millivolts) {
        const int percent = percentFromVoltage(static_cast<float>(millivolts) / 1000.0f);
        assert(percent >= previous);
        assert(percent <= 100);
        previous = percent;
    }
}
