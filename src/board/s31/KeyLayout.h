// SPDX-License-Identifier: GPL-3.0-or-later
// Port of NumOS (NeoCalculator) to the ESP32-S31 calculator board, 2026.

#pragma once

// 49-key layout of the ESP32-S31 board (9 rows x 6 columns on a TCA8418),
// with the legends of the Deli DL-1710 keypad that is fitted to it.
//
// NumOS identifies a key by its position in the stock 5x10 matrix. The board
// translates a TCA8418 key code into such a position ("carrier") and replaces
// the four planes (plain, SHIFT, ALPHA, SHIFT+ALPHA) of all positions. A key
// that exists on the stock keypad keeps its own position, so that auto-repeat
// works as before; the others borrow positions that this keypad does not need.

#include <array>
#include <cstddef>
#include <cstdint>

#include "../../input/KeyCodes.h"
#include "../../input/PhysicalKeyRoute.h"
#include "../../input/generated/ProductionKeypadMap.generated.h"

namespace numos::board {

// Functions printed on this keypad that NumOS has no single key for. They
// travel as semantic ids above the generated ones; see KeyActions.cpp.
enum class Action : uint16_t {
    First = 0x400,
    Square = First, Cube, Reciprocal, PowerOfE, CubeRoot, NthRoot,
    Combinations, Permutations, Hyperbolic, Round, Random, Percent,
    AbsoluteValue, Integral, Derivative, ImaginaryUnit, Infinity,
    AngleUnit, ToggleAngleMode, EngineeringBack,
    Recall, MemoryAdd, MemorySubtract, Settings, Polar, Rectangular,
    End,
};

constexpr bool isAction(const input::SemanticId semantic) {
    return uint16_t(semantic) >= uint16_t(Action::First) &&
           uint16_t(semantic) < uint16_t(Action::End);
}

namespace layout {

using input::KeyPlane;
using input::KeyPlaneDefinition;
using input::SemanticId;

constexpr std::size_t indexOf(const KeyCode key) {
    for (std::size_t i = 0; i < input::kProductionKeypadMap.size(); ++i) {
        if (input::kProductionKeypadMap[i].keyCode == key) return i;
    }
    return input::kProductionKeypadMap.size();
}

// A function of the stock keypad, wherever it sits there.
constexpr KeyPlaneDefinition stock(const KeyCode key,
                                   const KeyPlane plane = KeyPlane::Primary) {
    return input::kMathPlaneDefinitions[indexOf(key)][std::size_t(plane)];
}
constexpr KeyPlaneDefinition stockShift(const KeyCode key) {
    return stock(key, KeyPlane::Shift);
}
// A plain stock function on a SHIFT or ALPHA plane: ends that modifier.
constexpr KeyPlaneDefinition moved(const KeyCode key) {
    auto definition = stock(key);
    definition.consumesModifier = true;
    return definition;
}
// `code` serves the apps without a formula editor.
constexpr KeyPlaneDefinition act(const Action action,
                                 const KeyCode code = KeyCode::NONE) {
    return {SemanticId(uint16_t(action)), code, "", true};
}
constexpr KeyPlaneDefinition send(const KeyCode code) {
    return {SemanticId::none, code, "", true};
}
constexpr KeyPlaneDefinition nothing() { return send(KeyCode::NONE); }

inline constexpr char kLetterText[2][26][2] = {
    {"a", "b", "c", "d", "e", "f", "g", "h", "i", "j", "k", "l", "m",
     "n", "o", "p", "q", "r", "s", "t", "u", "v", "w", "x", "y", "z"},
    {"A", "B", "C", "D", "E", "F", "G", "H", "I", "J", "K", "L", "M",
     "N", "O", "P", "Q", "R", "S", "T", "U", "V", "W", "X", "Y", "Z"},
};

}  // namespace layout

struct BoardKey {
    uint8_t switchNumber;  // SWn on the PCB
    uint8_t tcaRow;        // TCA8418 ROW
    uint8_t tcaColumn;     // TCA8418 COL
    KeyCode carrier;       // stock position
    const char* legend;    // printed on the key

    // Formula editors.
    input::KeyPlaneDefinition plain;
    input::KeyPlaneDefinition shift;
    input::KeyPlaneDefinition alpha;       // for keys without a letter
    input::KeyPlaneDefinition shiftAlpha;
    char letter;                           // ALPHA + key, 0 = none

