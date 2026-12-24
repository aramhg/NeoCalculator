// SPDX-License-Identifier: GPL-3.0-or-later
// Port of NumOS (NeoCalculator) to the ESP32-S31 calculator board, 2026.

#include "../../Config.h"

#if NUMOS_DELI_KEYPAD

#include "KeyActions.h"

#include <cstdlib>
#include <iterator>

#include "../../apps/CalculationApp.h"
#include "../../apps/SettingsApp.h"
#include "../../input/KeyboardManager.h"
#include "../../math/AngleModeRuntime.h"
#include "../../ui/StatusBar.h"
#include "../../ui/Toolbox.h"

#ifdef ARDUINO
#include <esp_random.h>
#endif

namespace numos::board {

namespace {

// Entries of the NumOS toolbox (ToolboxEntries.inc).
constexpr uint16_t kAbsoluteValue = 103;
constexpr uint16_t kIndexedRoot = 111;
constexpr uint16_t kHyperbolicSine = 140;  // then cosh, tanh and the inverses
constexpr uint16_t kRound = 162;
constexpr uint16_t kIntegral = 170;
constexpr uint16_t kDerivative = 171;
constexpr uint16_t kImaginaryUnit = 182;
constexpr uint16_t kInfinity = 410;

// A locked SHIFT or ALPHA must not change the keys of a sequence.
class PlainModifiers {
public:
    PlainModifiers()
        : _shift(manager().shiftPhase()), _alpha(manager().alphaPhase()) {
        manager().reset();
    }
    ~PlainModifiers() { manager().restoreLogical(_shift, _alpha); }

private:
    static vpam::KeyboardManager& manager() {
        return vpam::KeyboardManager::instance();
    }
    vpam::ModifierPhase _shift;
    vpam::ModifierPhase _alpha;
};

template <typename... Codes>
void press(const ActionHost& host, const Codes... codes) {
    const PlainModifiers plain;
    (host.press(host.context, codes), ...);
}

// Inserts through the toolbox: it knows the editor of every app.
// False when no editor took the item.
bool insert(const ActionHost& host, const ui::toolbox::DirectInsert item) {
    ui::toolbox::insertNext(item);
    press(host, KeyCode::TOOLBOX);
    const bool taken = !ui::toolbox::directInsertPending();
    ui::toolbox::insertNext({});
    return taken;
}

bool insertEntry(const ActionHost& host, const uint16_t id) {
    return insert(host, {{id, 0}, nullptr});
}

void insertRandom(const ActionHost& host) {
#ifdef ARDUINO
    const uint32_t value = esp_random() % 1000U;
#else
    const uint32_t value = uint32_t(std::rand()) % 1000U;
#endif
    constexpr KeyCode kDigits[] = {
        KeyCode::NUM_0, KeyCode::NUM_1, KeyCode::NUM_2, KeyCode::NUM_3,
        KeyCode::NUM_4, KeyCode::NUM_5, KeyCode::NUM_6, KeyCode::NUM_7,
        KeyCode::NUM_8, KeyCode::NUM_9};
    press(host, KeyCode::NUM_0, KeyCode::DOT, kDigits[value / 100U],
          kDigits[value / 10U % 10U], kDigits[value % 10U]);
}

void toggleAngleMode() {
    const bool degrees = angleModeIsDeg();
    setAngleMode(degrees ? vpam::AngleMode::RAD : vpam::AngleMode::DEG);
    (void)SettingsApp::savePersistentState();
    ui::StatusBar::updateActive();
}

void run(const Action action, const ActionHost& host) {
    auto* const calculation =
        host.editor == Editor::Calculation ? host.calculation : nullptr;
    switch (action) {
        case Action::Square:
            press(host, KeyCode::POW, KeyCode::NUM_2, KeyCode::RIGHT);
            return;
        case Action::Cube:
            press(host, KeyCode::POW, KeyCode::NUM_3, KeyCode::RIGHT);
            return;
        case Action::Reciprocal:
            press(host, KeyCode::POW, KeyCode::NEGATE, KeyCode::NUM_1,
                  KeyCode::RIGHT);
            return;
        case Action::PowerOfE:
            press(host, KeyCode::CONST_E, KeyCode::POW);
            return;
        case Action::NthRoot: insertEntry(host, kIndexedRoot); return;
        case Action::CubeRoot:
            if (insertEntry(host, kIndexedRoot)) {
                press(host, KeyCode::NUM_3, KeyCode::RIGHT);
            }
            return;
        case Action::Combinations: insert(host, {{}, "binomial"}); return;
        case Action::Permutations: insert(host, {{}, "perm"}); return;
        case Action::Polar:
            if (!calculation) break;
            insert(host, {{}, "Pol"});
            return;
        case Action::Rectangular:
            if (!calculation) break;
            insert(host, {{}, "Rec"});
            return;
        case Action::Hyperbolic:
            vpam::KeyboardManager::instance().pressHyperbolic();
            ui::StatusBar::updateActive();
            return;
        case Action::Round: insertEntry(host, kRound); return;
        case Action::Random: insertRandom(host); return;
        case Action::AbsoluteValue: insertEntry(host, kAbsoluteValue); return;
        case Action::Integral: insertEntry(host, kIntegral); return;
        case Action::Derivative: insertEntry(host, kDerivative); return;
        case Action::ImaginaryUnit: insertEntry(host, kImaginaryUnit); return;
        case Action::Infinity: insertEntry(host, kInfinity); return;
        case Action::Percent:
            // 200 x 15 SHIFT % = 200 x 15/100
            if (!calculation) break;
            press(host, KeyCode::DIV, KeyCode::NUM_1, KeyCode::NUM_0,
                  KeyCode::NUM_0, KeyCode::RIGHT, KeyCode::ENTER);
            return;
        case Action::AngleUnit:
            if (!calculation) break;
            insert(host, {calculation->nextAngleUnit(), nullptr});
            return;
        case Action::EngineeringBack:
            if (calculation) calculation->engineeringBack();
            return;
        case Action::Recall:
            vpam::KeyboardManager::instance().pressRecall();
            ui::StatusBar::updateActive();
            return;
        case Action::MemoryAdd:
        case Action::MemorySubtract:
            if (calculation) {
                calculation->addToMemory(action == Action::MemorySubtract);
            }
            return;
        case Action::ToggleAngleMode:
        case Action::Settings:
        case Action::End:
            break;
    }
    ui::StatusBar::showKeyNotice("Not available");
}

} // namespace

bool handleAction(const input::ResolvedKey& key, const KeyAction action,
                  const ActionHost& host) {
    if (action != KeyAction::PRESS || ui::toolbox::active()) return false;

    ui::StatusBar::endKeyNotice();
    auto& modifiers = vpam::KeyboardManager::instance();
    if (modifiers.isHyperbolic()) {
        modifiers.endPrefix();
        ui::StatusBar::updateActive();
        using input::SemanticId;
        constexpr SemanticId kFunctions[] = {
            SemanticId::sin, SemanticId::cos, SemanticId::tan,
            SemanticId::asin, SemanticId::acos, SemanticId::atan};
        for (uint16_t i = 0; i < std::size(kFunctions); ++i) {
            if (key.semantic != kFunctions[i]) continue;
            insertEntry(host, uint16_t(kHyperbolicSine + i));
            return true;
        }
    }
    if (!isAction(key.semantic)) return false;

    const auto requested = Action(uint16_t(key.semantic));
    if (requested == Action::ToggleAngleMode) {
        toggleAngleMode();
        return true;
    }
    if (requested == Action::Settings) {
        host.openSettings(host.context);
        return true;
    }
    if (host.editor == Editor::None) return key.code == KeyCode::NONE;
    run(requested, host);
    return true;
}

} // namespace numos::board

#endif // NUMOS_DELI_KEYPAD
