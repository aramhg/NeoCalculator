// SPDX-License-Identifier: GPL-3.0-or-later
// Port of NumOS (NeoCalculator) to the ESP32-S31 calculator board, 2026.

#pragma once

// Turns TCA8418 events into the row masks that the stock keypad scanner
// expects. Arduino-free: host tests drive it directly.

#include <array>
#include <cstdint>

#include "../../input/ProductionKeypadScanner.h"
#include "KeyLayout.h"

namespace numos::board {

class KeypadBridge {
public:
    using Scanner = input::ProductionKeypadScanner;

    // The TCA8418 has already debounced the key, so one sample is enough.
    static constexpr input::ProductionScannerConfig scannerConfig() {
        input::ProductionScannerConfig config{};
        config.debounceIntegratorMax = 1;
        return config;
    }

    // Applied one event at a time: a press and its release that arrive in the
    // same batch must still produce both.
    bool apply(Scanner& scanner, const uint8_t tcaCode, const bool pressed,
               const uint32_t nowMs) {
        if (tcaCode >= kStockIndexByTcaCode.size()) return false;
        const uint8_t index = kStockIndexByTcaCode[tcaCode];
        if (index == kNoKey) return false;
        const uint8_t row = uint8_t(index / Scanner::kColumns);
        const uint16_t bit = uint16_t(1U << (index % Scanner::kColumns));
        if (pressed) {
            _rows[row] |= bit;
        } else {
            _rows[row] &= uint16_t(~bit);
        }
        scanner.ingestRow(row, _rows[row], nowMs);
        return true;
    }

    // Periodic refresh; the scanner derives auto-repeat from it.
    void refresh(Scanner& scanner, const uint32_t nowMs) const {
        for (uint8_t row = 0; row < Scanner::kRows; ++row) {
            scanner.ingestRow(row, _rows[row], nowMs);
        }
    }

    // After lost events the real key state is unknown: treat all as released.
    void releaseAll(Scanner& scanner, const uint32_t nowMs) {
        _rows = {};
        refresh(scanner, nowMs);
    }

private:
    std::array<uint16_t, Scanner::kRows> _rows{};
};

} // namespace numos::board
