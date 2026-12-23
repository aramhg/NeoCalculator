// SPDX-License-Identifier: GPL-3.0-or-later
// Port of NumOS (NeoCalculator) to the ESP32-S31 calculator board, 2026.

#pragma once

// A message box above every screen, for faults the user has to know about.

#include <lvgl.h>

namespace ui {

class SystemNotice {
public:
    SystemNotice() = default;
    SystemNotice(const SystemNotice&) = delete;
    SystemNotice& operator=(const SystemNotice&) = delete;

    void show(const char* text);
    void hide();
    bool visible() const { return _box != nullptr; }

private:
    lv_obj_t* _box = nullptr;
};

} // namespace ui
