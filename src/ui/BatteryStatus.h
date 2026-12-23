// SPDX-License-Identifier: GPL-3.0-or-later
// Port of NumOS (NeoCalculator) to the ESP32-S31 calculator board, 2026.

#pragma once

// Battery state for the status bars, and the badge that shows it. The board
// code writes the state; without board code it stays unknown.

#include <lvgl.h>

namespace ui {

struct BatteryStatus {
    int percent = -1;       // -1 = unknown
    bool charging = false;

    bool operator==(const BatteryStatus& other) const {
        return percent == other.percent && charging == other.charging;
    }
};

BatteryStatus& batteryStatus();

// Battery outline with the percentage inside and a bolt while charging.
lv_obj_t* createBatteryBadge(lv_obj_t* parent, lv_color_t color);
void updateBatteryBadge(lv_obj_t* badge, lv_color_t color);

inline constexpr int kBatteryBadgeWidth = 36;

} // namespace ui
