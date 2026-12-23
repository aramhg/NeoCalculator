// SPDX-License-Identifier: GPL-3.0-or-later
// Port of NumOS (NeoCalculator) to the ESP32-S31 calculator board, 2026.

#pragma once

// TCA8418 keypad controller: scans and debounces the matrix by itself and
// queues up to 10 press/release events.

#include <cstdint>

namespace numos::board {

struct TcaEvent {
    uint8_t code = 0;      // ROW * 10 + COL + 1
    bool pressed = false;
};

class Tca8418 {
public:
    // Resets the chip and enables only the wired rows and columns.
    bool begin();
    // Stops scanning so that a pressed key cannot hold INT low during sleep.
    void stop();
    // INT is low while events wait.
    bool pending() const;
    // False once the chip stops answering or has lost its configuration.
    // Marks it as absent, so that begin() can be tried again.
    bool healthy();
    // Returns false when the queue is empty or the bus failed.
    bool read(TcaEvent& event);
    // Clears the interrupt; returns true if events were lost.
    bool acknowledge();
    bool present() const { return _present; }

private:
    bool write(uint8_t reg, uint8_t value);
    bool read(uint8_t reg, uint8_t& value);
    bool _present = false;
};

} // namespace numos::board
