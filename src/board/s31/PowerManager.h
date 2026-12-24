// SPDX-License-Identifier: GPL-3.0-or-later
// Port of NumOS (NeoCalculator) to the ESP32-S31 calculator board, 2026.

#pragma once

// Power key, deep sleep, BQ24074 charger and MAX17048 fuel gauge.

#include <cstdint>

#include "PowerPolicy.h"

namespace numos::board {

enum class PowerRequest {
    None,
    Back,          // short press
    Off,           // long press, or nobody uses the calculator
    BatteryEmpty,  // tell the user, then turn off
};

class PowerManager {
public:
    // First call in setup(). Returns only if the calculator must turn on; a
    // false wake-up goes back to sleep, a USB plug-in only sets up charging.
    void begin();

    // True if the power key woke the calculator from deep sleep.
    bool wokeByKey() const { return _wokeByKey; }

    // Call from loop(). `activity` = a key was used since the last call.
    PowerRequest update(uint32_t nowMs, bool activity);

    // True for the last seconds before the automatic switch-off.
    bool dimmed() const { return _dimmed; }

    // The display and keypad must already be off. Without USB this is deep
    // sleep. With USB the chip stays awake so that charging current and
    // firmware update keep working, and sleeps when the cable is removed.
    [[noreturn]] void turnOff();

private:
    void updateCharger();
    void updateGauge();
    [[noreturn]] void waitOnUsb();
    [[noreturn]] void deepSleep();

    ChargeCurrentSelector _current;
    PowerKeyWatcher _key;
    EmptyBatteryDetector _empty;
    IdleTimer _idle;
    int _batteryMillivolts = 0;
    bool _batteryEmpty = false;
    bool _dimmed = false;
    uint32_t _lastChargerMs = 0;
    uint32_t _lastGaugeMs = 0;
    bool _highCurrent = false;
    bool _gaugeReady = false;
    bool _wokeByKey = false;
};

PowerManager& powerManager();

} // namespace numos::board
