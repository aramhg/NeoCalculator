// SPDX-License-Identifier: GPL-3.0-or-later
// Port of NumOS (NeoCalculator) to the ESP32-S31 calculator board, 2026.

#pragma once

#include <cstdint>

#include "esp_err.h"

struct esp_timer_create_args_t {
    void (*callback)(void*);
    const char* name;
};
struct FakeTimer {
    bool running = false;
};
using esp_timer_handle_t = FakeTimer*;
inline FakeTimer fakeTimer;
inline void (*fakeTimerCallback)(void*) = nullptr;
inline int esp_timer_create(const esp_timer_create_args_t* args,
                            esp_timer_handle_t* handle) {
    fakeTimerCallback = args->callback;
    *handle = &fakeTimer;
    return ESP_OK;
}
inline int esp_timer_start_periodic(esp_timer_handle_t timer, uint64_t) {
    timer->running = true;
    return ESP_OK;
}
inline int esp_timer_stop(esp_timer_handle_t timer) {
    timer->running = false;
    return ESP_OK;
}
