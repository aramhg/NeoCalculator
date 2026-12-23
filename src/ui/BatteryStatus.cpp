// SPDX-License-Identifier: GPL-3.0-or-later
// Port of NumOS (NeoCalculator) to the ESP32-S31 calculator board, 2026.

#include "BatteryStatus.h"

#include <cstdio>

namespace ui {

namespace {

constexpr uint32_t kColorCharging = 0x2E9E4F;
constexpr uint32_t kColorLow = 0xE03A3A;
constexpr int kLowPercent = 15;

} // namespace

BatteryStatus& batteryStatus() {
    static BatteryStatus status;
    return status;
}

lv_obj_t* createBatteryBadge(lv_obj_t* parent, const lv_color_t color) {
    lv_obj_t* badge = lv_obj_create(parent);
    lv_obj_set_size(badge, kBatteryBadgeWidth, 15);
    lv_obj_set_style_border_width(badge, 1, LV_PART_MAIN);
    lv_obj_set_style_radius(badge, 3, LV_PART_MAIN);
    lv_obj_set_style_pad_all(badge, 0, LV_PART_MAIN);
    lv_obj_remove_flag(badge, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_t* label = lv_label_create(badge);
    lv_obj_set_style_text_font(label, &lv_font_montserrat_12, LV_PART_MAIN);
    lv_obj_center(label);
    updateBatteryBadge(badge, color);
    return badge;
}

void updateBatteryBadge(lv_obj_t* badge, const lv_color_t color) {
    if (!badge) return;
    const BatteryStatus status = batteryStatus();
    lv_obj_t* label = lv_obj_get_child(badge, 0);

    char text[12];
    if (status.percent < 0) {
        std::snprintf(text, sizeof(text), "%s",
                      status.charging ? LV_SYMBOL_CHARGE : "--");
    } else {
        std::snprintf(text, sizeof(text), "%s%d",
                      status.charging ? LV_SYMBOL_CHARGE : "", status.percent);
    }
    lv_label_set_text(label, text);

    const bool low = status.percent >= 0 && status.percent <= kLowPercent;
    const bool filled = status.charging || low;
    lv_obj_set_style_bg_opa(badge, filled ? LV_OPA_COVER : LV_OPA_TRANSP,
                            LV_PART_MAIN);
    lv_obj_set_style_bg_color(
        badge, lv_color_hex(status.charging ? kColorCharging : kColorLow),
        LV_PART_MAIN);
    lv_obj_set_style_border_color(badge, color, LV_PART_MAIN);
    lv_obj_set_style_text_color(label, filled ? lv_color_white() : color,
                                LV_PART_MAIN);
}

} // namespace ui
