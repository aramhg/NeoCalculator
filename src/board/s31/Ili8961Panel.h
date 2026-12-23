// SPDX-License-Identifier: GPL-3.0-or-later
// Port of NumOS (NeoCalculator) to the ESP32-S31 calculator board, 2026.

#pragma once

// D270N1012V2: 2.7" 320x240 RGB-stripe panel, ILI8961 controller. The
// controller has no frame memory: the LCD peripheral streams a frame buffer
// from PSRAM all the time, and a 3-wire serial port sets the registers.

#include <cstdint>
#include <esp_err.h>
#include <esp_lcd_panel_ops.h>

namespace numos::board {

class Ili8961Panel {
public:
    static constexpr uint16_t kWidth = 320;
    static constexpr uint16_t kHeight = 240;

    // Drives every panel pin to the level that is safe while it is unpowered.
    static void holdUnpowered();

    // Power, RGB stream (black), registers, standby exit. Backlight not included.
    esp_err_t powerOn();
    // Standby entry, stream stop, power off.
    void powerOff();
    bool ready() const { return _panel != nullptr; }

    // Copies RGB565 pixels into the frame buffer; end coordinates exclusive.
    void draw(int x0, int y0, int x1, int y1, const uint16_t* pixels);

    // Raw register write, used at init and by the `LCD` serial command.
    // The controller latches it at the next VSYNC, so the stream must run.
    static void writeRegister(uint8_t address, uint8_t value);

private:
    esp_lcd_panel_handle_t _panel = nullptr;
};

} // namespace numos::board
