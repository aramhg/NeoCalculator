// SPDX-License-Identifier: GPL-3.0-or-later
// Port of NumOS (NeoCalculator) to the ESP32-S31 calculator board, 2026.

#include "../../Config.h"

#if NUMOS_BOARD_CALC_S31

#include "PowerManager.h"

#include <Arduino.h>
#include <Wire.h>
#include <driver/rtc_io.h>
#include <esp_sleep.h>
#include <esp_timer.h>

#include "../../ui/BatteryStatus.h"
#include "BoardPins.h"

namespace numos::board {

namespace {

constexpr uint32_t kChargerPeriodMs = 100;
constexpr uint32_t kGaugePeriodMs = 5000;
constexpr uint32_t kKeyDebounceMs = 30;

constexpr uint8_t kGaugeVoltage = 0x02;
constexpr uint8_t kGaugeSoc = 0x04;
constexpr uint8_t kGaugeConfig = 0x0C;
// Default CONFIG with the alert flag cleared and the threshold at 1 %: ALRT is
// not routed to the CPU and must not sink current through its pull-up.
constexpr uint16_t kGaugeConfigValue = 0x971F;

bool keyPressed() { return digitalRead(kPowerKeyN) == LOW; }
bool usbPresent() { return digitalRead(kUsbPowerN) == LOW; }

bool keyHeldFor(const uint32_t durationMs) {
    const uint32_t start = millis();
    while (millis() - start < durationMs) {
        if (!keyPressed()) return false;
        delay(1);
    }
    return true;
}

void waitForKeyRelease() {
    uint32_t releasedSince = millis();
    while (millis() - releasedSince < kKeyDebounceMs) {
        if (keyPressed()) releasedSince = millis();
        delay(1);
    }
}

// EN2 EN1 = 0 1: 500 mA. EN2 EN1 = 1 0: ILIM resistor, 1.34 A. The order of
// the writes passes through 100 mA and never through 1 1 (charger standby).
void applyChargeCurrent(const bool high) {
    if (high) {
        digitalWrite(kChargerEn1, LOW);
        digitalWrite(kChargerEn2, HIGH);
    } else {
        digitalWrite(kChargerEn2, LOW);
        digitalWrite(kChargerEn1, HIGH);
    }
}

bool readGauge(const uint8_t reg, uint16_t& value) {
    Wire.beginTransmission(kGaugeAddress);
    Wire.write(reg);
    if (Wire.endTransmission(false) != 0) return false;
    if (Wire.requestFrom(kGaugeAddress, uint8_t(2)) != 2) return false;
    value = uint16_t(Wire.read() << 8);
    value |= uint16_t(Wire.read());
    return true;
}

bool writeGauge(const uint8_t reg, const uint16_t value) {
    Wire.beginTransmission(kGaugeAddress);
    Wire.write(reg);
    Wire.write(uint8_t(value >> 8));
    Wire.write(uint8_t(value));
    return Wire.endTransmission() == 0;
}

// A calculation that never ends blocks loop() and with it the power key.
// Holding the key for 6 s restarts the chip from an independent timer.
esp_timer_handle_t forcedRestartTimer = nullptr;

void startForcedRestartTimer() {
    esp_timer_create_args_t args = {};
    args.name = "power-key";
    args.callback = [](void*) {
        constexpr uint8_t kLimit = 60;
        static uint8_t held = 0;
        held = keyPressed() ? uint8_t(held + 1) : uint8_t(0);
        if (held >= kLimit) esp_restart();
    };
    if (esp_timer_create(&args, &forcedRestartTimer) == ESP_OK) {
        esp_timer_start_periodic(forcedRestartTimer, 100'000);
    }
}

} // namespace

void PowerManager::begin() {
    // Deep sleep leaves the wake pins with the low-power domain.
    rtc_gpio_deinit(gpio_num_t(kPowerKeyN));
    rtc_gpio_deinit(gpio_num_t(kUsbPowerN));
    // All of these have pull-ups on the board.
    pinMode(kPowerKeyN, INPUT);
    pinMode(kChargingN, INPUT);
    pinMode(kUsbPowerN, INPUT);
    pinMode(kChargerEn1, OUTPUT);
    pinMode(kChargerEn2, OUTPUT);
    applyChargeCurrent(false);
    Wire.begin(kI2cSda, kI2cScl, 400'000);

    const bool wokeFromSleep =
        (esp_sleep_get_wakeup_causes() & BIT(ESP_SLEEP_WAKEUP_EXT1)) != 0;
    if (wokeFromSleep) {
        // WHY not the present level: starting takes longer than a short tap.
        // The hardware remembers which pin woke the chip.
        _wokeByKey = keyPressed() ||
            (esp_sleep_get_ext1_wakeup_status() & BIT64(kPowerKeyN)) != 0;
        if (!_wokeByKey) turnOff();
    }
    updateGauge();
    if (EmptyBatteryDetector::tooLowToStart(usbPresent(),
                                            _batteryMillivolts)) {
        turnOff();
    }
    startForcedRestartTimer();
}

PowerRequest PowerManager::update(const uint32_t nowMs, const bool activity) {
    if (nowMs - _lastChargerMs >= kChargerPeriodMs) {
        _lastChargerMs = nowMs;
        updateCharger();
    }
    if (nowMs - _lastGaugeMs >= kGaugePeriodMs) {
        _lastGaugeMs = nowMs;
        updateGauge();
        _batteryEmpty = _empty.update(usbPresent(), _batteryMillivolts);
    }
    const bool longPress = _key.update(keyPressed(), nowMs);
    // On USB power nothing is gained by switching off.
    const auto idle =
        _idle.update(nowMs, activity || keyPressed() || usbPresent());
    _dimmed = idle == IdleTimer::State::Dimmed;
    if (longPress || idle == IdleTimer::State::Expired) return PowerRequest::Off;
    if (_batteryEmpty) return PowerRequest::BatteryEmpty;
    return _key.takeShortPress() ? PowerRequest::Back : PowerRequest::None;
}

void PowerManager::updateCharger() {
    const bool usb = usbPresent();
    const bool high = _current.update(
        usb, usb ? analogReadMilliVolts(kCc1Sense) : 0,
        usb ? analogReadMilliVolts(kCc2Sense) : 0);
    if (high != _highCurrent) {
        _highCurrent = high;
        applyChargeCurrent(high);
        Serial.printf("[POWER] USB input limit %s\n",
                      high ? "1.34 A" : "500 mA");
    }
    ui::batteryStatus().charging = usb && digitalRead(kChargingN) == LOW;
}

void PowerManager::updateGauge() {
    // The gauge restarts with the battery, so configure it again after errors.
    if (!_gaugeReady) _gaugeReady = writeGauge(kGaugeConfig, kGaugeConfigValue);
    uint16_t soc = 0;
    uint16_t voltage = 0;
    _gaugeReady = _gaugeReady && readGauge(kGaugeSoc, soc) &&
                  readGauge(kGaugeVoltage, voltage);
    _batteryMillivolts = _gaugeReady ? gaugeMillivolts(voltage) : 0;
    ui::batteryStatus().percent = _gaugeReady ? gaugePercent(soc) : -1;
}

void PowerManager::turnOff() {
    // The key may stay down for long after switching off.
    if (forcedRestartTimer) esp_timer_stop(forcedRestartTimer);
    if (usbPresent()) waitOnUsb();
    deepSleep();
}

void PowerManager::waitOnUsb() {
    Serial.println("[POWER] off, USB connected: charging, ready for update");
    waitForKeyRelease();
    uint32_t absentSince = millis();
    for (;;) {
        updateCharger();
        if (keyPressed() && keyHeldFor(kKeyDebounceMs)) esp_restart();
        if (usbPresent()) absentSince = millis();
        if (millis() - absentSince > 500) deepSleep();
        delay(kChargerPeriodMs / 2);
    }
}

void PowerManager::deepSleep() {
    Serial.println("[POWER] deep sleep");
    Serial.flush();
    waitForKeyRelease();
    Wire.end();
    // Board resistors take over: 500 mA limit, charger enabled.
    pinMode(kChargerEn1, INPUT);
    pinMode(kChargerEn2, INPUT);
    // Wake on the power key, and on USB to raise the charging current.
    const uint64_t wakePins = BIT64(kPowerKeyN) | BIT64(kUsbPowerN);
    esp_sleep_enable_ext1_wakeup_io(wakePins, ESP_EXT1_WAKEUP_ANY_LOW);
    esp_deep_sleep_start();
}

PowerManager& powerManager() {
    static PowerManager manager;
    return manager;
}

} // namespace numos::board

#endif
