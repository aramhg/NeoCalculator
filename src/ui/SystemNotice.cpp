// SPDX-License-Identifier: GPL-3.0-or-later
// Port of NumOS (NeoCalculator) to the ESP32-S31 calculator board, 2026.

#include "SystemNotice.h"

namespace ui {

void SystemNotice::show(const char* text) {
    hide();
    _box = lv_obj_create(lv_layer_top());
    lv_obj_set_size(_box, 280, LV_SIZE_CONTENT);
    lv_obj_center(_box);
    lv_obj_set_style_bg_color(_box, lv_color_white(), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(_box, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_color(_box, lv_color_hex(0xE03A3A), LV_PART_MAIN);
    lv_obj_set_style_border_width(_box, 2, LV_PART_MAIN);
    lv_obj_set_style_radius(_box, 6, LV_PART_MAIN);
    lv_obj_set_style_pad_all(_box, 14, LV_PART_MAIN);
    lv_obj_remove_flag(_box, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_t* label = lv_label_create(_box);
    lv_obj_set_width(label, LV_PCT(100));
    lv_label_set_text(label, text);
    lv_obj_set_style_text_font(label, &lv_font_montserrat_14, LV_PART_MAIN);
    lv_obj_set_style_text_color(label, lv_color_black(), LV_PART_MAIN);
}

void SystemNotice::hide() {
    if (_box) lv_obj_delete(_box);
    _box = nullptr;
}

} // namespace ui
