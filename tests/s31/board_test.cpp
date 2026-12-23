// SPDX-License-Identifier: GPL-3.0-or-later
// Port of NumOS (NeoCalculator) to the ESP32-S31 calculator board, 2026.

// Host tests of the ESP32-S31 board code: the real drivers run against models
// of the chips around them. Usage: board_test <keys-9x6.csv>

#include <algorithm>
#include <fstream>
#include <set>
#include <sstream>

#include <Arduino.h>
#include <Wire.h>
#include <esp_lcd_panel_rgb.h>
#include <esp_sleep.h>
#include <esp_timer.h>

#include "board/s31/BoardPins.h"
#include "board/s31/Ili8961Panel.h"
#include "board/s31/KeyLayout.h"
#include "board/s31/PowerManager.h"
#include "drivers/Keyboard.h"
#include "input/KeySemanticResolver.h"
#include "input/PhysicalKeyRoute.h"
#include "ui/BatteryStatus.h"

namespace ui {
BatteryStatus& batteryStatus() {
    static BatteryStatus status;
    return status;
}
} // namespace ui

using namespace numos::board;
using numos::input::InputContext;
using numos::input::KeySemanticResolver;
using numos::input::SemanticId;

namespace {

int failures = 0;
int checks = 0;

#define CHECK(condition)                                              \
    do {                                                              \
        ++checks;                                                     \
        if (!(condition)) {                                           \
            ++failures;                                               \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__,       \
                        #condition);                                  \
        }                                                             \
    } while (false)

void resetBoard() {
    fake = FakeBoard{};
    Wire = FakeWire{};
    fakeWakeupCauses = 0;
    fakeWakePins = 0;
    fakeWakeStatus = 0;
    ui::batteryStatus() = {};
}

uint8_t codeOf(const KeyCode key) {
    for (const auto& entry : kBoardKeys) {
        if (entry.key == key) return tcaKeyCode(entry);
    }
    return 0;
}

// ── Layout against the schematic export ──

void layoutMatchesSchematic(const char* csvPath) {
    std::ifstream file(csvPath);
    std::string line;
    std::getline(file, line);
    std::size_t rows = 0;
    while (std::getline(file, line)) {
        std::stringstream fields(line);
        std::vector<std::string> cells;
        for (std::string cell; std::getline(fields, cell, ',');) {
            cells.push_back(cell);
        }
        if (cells.size() < 7 || cells[1] == "POWER") continue;
        ++rows;
        const int number = std::stoi(cells[0].substr(2));
        const auto it = std::find_if(
            kBoardKeys.begin(), kBoardKeys.end(),
            [&](const BoardKey& key) { return key.switchNumber == number; });
        CHECK(it != kBoardKeys.end());
        if (it == kBoardKeys.end()) continue;
        CHECK(it->tcaRow == std::stoi(cells[4]));
        CHECK(it->tcaColumn == std::stoi(cells[5]));
        CHECK(tcaKeyCode(*it) == std::stoi(cells[6]));
    }
    CHECK(rows == kBoardKeys.size());

    std::set<uint8_t> codes, stock;
    for (const auto& key : kBoardKeys) {
        codes.insert(tcaKeyCode(key));
        stock.insert(kStockIndexByTcaCode[tcaKeyCode(key)]);
        CHECK(kStockIndexByTcaCode[tcaKeyCode(key)] != kNoKey);
    }
    CHECK(codes.size() == 49);
    CHECK(stock.size() == 49);
    CHECK(stock.count(stockIndexOf(KeyCode::GREATER)) == 0);
}

// ── Every function of the stock keypad must stay reachable ──

std::set<int> reachable(const InputContext context, const bool stock) {
    std::set<int> result;
    auto& modifiers = vpam::KeyboardManager::instance();
    for (const auto& mapping : numos::input::kProductionKeypadMap) {
        if (!stock && mapping.keyCode == KeyCode::GREATER) continue;
        if (mapping.keyCode == KeyCode::SHIFT ||
            mapping.keyCode == KeyCode::ALPHA) {
            continue;
        }
        const std::size_t index = stockIndexOf(mapping.keyCode);
        for (int plane = 0; plane < 4; ++plane) {
            if (stock) {
                const auto& planes =
                    context == InputContext::Code
                        ? numos::input::kCodePlaneDefinitions
                    : context == InputContext::Text
                        ? numos::input::kTextPlaneDefinitions
                        : numos::input::kMathPlaneDefinitions;
                result.insert(int(planes[index][std::size_t(plane)].semantic));
                continue;
            }
            modifiers.reset();
            if (plane == 1 || plane == 3) modifiers.pressShift();
            if (plane == 2 || plane == 3) modifiers.pressAlpha();
            result.insert(int(KeySemanticResolver::resolve(
                                  mapping.keyCode, context, KeyAction::PRESS)
                                  .semantic));
        }
    }
    modifiers.reset();
    return result;
}

void nothingLostWithoutGreaterKey() {
    for (const auto context :
         {InputContext::Math, InputContext::Text, InputContext::Code}) {
        const auto stock = reachable(context, true);
        const auto board = reachable(context, false);
        for (const int semantic : stock) {
            const bool present = board.count(semantic) != 0;
            const bool twoCharactersInCode =
                context == InputContext::Code &&
                (semantic == int(SemanticId::code_greater_equal) ||
                 semantic == int(SemanticId::code_less_equal));
            if (!present && !twoCharactersInCode) {
                std::printf("context %d lost semantic %d\n", int(context),
                            semantic);
            }
            CHECK(present || twoCharactersInCode);
        }
    }
}

// ── Keyboard driver with the TCA8418 model ──

std::vector<KeyEvent> drain(Keyboard& keyboard) {
    std::vector<KeyEvent> events;
    for (KeyEvent event; keyboard.pollEvent(event);) events.push_back(event);
    return events;
}

void everyKeyArrives() {
    resetBoard();
    Keyboard keyboard;
    keyboard.begin();
    CHECK(keyboard.enabled());
    CHECK(fake.output[kKeyResetN] == HIGH);
    CHECK(Wire.keypad.registers[0x1D] == 0x7D);
    CHECK(Wire.keypad.registers[0x1E] == 0xFF);
    CHECK(Wire.keypad.registers[0x1F] == 0x02);
    CHECK(Wire.keypad.registers[0x01] == 0x09);

    for (const auto& key : kBoardKeys) {
        // Press and release may be read in one batch; both must arrive.
        Wire.keypad.key(tcaKeyCode(key), true);
        Wire.keypad.key(tcaKeyCode(key), false);
        delay(3);
        keyboard.update();
        const auto events = drain(keyboard);
        CHECK(events.size() == 2);
        if (events.size() != 2) continue;
        CHECK(events[0].code == key.key);
        CHECK(events[0].action == KeyAction::PRESS);
        CHECK(events[1].code == key.key);
        CHECK(events[1].action == KeyAction::RELEASE);
        CHECK(digitalRead(kKeyIntN) == HIGH);
    }
}

void repeatAndOverflow() {
    resetBoard();
    Keyboard keyboard;
    keyboard.begin();
    Wire.keypad.key(codeOf(KeyCode::DEL), true);
    int repeats = 0;
    for (int i = 0; i < 500; ++i) {  // 1 s
        delay(2);
        keyboard.update();
        for (const auto& event : drain(keyboard)) {
            repeats += event.action == KeyAction::REPEAT;
        }
    }
    CHECK(repeats >= 6 && repeats <= 8);  // 500 ms, then every 80 ms

    // 12 events while the CPU is busy: two are lost, DEL release among them.
    for (int i = 0; i < 5; ++i) {
        Wire.keypad.key(codeOf(KeyCode::NUM_1), true);
        Wire.keypad.key(codeOf(KeyCode::NUM_1), false);
    }
    Wire.keypad.key(codeOf(KeyCode::DEL), false);
    delay(2);
    keyboard.update();
    CHECK(digitalRead(kKeyIntN) == HIGH);
    bool delReleased = false;
    for (const auto& event : drain(keyboard)) {
        delReleased |= event.code == KeyCode::DEL &&
                       event.action == KeyAction::RELEASE;
    }
    CHECK(delReleased);
    for (int i = 0; i < 500; ++i) {
        delay(2);
        keyboard.update();
    }
    CHECK(drain(keyboard).empty());  // no key is stuck

    keyboard.shutdown();
    CHECK(Wire.keypad.registers[0x01] == 0);
    CHECK(Wire.keypad.registers[0x1D] == 0);
    Wire.keypad.key(codeOf(KeyCode::NUM_1), true);
    CHECK(digitalRead(kKeyIntN) == HIGH);
}

void shiftLessIsGreater() {
    resetBoard();
    Keyboard keyboard;
    keyboard.begin();
    auto& modifiers = vpam::KeyboardManager::instance();
    modifiers.reset();
    ::numos::input::ResolvedKey last;
    for (const KeyCode key : {KeyCode::SHIFT, KeyCode::LESS}) {
        Wire.keypad.key(codeOf(key), true);
        Wire.keypad.key(codeOf(key), false);
        keyboard.update();
        for (const auto& event : drain(keyboard)) {
            if (event.action != KeyAction::PRESS) continue;
            last = KeySemanticResolver::resolve(event.code, InputContext::Math,
                                                event.action);
        }
    }
    CHECK(last.semantic == SemanticId::greater_than);
    CHECK(last.code == KeyCode::GREATER);
    CHECK(!modifiers.isShift());
}

// ── Panel: decode the 3-wire frames the way the ILI8961 samples them ──

struct PanelWrite {
    uint8_t address;
    uint8_t value;
};

std::vector<PanelWrite> decodeSerial(const std::vector<GpioWrite>& writes) {
    std::vector<PanelWrite> frames;
    int cs = HIGH, clock = LOW, data = LOW, bits = 0;
    uint16_t shift = 0;
    for (const auto& write : writes) {
        if (write.pin == kLcdSpiData) data = write.level;
        if (write.pin == kLcdSpiCs) {
            if (cs == HIGH && write.level == LOW) bits = 0;
            if (cs == LOW && write.level == HIGH && bits == 16) {
                CHECK((shift & 0x4000) == 0);  // R/W = write
                frames.push_back(
                    {uint8_t((shift >> 9 & 0x40) | (shift >> 8 & 0x3F)),
                     uint8_t(shift)});
            }
            cs = write.level;
        }
        if (write.pin == kLcdSpiClk) {
            if (cs == LOW && clock == LOW && write.level == HIGH) {
                shift = uint16_t(shift << 1 | data);
                ++bits;
            }
            clock = write.level;
        }
    }
    return frames;
}

void panelStartsAndStops() {
    resetBoard();
    Ili8961Panel panel;
    CHECK(panel.powerOn() == ESP_OK);
    CHECK(fakePanel != nullptr && fakePanel->running);
    CHECK(fake.output[kLcdPower] == HIGH);
    CHECK(fake.output[kLcdStandbyN] == HIGH);

    const auto& config = fakePanel->config;
    const auto& timing = config.timings;
    CHECK(timing.h_res + timing.hsync_pulse_width + timing.hsync_back_porch +
              timing.hsync_front_porch == 390);
    CHECK(timing.v_res + timing.vsync_pulse_width + timing.vsync_back_porch +
              timing.vsync_front_porch == 262);
    CHECK(config.data_width == 16);
    CHECK(config.data_gpio_nums[0] == 8);    // B3
    CHECK(config.data_gpio_nums[5] == 13);   // G2
    CHECK(config.data_gpio_nums[15] == 23);  // R7
    CHECK(config.data_gpio_nums[16] == -1);
    CHECK(std::all_of(fakePanel->frame.begin(), fakePanel->frame.end(),
                      [](uint16_t pixel) { return pixel == 0; }));

    const auto frames = decodeSerial(fake.writes);
    CHECK(frames.size() == 4);
    if (frames.size() == 4) {
        CHECK(frames[0].address == 0x05 && frames[0].value == 0x1C);
        CHECK(frames[1].address == 0x05 && frames[1].value == 0x5C);
        CHECK(frames[2].address == 0x2F && frames[2].value == 0x71);
        CHECK(frames[3].address == 0x2B && frames[3].value == 0x01);
    }

    const uint16_t red[4] = {0xF800, 0xF800, 0xF800, 0xF800};
    panel.draw(318, 238, 320, 240, red);
    CHECK(fakePanel->frame[239 * 320 + 319] == 0xF800);
    CHECK(fakePanel->frame[237 * 320 + 319] == 0);

    fake.writes.clear();
    panel.powerOff();
    const auto off = decodeSerial(fake.writes);
    CHECK(off.size() == 1 && off[0].address == 0x2B && off[0].value == 0);
    CHECK(fakePanel == nullptr);
    CHECK(fake.output[kLcdPower] == LOW);
    for (const int pin : kLcdData) CHECK(fake.output[pin] == LOW);
    CHECK(fake.output[kLcdSpiCs] == LOW);

    // Address bit 6 travels in the first bit of the frame.
    fake.writes.clear();
    Ili8961Panel::writeRegister(0x55, 0xA3);
    const auto high = decodeSerial(fake.writes);
    CHECK(high.size() == 1 && high[0].address == 0x55 && high[0].value == 0xA3);
}

// ── Power ──

enum class Outcome { Running, DeepSleep, Restart };

template <typename Action>
Outcome run(Action&& action) {
    try {
        action();
    } catch (const DeepSleepEntered& sleep) {
        CHECK(sleep.wakePins == (BIT64(kPowerKeyN) | BIT64(kUsbPowerN)));
        CHECK(fake.mode[kChargerEn1] == INPUT);
        CHECK(fake.mode[kChargerEn2] == INPUT);
        CHECK(digitalRead(kPowerKeyN) == HIGH);
        return Outcome::DeepSleep;
    } catch (const Restarted&) {
        return Outcome::Restart;
    }
    return Outcome::Running;
}

void bootDecisions() {
    // Battery connected: turn on, unknown battery until the gauge answers.
    resetBoard();
    PowerManager cold;
    CHECK(run([&] { cold.begin(); }) == Outcome::Running);
    CHECK(!cold.wokeByKey());
    CHECK(ui::batteryStatus().percent == 88);
    CHECK(Wire.gauge.config == 0x971F);

    // Real key press.
    resetBoard();
    fakeWakeupCauses = BIT(ESP_SLEEP_WAKEUP_EXT1);
    fake.input[kPowerKeyN] = LOW;
    PowerManager key;
    CHECK(run([&] { key.begin(); }) == Outcome::Running);
    CHECK(key.wokeByKey());

    // A short tap that ended before the firmware started.
    resetBoard();
    fakeWakeupCauses = BIT(ESP_SLEEP_WAKEUP_EXT1);
    fakeWakeStatus = BIT64(kPowerKeyN);
    PowerManager tap;
    CHECK(run([&] { tap.begin(); }) == Outcome::Running);
    CHECK(tap.wokeByKey());

    // USB touched and removed at once: stays off.
    resetBoard();
    fakeWakeupCauses = BIT(ESP_SLEEP_WAKEUP_EXT1);
    fakeWakeStatus = BIT64(kUsbPowerN);
    PowerManager glitch;
    CHECK(run([&] { glitch.begin(); }) == Outcome::DeepSleep);

    // Empty battery: stays off, unless USB is connected.
    resetBoard();
    fakeWakeupCauses = BIT(ESP_SLEEP_WAKEUP_EXT1);
    fakeWakeStatus = BIT64(kPowerKeyN);
    Wire.gauge.vcell = uint16_t(3250 * 64 / 5);
    PowerManager empty;
    CHECK(run([&] { empty.begin(); }) == Outcome::DeepSleep);
    resetBoard();
    fake.input[kUsbPowerN] = LOW;
    Wire.gauge.vcell = uint16_t(3250 * 64 / 5);
    PowerManager emptyOnUsb;
    CHECK(run([&] { emptyOnUsb.begin(); }) == Outcome::Running);
    // No gauge, no verdict.
    resetBoard();
    Wire.gauge.batteryPresent = false;
    PowerManager noGauge;
    CHECK(run([&] { noGauge.begin(); }) == Outcome::Running);

    // USB plugged in while off: 1.34 A is chosen, the calculator stays off,
    // and it sleeps again once the cable is gone.
    resetBoard();
    fakeWakeupCauses = BIT(ESP_SLEEP_WAKEUP_EXT1);
    fake.input[kUsbPowerN] = LOW;
    fake.millivolts[kCc2Sense] = 920;
    bool sawHighCurrent = false;
    fake.onTimePasses = [&] {
        if (millis() == 3000) {
            sawHighCurrent = fake.output[kChargerEn1] == LOW &&
                             fake.output[kChargerEn2] == HIGH;
            fake.input[kUsbPowerN] = HIGH;
        }
    };
    PowerManager plugged;
    CHECK(run([&] { plugged.begin(); }) == Outcome::DeepSleep);
    CHECK(sawHighCurrent);
    CHECK(millis() > 3400);

    // Off on USB, then the power key: a clean restart.
    resetBoard();
    fake.input[kUsbPowerN] = LOW;
    fake.onTimePasses = [] {
        if (millis() == 2000) fake.input[kPowerKeyN] = LOW;
    };
    PowerManager off;
    CHECK(run([&] { off.turnOff(); }) == Outcome::Restart);
}

void powerKeyLongPress() {
    resetBoard();
    fake.input[kPowerKeyN] = LOW;  // still held from switching on
    PowerManager power;
    power.begin();
    const auto runFor = [&](const uint32_t ms) {
        int requests = 0;
        for (uint32_t i = 0; i < ms; i += 2) {
            delay(2);
            requests += power.update(millis(), false) == PowerRequest::Off;
        }
        return requests;
    };
    CHECK(runFor(3000) == 0);
    fake.input[kPowerKeyN] = HIGH;
    CHECK(runFor(100) == 0);
    fake.input[kPowerKeyN] = LOW;
    CHECK(runFor(700) == 0);  // short press does nothing
    fake.input[kPowerKeyN] = HIGH;
    CHECK(runFor(100) == 0);
    fake.input[kPowerKeyN] = LOW;
    CHECK(runFor(2000) == 1);

    // Turning off waits for the release, or the key would wake it at once.
    const uint32_t start = millis();
    fake.onTimePasses = [start] {
        if (millis() - start > 1000) fake.input[kPowerKeyN] = HIGH;
    };
    CHECK(run([&] { power.turnOff(); }) == Outcome::DeepSleep);
    CHECK(millis() - start > 1000);
    CHECK(!fakeTimer.running);  // holding the key must not restart it
    fake.onTimePasses = nullptr;

    // loop() hangs: 6 s on the key restart the chip from the timer.
    CHECK(fakeTimerCallback != nullptr);
    fake.input[kPowerKeyN] = LOW;
    int ticks = 0;
    CHECK(run([&] {
              for (; ticks < 200; ++ticks) fakeTimerCallback(nullptr);
          }) == Outcome::Restart);
    CHECK(ticks == 59);
}

void chargerCurrent() {
    resetBoard();
    PowerManager power;
    power.begin();
    const auto high = [] {
        return fake.output[kChargerEn2] == HIGH &&
               fake.output[kChargerEn1] == LOW;
    };
    const auto low = [] {
        return fake.output[kChargerEn2] == LOW &&
               fake.output[kChargerEn1] == HIGH;
    };
    const auto runFor = [&](const uint32_t ms) {
        for (uint32_t i = 0; i < ms; i += 2) {
            delay(2);
            power.update(millis(), false);
        }
    };
    runFor(500);
    CHECK(low());
    fake.input[kUsbPowerN] = LOW;
    fake.input[kChargingN] = LOW;
    fake.millivolts[kCc1Sense] = 410;  // plain USB port
    runFor(1000);
    CHECK(low());
    CHECK(ui::batteryStatus().charging);
    fake.millivolts[kCc1Sense] = 1680;  // 3 A charger
    runFor(1000);
    CHECK(high());
    fake.millivolts[kCc1Sense] = 410;  // the source lowers its offer
    runFor(120);
    CHECK(low());
    fake.input[kChargingN] = HIGH;  // full
    runFor(200);
    CHECK(!ui::batteryStatus().charging);

    // Both enable pins high would switch the charger off.
    int en1 = LOW, en2 = LOW;
    bool standby = false;
    for (const auto& write : fake.writes) {
        if (write.pin == kChargerEn1) en1 = write.level;
        if (write.pin == kChargerEn2) en2 = write.level;
        standby |= en1 == HIGH && en2 == HIGH;
    }
    CHECK(!standby);

    // Battery removed and connected again.
    Wire.gauge.batteryPresent = false;
    runFor(6000);
    CHECK(ui::batteryStatus().percent == -1);
    Wire.gauge = FakeMax17048{};
    Wire.gauge.soc = 0x0A00;
    runFor(6000);
    CHECK(ui::batteryStatus().percent == 10);
    CHECK(Wire.gauge.config == 0x971F);
    CHECK(gaugePercent(0x6900) == 100);  // the gauge may report over 100 %
}

void emptyBatteryAndIdle() {
    resetBoard();
    PowerManager power;
    power.begin();
    // Returns the time until the first request, or 0.
    const auto until = [&](const uint32_t ms, const PowerRequest wanted,
                           const uint32_t activityEveryMs) {
        for (uint32_t i = 0; i < ms; i += 10) {
            delay(10);
            const bool active = activityEveryMs && i % activityEveryMs == 0;
            if (power.update(millis(), active) == wanted) return i + 10;
        }
        return uint32_t(0);
    };
    CHECK(gaugeMillivolts(Wire.gauge.vcell) == 3840);
    CHECK(until(60'000, PowerRequest::BatteryEmpty, 5000) == 0);
    Wire.gauge.vcell = uint16_t(3150 * 64 / 5);
    CHECK(until(9'000, PowerRequest::BatteryEmpty, 5000) == 0);  // a dip
    Wire.gauge.vcell = 0xC000;
    CHECK(until(20'000, PowerRequest::BatteryEmpty, 5000) == 0);
    Wire.gauge.vcell = uint16_t(3150 * 64 / 5);
    CHECK(until(20'000, PowerRequest::BatteryEmpty, 5000) != 0);
    fake.input[kUsbPowerN] = LOW;
    CHECK(until(6'000, PowerRequest::None, 0) != 0);
    CHECK(until(20'000, PowerRequest::BatteryEmpty, 0) == 0);

    // Idle: never on USB, never while keys are used, 10 min otherwise.
    Wire.gauge.vcell = 0xC000;
    CHECK(until(1'200'000, PowerRequest::Off, 0) == 0);
    fake.input[kUsbPowerN] = HIGH;
    CHECK(until(1'200'000, PowerRequest::Off, 590'000) == 0);
    power.update(millis(), true);
    CHECK(until(569'000, PowerRequest::Off, 0) == 0);
    CHECK(!power.dimmed());
    CHECK(until(2'000, PowerRequest::Off, 0) == 0);
    CHECK(power.dimmed());
    power.update(millis(), true);
    CHECK(!power.dimmed());
    // A 15 min calculation blocks loop(): its result stays on the screen.
    fake.microseconds += 900'000'000ULL;
    CHECK(power.update(millis(), false) == PowerRequest::None);
    const uint32_t off = until(700'000, PowerRequest::Off, 0);
    CHECK(off >= 598'000 && off <= 600'000);
}

void keypadRecovers() {
    resetBoard();
    Wire.keypadPresent = false;
    Keyboard keyboard;
    keyboard.begin();
    CHECK(!keyboard.initialized());
    const auto runFor = [&](const uint32_t ms) {
        for (uint32_t i = 0; i < ms; i += 2) {
            delay(2);
            keyboard.update();
        }
    };
    runFor(3000);
    CHECK(!keyboard.initialized());
    Wire.keypadPresent = true;
    runFor(1100);
    CHECK(keyboard.initialized());
    CHECK(!keyboard.takeActivity());
    Wire.keypad.key(codeOf(KeyCode::NUM_5), true);
    runFor(10);
    CHECK(keyboard.takeActivity());
    CHECK(!keyboard.takeActivity());
    CHECK(drain(keyboard).size() == 1);

    // The chip resets by itself while the key is down.
    Wire.keypad = FakeTca8418{};
    runFor(1100);
    CHECK(keyboard.initialized());
    CHECK(Wire.keypad.registers[0x01] == 0x09);
    const auto events = drain(keyboard);
    CHECK(events.size() == 1 && events[0].action == KeyAction::RELEASE);

    keyboard.shutdown();
    runFor(3000);
    CHECK(Wire.keypad.registers[0x01] == 0);  // no retry while turning off
}

} // namespace

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    layoutMatchesSchematic(argv[1]);
    nothingLostWithoutGreaterKey();
    everyKeyArrives();
    repeatAndOverflow();
    shiftLessIsGreater();
    panelStartsAndStops();
    bootDecisions();
    powerKeyLongPress();
    chargerCurrent();
    emptyBatteryAndIdle();
    keypadRecovers();
    std::printf("%d checks, %d failed\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
