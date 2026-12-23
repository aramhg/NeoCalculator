// SPDX-License-Identifier: GPL-3.0-or-later
// Port of NumOS (NeoCalculator) to the ESP32-S31 calculator board, 2026.

#pragma once
#include <cstddef>
constexpr int ESP_CACHE_MSYNC_FLAG_DIR_C2M = 1;
constexpr int ESP_CACHE_MSYNC_FLAG_UNALIGNED = 2;
inline int esp_cache_msync(void*, std::size_t, int) { return 0; }
