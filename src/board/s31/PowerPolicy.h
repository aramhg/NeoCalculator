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

// Power key while the calculator is on: a long press turns it off, a short one
// goes back.
class PowerKeyWatcher {
public:
    static constexpr uint32_t kHoldMs = 800;

    // Returns true once per long press. A press that began before the first
    // call (the one that switched the calculator on) is ignored.
    bool update(const bool pressed, const uint32_t nowMs) {
        if (!pressed) {
            // Shorter than a finger can press: contact bounce.
            _short = _down && _armed && nowMs - _downSinceMs >= kBounceMs;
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

    // True once after a short press.
    bool takeShortPress() {
        const bool pressed = _short;
        _short = false;
        return pressed;
    }

private:
    static constexpr uint32_t kBounceMs = 20;

    bool _short = false;
    bool _armed = false;
    bool _down = false;
    uint32_t _downSinceMs = 0;
};

// Turns the calculator off before the cell is discharged too deeply.
class EmptyBatteryDetector {
public:
    static constexpr int kEmptyMillivolts = 3200;    // while running
    static constexpr int kStartMillivolts = 3300;    // needed to turn on
    static constexpr int kPlausibleMillivolts = 1000;
    static constexpr uint8_t kSamples = 3;           // ignores load dips

    static bool tooLowToStart(const bool usbPresent, const int millivolts) {
        return !usbPresent && millivolts >= kPlausibleMillivolts &&
               millivolts < kStartMillivolts;
    }

    // One call per gauge reading; a failed reading is 0 mV and changes nothing.
    bool update(const bool usbPresent, const int millivolts) {
        if (usbPresent || millivolts >= kEmptyMillivolts) {
            _low = 0;
        } else if (millivolts >= kPlausibleMillivolts && _low < kSamples) {
            ++_low;
        }
        return _low >= kSamples;
    }

private:
    uint8_t _low = 0;
};

// Switches off a calculator that nobody uses.
class IdleTimer {
public:
    enum class State { Active, Dimmed, Expired };

    static constexpr uint32_t kOffMs = 10U * 60U * 1000U;
    static constexpr uint32_t kDimMs = kOffMs - 30U * 1000U;

    State update(const uint32_t nowMs, const bool activity) {
        // WHY the limit: a long calculation blocks the caller. It must not
        // count as idle time, or its result would never be seen.
        constexpr uint32_t kLongestStepMs = 1000;
        const uint32_t step = nowMs - _lastMs;
        _lastMs = nowMs;
        _idleMs += step < kLongestStepMs ? step : kLongestStepMs;
        if (activity) _idleMs = 0;
        if (_idleMs >= kOffMs) return State::Expired;
        return _idleMs >= kDimMs ? State::Dimmed : State::Active;
    }

private:
    uint32_t _lastMs = 0;
    uint32_t _idleMs = 0;
};

// MAX17048 register conversions.
constexpr int gaugeMillivolts(const uint16_t vcellRegister) {
    return int(vcellRegister * 5U / 64U);  // 78.125 uV per bit
}

constexpr int gaugePercent(const uint16_t socRegister) {
    const int percent = (socRegister + 128) >> 8;
    return percent > 100 ? 100 : percent;
}

} // namespace numos::board
