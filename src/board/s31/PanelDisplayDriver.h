// SPDX-License-Identifier: GPL-3.0-or-later
// Port of NumOS (NeoCalculator) to the ESP32-S31 calculator board, 2026.

#pragma once

// LVGL display on the RGB panel. Same interface as the stock TFT_eSPI driver
// as far as SystemApp, SettingsApp and MainMenu use it.

#include <cstdint>
#include <lvgl.h>

#include "Ili8961Panel.h"

class DisplayDriver {
public:
    void begin();
    void initLvgl(void* buffer1, void* buffer2, uint32_t bufferBytes);

    // Level 0..kMaximumBacklight, the scale of the brightness setting.
    void setBacklightLevel(uint8_t level);
    void forceBacklightOff();
    uint8_t backlightLevel() const { return _backlightLevel; }

    // Backlight, panel and panel supply off.
    void powerOff();

    static void lvglFlushCb(lv_display_t* display, const lv_area_t* area,
                            uint8_t* pixels);

private:
    numos::board::Ili8961Panel _panel;
    uint8_t _backlightLevel = 0;
};
