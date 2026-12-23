// SPDX-License-Identifier: GPL-3.0-or-later
// Port of NumOS (NeoCalculator) to the ESP32-S31 calculator board, 2026.

#include "../../Config.h"

#if NUMOS_BOARD_CALC_S31

#include "Tca8418.h"

#include <Arduino.h>
#include <Wire.h>

#include "BoardPins.h"
#include "KeyLayout.h"

namespace numos::board {

namespace {

constexpr uint8_t kRegConfig = 0x01;
constexpr uint8_t kRegInterruptStatus = 0x02;
constexpr uint8_t kRegKeyEvent = 0x04;
constexpr uint8_t kRegMatrixRows = 0x1D;
constexpr uint8_t kRegMatrixColumnsLow = 0x1E;
constexpr uint8_t kRegMatrixColumnsHigh = 0x1F;

constexpr uint8_t kConfigKeyInterrupt = 0x01;
constexpr uint8_t kConfigOverflowInterrupt = 0x08;
constexpr uint8_t kConfig = kConfigKeyInterrupt | kConfigOverflowInterrupt;
constexpr uint8_t kStatusOverflow = 0x08;
constexpr uint8_t kStatusAll = 0x1F;

} // namespace

bool Tca8418::write(const uint8_t reg, const uint8_t value) {
    Wire.beginTransmission(kKeypadAddress);
    Wire.write(reg);
    Wire.write(value);
    return Wire.endTransmission() == 0;
}

bool Tca8418::read(const uint8_t reg, uint8_t& value) {
    Wire.beginTransmission(kKeypadAddress);
    Wire.write(reg);
    if (Wire.endTransmission(false) != 0) return false;
    if (Wire.requestFrom(kKeypadAddress, uint8_t(1)) != 1) return false;
    value = uint8_t(Wire.read());
    return true;
}

bool Tca8418::begin() {
    pinMode(kKeyIntN, INPUT);  // 10 k pull-up on the board
    pinMode(kKeyResetN, OUTPUT);
    digitalWrite(kKeyResetN, LOW);
    delayMicroseconds(500);    // 120 us minimum, same for the recovery
    digitalWrite(kKeyResetN, HIGH);
    delayMicroseconds(500);

    _present =
        write(kRegMatrixRows, usedTcaRows()) &&
        write(kRegMatrixColumnsLow, uint8_t(usedTcaColumns() & 0xFFU)) &&
        write(kRegMatrixColumnsHigh, uint8_t(usedTcaColumns() >> 8U)) &&
        write(kRegInterruptStatus, kStatusAll) &&
        write(kRegConfig, kConfig);
    return _present;
}

void Tca8418::stop() {
    if (!_present) return;
    write(kRegConfig, 0);
    write(kRegMatrixRows, 0);
    write(kRegMatrixColumnsLow, 0);
    write(kRegMatrixColumnsHigh, 0);
    TcaEvent dropped;
    for (int i = 0; i < 10 && read(dropped); ++i) {}
    write(kRegInterruptStatus, kStatusAll);
    _present = false;
}

bool Tca8418::healthy() {
    uint8_t config = 0;
    if (_present && (!read(kRegConfig, config) || config != kConfig)) {
        _present = false;
    }
    return _present;
}

bool Tca8418::pending() const {
    return _present && digitalRead(kKeyIntN) == LOW;
}

bool Tca8418::read(TcaEvent& event) {
    uint8_t raw = 0;
    if (!read(kRegKeyEvent, raw) || raw == 0) return false;
    event.code = raw & 0x7FU;
    event.pressed = (raw & 0x80U) != 0;
    return true;
}

bool Tca8418::acknowledge() {
    uint8_t status = 0;
    if (!read(kRegInterruptStatus, status)) return false;
    write(kRegInterruptStatus, status);
    return (status & kStatusOverflow) != 0;
}

} // namespace numos::board

#endif
