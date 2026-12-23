// SPDX-License-Identifier: GPL-3.0-or-later
// Port of NumOS (NeoCalculator) to the ESP32-S31 calculator board, 2026.

#pragma once

// Decisions of the power code without any hardware access: host tests drive
// them with recorded inputs.

#include <cstdint>

namespace numos::board {

// Chooses the BQ24074 input limit from the USB-C CC voltage.
//
// The source announces its current with the CC level across our 5.1 k resistor:
// about 0.41 V for plain USB, 0.92 V for 1.5 A and 1.68 V for 3 A. The charger
// limit set by the ILIM resistor (1.34 A) is allowed for the last two only.
class ChargeCurrentSelector {
public:
    static constexpr int kHighCurrentMillivolts = 660;  // USB-C vRd-1.5 threshold
    static constexpr uint8_t kStableSamples = 3;

    // Returns true while the ILIM setting is allowed.
    bool update(const bool usbPresent, const int cc1Millivolts,
                const int cc2Millivolts) {
        const int level =
            cc1Millivolts > cc2Millivolts ? cc1Millivolts : cc2Millivolts;
        if (!usbPresent || level < kHighCurrentMillivolts) {
            // The source may lower its offer at any time: obey at once.
            _stable = 0;
        } else if (_stable < kStableSamples) {
            ++_stable;
        }
        return _stable >= kStableSamples;
    }

private:
    uint8_t _stable = 0;
};

// Power key while the calculator is on: a long press turns it off.
class PowerKeyWatcher {
public:
    static constexpr uint32_t kHoldMs = 800;

    // Returns true once per long press. A press that began before the first
    // call (the one that switched the calculator on) is ignored.
    bool update(const bool pressed, const uint32_t nowMs) {
        if (!pressed) {
            _armed = true;
            _down = false;
            return false;
        }
        if (!_armed) return false;
        if (!_down) {
            _down = true;
            _downSinceMs = nowMs;
            return false;
        }
        if (nowMs - _downSinceMs < kHoldMs) return false;
        _armed = false;
        return true;
    }

private:
    bool _armed = false;
    bool _down = false;
    uint32_t _downSinceMs = 0;
};

// MAX17048 register conversions.
constexpr int gaugePercent(const uint16_t socRegister) {
    const int percent = (socRegister + 128) >> 8;
    return percent > 100 ? 100 : percent;
}

} // namespace numos::board
