// SPDX-License-Identifier: GPL-3.0-or-later
// Port of NumOS (NeoCalculator) to the ESP32-S31 calculator board, 2026.

#pragma once

#include <cstdint>

// Leaving the firmware is an exception on the host.
struct DeepSleepEntered {
    uint64_t wakePins;
};
struct Restarted {};

enum { ESP_SLEEP_WAKEUP_EXT1 = 3 };
enum esp_sleep_ext1_wakeup_mode_t { ESP_EXT1_WAKEUP_ANY_LOW = 0 };
#define BIT(n) (1UL << (n))
#define BIT64(n) (1ULL << (n))

inline uint32_t fakeWakeupCauses = 0;
inline uint64_t fakeWakePins = 0;
inline uint64_t fakeWakeStatus = 0;
inline uint64_t esp_sleep_get_ext1_wakeup_status() { return fakeWakeStatus; }

inline uint32_t esp_sleep_get_wakeup_causes() { return fakeWakeupCauses; }
inline int esp_sleep_enable_ext1_wakeup_io(const uint64_t pins,
                                           esp_sleep_ext1_wakeup_mode_t) {
    fakeWakePins = pins;
    return 0;
}
[[noreturn]] inline void esp_deep_sleep_start() {
    throw DeepSleepEntered{fakeWakePins};
}
[[noreturn]] inline void esp_restart() { throw Restarted{}; }
