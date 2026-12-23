// SPDX-License-Identifier: GPL-3.0-or-later
// Port of NumOS (NeoCalculator) to the ESP32-S31 calculator board, 2026.

#pragma once

// Pin map of the ESP32-S31-WROOM-3 calculator board, taken from the schematic
// netlist (calc-v15-netlist.net). Arduino-free so host tests can include it.

#include <array>
#include <cstdint>

namespace numos::board {

// ── Display D270N1012V2 (ILI8961), parallel RGB565 ──
// Index = bit of the RGB565 word: B3..B7, G2..G7, R3..R7.
inline constexpr std::array<int8_t, 16> kLcdData = {
    8, 9, 10, 11, 12,
    13, 14, 15, 16, 17, 18,
    19, 20, 21, 22, 23};
inline constexpr int kLcdPclk = 40;
inline constexpr int kLcdDe = 43;
inline constexpr int kLcdHsync = 44;
inline constexpr int kLcdVsync = 45;
inline constexpr int kLcdSpiCs = 46;    // CENB
inline constexpr int kLcdSpiClk = 47;   // SCL
inline constexpr int kLcdSpiData = 48;  // SDA
inline constexpr int kLcdStandbyN = 49; // STBYB, low = standby
inline constexpr int kLcdPower = 25;    // TPS22917 ON, high = panel powered
inline constexpr int kBacklight = 50;   // TPS61169 CTRL, PWM

// ── I2C: TCA8418 keypad and MAX17048 fuel gauge ──
inline constexpr int kI2cScl = 6;
inline constexpr int kI2cSda = 7;
inline constexpr int kKeyIntN = 2;
inline constexpr int kKeyResetN = 24;
inline constexpr uint8_t kKeypadAddress = 0x34;
inline constexpr uint8_t kGaugeAddress = 0x36;

// ── Power: key SW10, BQ24074 charger, USB-C CC sense ──
inline constexpr int kPowerKeyN = 3;    // LP GPIO, wakes from deep sleep
inline constexpr int kChargingN = 4;    // CHG, open drain
inline constexpr int kUsbPowerN = 5;    // PGOOD, open drain, LP GPIO
inline constexpr int kChargerEn1 = 38;
inline constexpr int kChargerEn2 = 39;
inline constexpr int kCc1Sense = 42;
inline constexpr int kCc2Sense = 52;

// Kept free: USB 33/34, UART0 58/59, JTAG 54-57, straps 36/37/60/61.

} // namespace numos::board
