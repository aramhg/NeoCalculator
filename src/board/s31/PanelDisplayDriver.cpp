// SPDX-License-Identifier: GPL-3.0-or-later
// Port of NumOS (NeoCalculator) to the ESP32-S31 calculator board, 2026.

#include "../../Config.h"

#if NUMOS_BOARD_CALC_S31

#include "PanelDisplayDriver.h"

#include <Arduino.h>

#include "BoardPins.h"

namespace {

constexpr uint32_t kBacklightHz = 20'000;  // TPS61169 accepts 5..100 kHz
constexpr uint8_t kBacklightBits = 10;

} // namespace

void DisplayDriver::begin() {
    forceBacklightOff();
    for (int attempt = 0; attempt < 3 && !_panel.ready(); ++attempt) {
        const esp_err_t error = _panel.powerOn();
        Serial.printf("[LCD] ILI8961 RGB panel: %s\n", esp_err_to_name(error));
    }
    if (_panel.ready()) return;
    // No picture is possible: three blinks of the backlight tell the user.
    for (int blink = 0; blink < 3; ++blink) {
        setBacklightLevel(numos::display::kMaximumBacklight / 2);
        delay(200);
        forceBacklightOff();
        delay(200);
    }
}

void DisplayDriver::initLvgl(void* buffer1, void* buffer2,
                             const uint32_t bufferBytes) {
    lv_display_t* display = lv_display_create(SCREEN_WIDTH, SCREEN_HEIGHT);
    if (!display) {
        Serial.println("[LVGL] ERROR: lv_display_create() failed");
        return;
    }
    lv_display_set_user_data(display, this);
    lv_display_set_flush_cb(display, lvglFlushCb);
    lv_display_set_buffers(display, buffer1, buffer2, bufferBytes,
                           LV_DISPLAY_RENDER_MODE_PARTIAL);
    setBacklightLevel(setting_brightness);
}

void DisplayDriver::setBacklightLevel(const uint8_t level) {
    constexpr uint32_t maximum = numos::display::kMaximumBacklight;
    constexpr uint32_t fullDuty = 1U << kBacklightBits;
    if (level == 0) {
        forceBacklightOff();
        return;
    }
    if (_backlightLevel == 0) {
        ledcAttach(numos::board::kBacklight, kBacklightHz, kBacklightBits);
    }
    _backlightLevel = level > maximum ? uint8_t(maximum) : level;
    ledcWrite(numos::board::kBacklight, _backlightLevel * fullDuty / maximum);
}

void DisplayDriver::forceBacklightOff() {
    if (_backlightLevel != 0) ledcDetach(numos::board::kBacklight);
    _backlightLevel = 0;
    pinMode(numos::board::kBacklight, OUTPUT);
    digitalWrite(numos::board::kBacklight, LOW);
}

void DisplayDriver::powerOff() {
    forceBacklightOff();
    _panel.powerOff();
}

void DisplayDriver::lvglFlushCb(lv_display_t* display, const lv_area_t* area,
                                uint8_t* pixels) {
    auto* self = static_cast<DisplayDriver*>(lv_display_get_user_data(display));
    if (self) {
        self->_panel.draw(area->x1, area->y1, area->x2 + 1, area->y2 + 1,
                          reinterpret_cast<const uint16_t*>(pixels));
    }
    lv_display_flush_ready(display);
}

#endif