    // Program editors and search: text of the plain and SHIFT planes.
    // nullptr = same as in a formula editor.
    const char* text;
    const char* shiftText;
};

// Read it as the keypad looks from the front.
inline constexpr std::array<BoardKey, 49> kBoardKeys = [] {
    using namespace layout;
    using K = KeyCode;
    using A = Action;
    constexpr auto none = nothing();
    // SHIFT and ALPHA keep their function on every plane.
    constexpr auto same = [](const KeyCode key) { return stock(key); };
    return std::array<BoardKey, 49>{{
    {4, 0, 9, K::SHIFT, "SHIFT", same(K::SHIFT), same(K::SHIFT), same(K::SHIFT), same(K::SHIFT), 0, nullptr, nullptr},
    {5, 6, 9, K::ALPHA, "ALPHA", same(K::ALPHA), same(K::ALPHA), same(K::ALPHA), same(K::ALPHA), 0, nullptr, nullptr},
    {6, 2, 9, K::LEFT, "LEFT", same(K::LEFT), stockShift(K::LEFT), same(K::LEFT), stockShift(K::LEFT), 0, nullptr, nullptr},
    {7, 3, 9, K::UP, "UP", same(K::UP), stockShift(K::UP), same(K::UP), stockShift(K::UP), 0, nullptr, nullptr},
    {8, 4, 9, K::RIGHT, "RIGHT", same(K::RIGHT), stockShift(K::RIGHT), same(K::RIGHT), stockShift(K::RIGHT), 0, nullptr, nullptr},
    {9, 5, 9, K::HOME, "MODE", same(K::HOME), act(A::Settings), moved(K::TOOLBOX), none, 0, nullptr, nullptr},

    {12, 0, 7, K::BACK, "x^-1", act(A::Reciprocal), stockShift(K::MUL), moved(K::VAR), none, 0, "<", ">"},
    {13, 6, 7, K::VAR, "nCr", act(A::Combinations), act(A::Permutations), stockShift(K::FORMAT), none, 0, "=", "!"},
    {11, 3, 7, K::DOWN, "DOWN", same(K::DOWN), stockShift(K::DOWN), same(K::DOWN), stockShift(K::DOWN), 0, nullptr, nullptr},
    {14, 4, 7, K::FORMAT, "Pol(", act(A::Polar), act(A::Rectangular), stockShift(K::DOT), none, 0, ":", "\""},
    {15, 5, 7, K::CONST_E, "x^3", act(A::Cube), act(A::CubeRoot), act(A::ImaginaryUnit), none, 0, "_", "'"},

    {16, 0, 6, K::FRAC, "a b/c", same(K::FRAC), moved(K::FORMAT), act(A::Infinity), none, 0, "[", "]"},
    {17, 6, 6, K::SQRT, "sqrt", same(K::SQRT), act(A::AbsoluteValue), moved(K::LESS), stockShift(K::LESS), 0, "sqrt(", "abs("},
    {18, 2, 6, K::SQUARE, "x^2", act(A::Square, K::SQUARE), none, moved(K::GREATER), stockShift(K::GREATER), 0, "{", "}"},
    {19, 3, 6, K::POW, "^", same(K::POW), act(A::NthRoot), none, none, 0, "^", "#"},
    {20, 4, 6, K::LOG, "log", same(K::LOG), moved(K::EXP), stockShift(K::LOG), none, 0, "log(", "@"},
    {21, 5, 6, K::LN, "ln", same(K::LN), act(A::PowerOfE), moved(K::CONST_E), none, 0, "ln(", "exp("},

    {22, 0, 0, K::NEGATE, "(-)", same(K::NEGATE), none, none, none, 'A', "-", "|"},
    {23, 6, 0, K::LESS, "DMS", act(A::AngleUnit), send(K::FORMAT_MENU), none, none, 'B', "%", "&"},
    {24, 2, 0, K::TOOLBOX, "hyp", act(A::Hyperbolic), none, none, none, 'C', "\\", "$"},
    {25, 3, 0, K::SIN, "sin", same(K::SIN), stockShift(K::SIN), none, none, 'D', "sin(", "asin("},
    {26, 4, 0, K::COS, "cos", same(K::COS), stockShift(K::COS), none, none, 'E', "cos(", "acos("},
    {27, 5, 0, K::TAN, "tan", same(K::TAN), stockShift(K::TAN), none, none, 'F', "tan(", "atan("},

    {28, 0, 1, K::STO, "RCL", act(A::Recall), moved(K::STO), none, none, 0, "", ""},
    {29, 6, 1, K::EQUAL, "ENG", stockShift(K::EXP), act(A::EngineeringBack), none, none, 0, "?", ""},
    {30, 2, 1, K::LPAREN, "(", same(K::LPAREN), stockShift(K::LPAREN), none, none, 0, "(", "["},
    {31, 3, 1, K::RPAREN, ")", same(K::RPAREN), stockShift(K::RPAREN), none, none, 'X', ")", "]"},
    {32, 4, 1, K::COMMA, ",", same(K::COMMA), stockShift(K::COMMA), none, none, 'Y', ",", ";"},
    {33, 5, 1, K::CONST_PI, "M+", act(A::MemoryAdd), act(A::MemorySubtract), none, none, 'M', "", ""},

    {34, 0, 3, K::NUM_7, "7", same(K::NUM_7), none, none, none, 'G', nullptr, nullptr},
    {35, 6, 3, K::NUM_8, "8", same(K::NUM_8), none, none, none, 'H', nullptr, nullptr},
    {36, 3, 3, K::NUM_9, "9", same(K::NUM_9), none, none, none, 'I', nullptr, nullptr},
    {37, 4, 3, K::DEL, "DEL", same(K::DEL), same(K::DEL), same(K::DEL), same(K::DEL), 0, nullptr, nullptr},
    {38, 5, 3, K::AC, "AC", same(K::AC), stockShift(K::AC), same(K::AC), stockShift(K::AC), 0, nullptr, nullptr},

    {39, 0, 2, K::NUM_4, "4", same(K::NUM_4), stockShift(K::NUM_4), none, none, 'J', nullptr, nullptr},
    {40, 6, 2, K::NUM_5, "5", same(K::NUM_5), stockShift(K::NUM_5), none, none, 'K', nullptr, nullptr},
    {41, 3, 2, K::NUM_6, "6", same(K::NUM_6), none, none, none, 'L', nullptr, nullptr},
    {42, 4, 2, K::MUL, "x", same(K::MUL), none, none, none, 'S', "*", ""},
    {43, 5, 2, K::DIVIDE, "/", same(K::DIVIDE), none, none, none, 'T', "/", ""},

    {44, 0, 4, K::NUM_1, "1", same(K::NUM_1), stockShift(K::NUM_1), none, none, 'N', nullptr, nullptr},
    {45, 6, 4, K::NUM_2, "2", same(K::NUM_2), stockShift(K::NUM_2), none, none, 'O', nullptr, nullptr},
    {46, 3, 4, K::NUM_3, "3", same(K::NUM_3), stockShift(K::NUM_3), none, none, 'P', nullptr, nullptr},
    {47, 4, 4, K::ADD, "+", same(K::ADD), act(A::Derivative), none, none, 'U', "+", ""},
    {48, 5, 4, K::SUB, "-", same(K::SUB), act(A::Integral), none, none, 'V', "-", ""},

    {49, 0, 5, K::NUM_0, "0", same(K::NUM_0), act(A::Round), none, none, 'Q', nullptr, nullptr},
    {50, 6, 5, K::DOT, ".", same(K::DOT), act(A::Random), none, none, 'R', nullptr, nullptr},
    {51, 3, 5, K::EXP, "EXP", same(K::EXP), moved(K::CONST_PI), none, none, 'W', "e", "pi"},
    {52, 4, 5, K::VAR_X, "Ans", stockShift(K::NEGATE), act(A::ToggleAngleMode), none, stock(K::NEGATE, KeyPlane::Alpha), 'Z', " ", ""},
    {53, 5, 5, K::EXE, "=", same(K::EXE), act(A::Percent), moved(K::EQUAL), stockShift(K::EQUAL), 0, nullptr, "="},
    }};
}();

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
    const std::size_t index = layout::indexOf(key);
    return index < input::kProductionKeypadMap.size() ? uint8_t(index) : kNoKey;
}

