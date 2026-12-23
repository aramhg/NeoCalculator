// SPDX-License-Identifier: GPL-3.0-or-later
// Port of NumOS (NeoCalculator) to the ESP32-S31 calculator board, 2026.

#pragma once

enum gpio_num_t { GPIO_NUM_NC = -1, GPIO_NUM_MAX = 62 };
inline int rtc_gpio_deinit(gpio_num_t) { return 0; }
