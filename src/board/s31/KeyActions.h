// SPDX-License-Identifier: GPL-3.0-or-later
// Port of NumOS (NeoCalculator) to the ESP32-S31 calculator board, 2026.

#pragma once

// Carries out the functions of KeyLayout.h that need more than one key code.

#include "../../input/KeySemanticResolver.h"
#include "KeyLayout.h"

class CalculationApp;

namespace numos::board {

// The app that owns the formula being edited.
enum class Editor : uint8_t { None, Calculation, Equations, Calculus, Grapher };

struct ActionHost {
    void* context;
    void (*press)(void* context, KeyCode code);  // as if the app got this key
    void (*openSettings)(void* context);
    Editor editor;
    CalculationApp* calculation;
};

// Takes a resolved key. Returns true when nothing is left to do for it.
bool handleAction(const input::ResolvedKey& key, KeyAction action,
                  const ActionHost& host);

} // namespace numos::board
