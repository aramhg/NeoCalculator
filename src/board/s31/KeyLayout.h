// SPDX-License-Identifier: GPL-3.0-or-later
// Port of NumOS (NeoCalculator) to the ESP32-S31 calculator board, 2026.

#pragma once

// 49-key layout of the ESP32-S31 board (9 rows x 6 columns on a TCA8418).
//
// NumOS identifies a key by its position in the stock 5x10 matrix, and every
// legend, SHIFT/ALPHA plane and auto-repeat rule hangs off that position. The
// board therefore only translates a TCA8418 key code into the stock position
// that carries the wanted key; everything above the scanner stays stock.
//
// The stock keypad has 50 keys, this board 49 plus POWER. '>' has no key of
// its own: it is SHIFT + '<'. See boardPlaneDefinition() for the details.

#include <array>
#include <cstddef>
#include <cstdint>

#include "../../input/KeyCodes.h"
#include "../../input/generated/ProductionKeypadMap.generated.h"

namespace numos::board {

struct BoardKey {
    uint8_t switchNumber;  // SWn on the PCB
    uint8_t tcaRow;        // TCA8418 ROW
    uint8_t tcaColumn;     // TCA8418 COL
    KeyCode key;           // primary function
};

// Read it as the keypad looks from the front.
inline constexpr std::array<BoardKey, 49> kBoardKeys = {{
    {4, 0, 9, KeyCode::SHIFT}, {5, 6, 9, KeyCode::ALPHA},
    {6, 2, 9, KeyCode::LEFT}, {7, 3, 9, KeyCode::UP},
    {8, 4, 9, KeyCode::RIGHT}, {9, 5, 9, KeyCode::HOME},

    {12, 0, 7, KeyCode::TOOLBOX}, {13, 6, 7, KeyCode::VAR},
    {11, 3, 7, KeyCode::DOWN},
    {14, 4, 7, KeyCode::FORMAT}, {15, 5, 7, KeyCode::BACK},

    {16, 0, 6, KeyCode::VAR_X}, {17, 6, 6, KeyCode::FRAC},
    {18, 2, 6, KeyCode::SQRT}, {19, 3, 6, KeyCode::POW},
    {20, 4, 6, KeyCode::SQUARE}, {21, 5, 6, KeyCode::LOG},

    {22, 0, 0, KeyCode::LN}, {23, 6, 0, KeyCode::SIN},
    {24, 2, 0, KeyCode::COS}, {25, 3, 0, KeyCode::TAN},
    {26, 4, 0, KeyCode::STO}, {27, 5, 0, KeyCode::CONST_PI},

    {28, 0, 1, KeyCode::CONST_E}, {29, 6, 1, KeyCode::LPAREN},
    {30, 2, 1, KeyCode::RPAREN}, {31, 3, 1, KeyCode::COMMA},
    {32, 4, 1, KeyCode::EQUAL}, {33, 5, 1, KeyCode::LESS},

    {34, 0, 3, KeyCode::NUM_7}, {35, 6, 3, KeyCode::NUM_8},
    {36, 3, 3, KeyCode::NUM_9}, {37, 4, 3, KeyCode::DEL},
    {38, 5, 3, KeyCode::AC},

    {39, 0, 2, KeyCode::NUM_4}, {40, 6, 2, KeyCode::NUM_5},
    {41, 3, 2, KeyCode::NUM_6}, {42, 4, 2, KeyCode::MUL},
    {43, 5, 2, KeyCode::DIVIDE},

    {44, 0, 4, KeyCode::NUM_1}, {45, 6, 4, KeyCode::NUM_2},
    {46, 3, 4, KeyCode::NUM_3}, {47, 4, 4, KeyCode::ADD},
    {48, 5, 4, KeyCode::SUB},

    {49, 0, 5, KeyCode::NUM_0}, {50, 6, 5, KeyCode::DOT},
    {51, 3, 5, KeyCode::EXP}, {52, 4, 5, KeyCode::NEGATE},
    {53, 5, 5, KeyCode::EXE},
}};

// TCA8418 datasheet, table 1: code = ROW * 10 + COL + 1.
constexpr uint8_t tcaKeyCode(const BoardKey& key) {
    return static_cast<uint8_t>(key.tcaRow * 10U + key.tcaColumn + 1U);
}

constexpr uint8_t usedTcaRows() {
    uint8_t mask = 0;
    for (const auto& key : kBoardKeys) mask |= uint8_t(1U << key.tcaRow);
    return mask;
}

constexpr uint16_t usedTcaColumns() {
    uint16_t mask = 0;
    for (const auto& key : kBoardKeys) mask |= uint16_t(1U << key.tcaColumn);
    return mask;
}

inline constexpr uint8_t kNoKey = 0xFF;

constexpr uint8_t stockIndexOf(const KeyCode key) {
    for (std::size_t i = 0; i < input::kProductionKeypadMap.size(); ++i) {
        if (input::kProductionKeypadMap[i].keyCode == key) return uint8_t(i);
    }
    return kNoKey;
}

// TCA8418 key code (1..80) -> stock position (row * 10 + column), or kNoKey.
inline constexpr std::array<uint8_t, 81> kStockIndexByTcaCode = [] {
    std::array<uint8_t, 81> table{};
    for (auto& entry : table) entry = kNoKey;
    for (const auto& key : kBoardKeys) {
        table[tcaKeyCode(key)] = stockIndexOf(key.key);
    }
    return table;
}();

// SHIFT/ALPHA planes that differ from the stock keypad because '>' is gone.
// Every symbol of the removed key stays reachable:
//   '>'  SHIFT + '<'            (was: '<=')
//   '<=' SHIFT + ALPHA + '<'    (stock)
//   '>=' SHIFT + ALPHA + '='    (was: '!=', still on SHIFT + '=')
//   'T'  ALPHA + VAR            (was: same as VAR)
// The code editor keeps SHIFT + ALPHA for capitals; there '<=' and '>=' are
// typed as two characters.
constexpr const input::KeyPlaneDefinition& boardPlaneDefinition(
    const std::array<std::array<input::KeyPlaneDefinition, 4>, 50>& planes,
    const std::size_t index, const input::KeyPlane plane) {
    using input::KeyPlane;
    using input::SemanticId;
    constexpr auto at = [](const KeyPlane p) { return std::size_t(p); };
    const auto& removed = planes[stockIndexOf(KeyCode::GREATER)];
    const auto& stock = planes[index][at(plane)];
    if (index == stockIndexOf(KeyCode::LESS) && plane == KeyPlane::Shift) {
        return removed[at(KeyPlane::Primary)];
    }
    if (index == stockIndexOf(KeyCode::EQUAL) &&
        plane == KeyPlane::ShiftAlpha &&
        stock.semantic == planes[index][at(KeyPlane::Shift)].semantic) {
        return removed[at(KeyPlane::Shift)];
    }
    if (index == stockIndexOf(KeyCode::VAR)) {
        if (plane == KeyPlane::Alpha) return removed[at(KeyPlane::Alpha)];
        const auto& capital = removed[at(KeyPlane::ShiftAlpha)];
        if (plane == KeyPlane::ShiftAlpha &&
            capital.semantic == SemanticId::code_T) {
            return capital;
        }
    }
    return stock;
}

static_assert(usedTcaRows() == 0b0111'1101, "ROW1 and ROW7 are not wired");
static_assert(usedTcaColumns() == 0b10'1111'1111, "COL8 is not wired");

} // namespace numos::board
