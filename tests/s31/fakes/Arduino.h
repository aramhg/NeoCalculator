// SPDX-License-Identifier: GPL-3.0-or-later
// Port of NumOS (NeoCalculator) to the ESP32-S31 calculator board, 2026.

#pragma once

// Host stand-in for the Arduino core: GPIO levels, virtual time and a hook
// that lets a test act as the outside world while the firmware waits.

#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <map>
#include <string>
#include <vector>

constexpr int LOW = 0, HIGH = 1;
constexpr int INPUT = 1, OUTPUT = 3, INPUT_PULLUP = 5;

struct GpioWrite {
    int pin;
    int level;
};

struct FakeBoard {
    uint64_t microseconds = 0;
    std::map<int, int> mode;
    std::map<int, int> output;          // written latches
    std::map<int, int> input;           // driven from outside; default high
    std::map<int, int> millivolts;
    std::vector<GpioWrite> writes;
    std::function<void()> onTimePasses;
};

inline FakeBoard fake;

inline void advance(const uint64_t us) {
    fake.microseconds += us;
    if (fake.onTimePasses) fake.onTimePasses();
}

inline uint32_t millis() { return uint32_t(fake.microseconds / 1000); }
inline uint32_t micros() { return uint32_t(fake.microseconds); }
inline void delay(const uint32_t ms) {
    for (uint32_t i = 0; i < ms; ++i) advance(1000);
}
inline void delayMicroseconds(const uint32_t us) { fake.microseconds += us; }
inline void pinMode(const int pin, const int mode) { fake.mode[pin] = mode; }
inline void digitalWrite(const int pin, const int level) {
    fake.output[pin] = level;
    fake.writes.push_back({pin, level});
}
inline int digitalRead(const int pin) {
    const auto it = fake.input.find(pin);
    return it == fake.input.end() ? HIGH : it->second;
}
inline int32_t analogReadMilliVolts(const int pin) {
    return fake.millivolts[pin];
}

struct FakeSerial {
    void println(const char*) {}
    void printf(const char*, ...) {}
    void flush() {}
};
inline FakeSerial Serial;
