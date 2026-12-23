// SPDX-License-Identifier: GPL-3.0-or-later
// Port of NumOS (NeoCalculator) to the ESP32-S31 calculator board, 2026.

#pragma once
#include "esp_err.h"
struct FakePanel;
using esp_lcd_panel_handle_t = FakePanel*;