// TCA8418 key code (1..80) -> stock position (row * 10 + column), or kNoKey.
inline constexpr std::array<uint8_t, 81> kStockIndexByTcaCode = [] {
    std::array<uint8_t, 81> table{};
    for (auto& entry : table) entry = kNoKey;
    for (const auto& key : kBoardKeys) {
        table[tcaKeyCode(key)] = stockIndexOf(key.carrier);
    }
    return table;
}();

// The letters printed on the keypad: A-F, X, Y, M. STO and RCL accept these.
constexpr bool holdsVariable(const BoardKey& key) {
    return (key.letter >= 'A' && key.letter <= 'F') || key.letter == 'X' ||
           key.letter == 'Y' || key.letter == 'M';
}

// What a key does on one plane.
constexpr input::KeyPlaneDefinition planeDefinition(
    const BoardKey& key, const input::InputContext context,
    const input::KeyPlane plane) {
    using input::InputContext;
    using input::KeyPlane;
    using input::SemanticId;
    const bool shift = plane == KeyPlane::Shift || plane == KeyPlane::ShiftAlpha;
    const bool alpha = plane == KeyPlane::Alpha || plane == KeyPlane::ShiftAlpha;

    if (context != InputContext::Math) {
        if (alpha && key.letter != 0) {
            const bool capital = shift && context == InputContext::Code;
            return {SemanticId::none, KeyCode::NONE,
                    layout::kLetterText[capital][key.letter - 'A'], true};
        }
        const char* text = shift ? key.shiftText : key.text;
        if (!alpha && text) return {SemanticId::none, KeyCode::NONE, text, true};
    } else if (plane == KeyPlane::Alpha && key.letter != 0) {
        // x and y are the unknowns of equations and graphs.
        if (key.letter == 'X') return layout::stock(KeyCode::VAR_X);
        if (key.letter == 'Y') return layout::stockShift(KeyCode::VAR_X);
        return {SemanticId(uint16_t(SemanticId::alpha_A) + key.letter - 'A'),
                KeyCode::NONE, layout::kLetterText[1][key.letter - 'A'], true};
    }
    switch (plane) {
        case KeyPlane::Primary: return key.plain;
        case KeyPlane::Shift: return key.shift;
        case KeyPlane::Alpha: return key.alpha;
        case KeyPlane::ShiftAlpha: return key.shiftAlpha;
    }
    return key.plain;
}

