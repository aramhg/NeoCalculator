// SPDX-License-Identifier: GPL-3.0-or-later
// Port of NumOS (NeoCalculator) to the ESP32-S31 calculator board, 2026.

#pragma once

// I2C bus with register-level models of the TCA8418 and the MAX17048.

#include <deque>

#include "Arduino.h"

struct FakeTca8418 {
    uint8_t registers[0x30] = {};
    std::deque<uint8_t> fifo;
    bool overflow = false;

    void key(const uint8_t code, const bool pressed) {
        if ((registers[0x01] & 0x01) == 0) return;
        if (fifo.size() == 10) {
            overflow = true;
        } else {
            fifo.push_back(uint8_t(code | (pressed ? 0x80 : 0)));
        }
        registers[0x02] |= overflow ? 0x09 : 0x01;
        updateInterrupt();
    }
    void updateInterrupt() {
        fake.input[2] = (registers[0x02] & 0x09) != 0 ? LOW : HIGH;
    }
    uint8_t read(const uint8_t reg) {
        if (reg == 0x04) {
            if (fifo.empty()) return 0;
            const uint8_t event = fifo.front();
            fifo.pop_front();
            return event;
        }
        return registers[reg];
    }
    void write(const uint8_t reg, const uint8_t value) {
        if (reg == 0x02) {
            // Write 1 to clear; K_INT stays while the queue holds events.
            registers[2] = uint8_t(registers[2] & ~value);
            if (!fifo.empty()) registers[2] |= 0x01;
            if (value & 0x08) overflow = false;
        } else {
            registers[reg] = value;
        }
        updateInterrupt();
    }
};

struct FakeMax17048 {
    bool batteryPresent = true;
    uint16_t soc = 0x5780;  // 87.5 %
    uint16_t config = 0x971C;
    uint16_t vcell = 0xC000;  // 3.84 V
};

struct FakeWire {
    FakeTca8418 keypad;
    FakeMax17048 gauge;
    bool running = false;
    bool keypadPresent = true;

    bool begin(int, int, uint32_t) { return running = true; }
    void end() { running = false; }
    void beginTransmission(const uint8_t address) {
        _address = address;
        _sent.clear();
    }
    void write(const uint8_t byte) { _sent.push_back(byte); }
    int endTransmission(bool = true) {
        if (_address == 0x34 && !keypadPresent) return 2;
        if (_address == 0x34) {
            if (_sent.size() == 2) keypad.write(_sent[0], _sent[1]);
        } else if (_address == 0x36 && gauge.batteryPresent) {
            if (_sent.size() == 3 && _sent[0] == 0x0C) {
                gauge.config = uint16_t(_sent[1] << 8 | _sent[2]);
            }
        } else {
            return 2;
        }
        _register = _sent[0];
        return 0;
    }
    uint8_t requestFrom(const uint8_t address, const uint8_t count) {
        _received.clear();
        if (address == 0x34) {
            _received.push_back(keypad.read(_register));
        } else {
            if (!gauge.batteryPresent) return 0;
            const uint16_t value =
                _register == 0x04   ? gauge.soc
                : _register == 0x02 ? gauge.vcell
                                    : gauge.config;
            _received.push_back(uint8_t(value >> 8));
            _received.push_back(uint8_t(value));
        }
        return count;
    }
    int read() {
        const uint8_t byte = _received.front();
        _received.pop_front();
        return byte;
    }

private:
    uint8_t _address = 0;
    uint8_t _register = 0;
    std::vector<uint8_t> _sent;
    std::deque<uint8_t> _received;
};
inline FakeWire Wire;