constexpr const BoardKey* keyByCarrier(const KeyCode carrier) {
    for (const auto& key : kBoardKeys) {
        if (key.carrier == carrier) return &key;
    }
    return nullptr;
}

// Serial test input: the key (and modifiers) that produce a function.
inline input::PhysicalKeyRoute routeFor(KeyCode logical) {
    using input::KeyPlane;
    if (logical == KeyCode::MODE) logical = KeyCode::HOME;
    if (logical == KeyCode::DIV) logical = KeyCode::FRAC;
    if (logical == KeyCode::NEG) logical = KeyCode::NEGATE;
    if (logical == KeyCode::EXE) logical = KeyCode::ENTER;
    if (logical == KeyCode::NONE) return {};
    for (const KeyPlane plane : {KeyPlane::Primary, KeyPlane::Shift,
                                 KeyPlane::Alpha, KeyPlane::ShiftAlpha}) {
        for (const auto& key : kBoardKeys) {
            const auto definition =
                planeDefinition(key, input::InputContext::Math, plane);
            const bool letter =
                logical >= KeyCode::ALPHA_A && logical <= KeyCode::ALPHA_F &&
                uint16_t(definition.semantic) ==
                    uint16_t(input::SemanticId::alpha_A) +
                        uint16_t(logical) - uint16_t(KeyCode::ALPHA_A);
            if (!letter && definition.legacyCode != logical) continue;
            return input::physicalKeyAt(
                stockIndexOf(key.carrier),
                plane == KeyPlane::Shift || plane == KeyPlane::ShiftAlpha,
                plane == KeyPlane::Alpha || plane == KeyPlane::ShiftAlpha);
        }
    }
    return {};
}

static_assert(usedTcaRows() == 0b0111'1101, "ROW1 and ROW7 are not wired");
static_assert(usedTcaColumns() == 0b10'1111'1111, "COL8 is not wired");

} // namespace numos::board
