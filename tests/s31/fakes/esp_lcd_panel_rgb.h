// SPDX-License-Identifier: GPL-3.0-or-later
// Port of NumOS (NeoCalculator) to the ESP32-S31 calculator board, 2026.

#pragma once

// RGB panel peripheral: keeps the configuration and a frame buffer.

#include <cstdint>
#include <vector>

#include "Arduino.h"
#include "driver/rtc_io.h"
#include "esp_lcd_panel_ops.h"

constexpr int ESP_LCD_RGB_BUS_WIDTH_MAX = 24;
enum { LCD_CLK_SRC_DEFAULT = 1 };
enum { LCD_COLOR_FMT_RGB565 = 1 };

struct esp_lcd_rgb_panel_config_t {
    int clk_src;
    struct {
        uint32_t pclk_hz, h_res, v_res;
        uint32_t hsync_pulse_width, hsync_back_porch, hsync_front_porch;
        uint32_t vsync_pulse_width, vsync_back_porch, vsync_front_porch;
        struct {
            uint32_t hsync_idle_low : 1, vsync_idle_low : 1, de_idle_high : 1,
                pclk_active_neg : 1, pclk_idle_high : 1;
        } flags;
    } timings;
    std::size_t data_width;
    int in_color_format, out_color_format;
    std::size_t num_fbs, bounce_buffer_size_px, dma_burst_size;
    gpio_num_t hsync_gpio_num, vsync_gpio_num, de_gpio_num, pclk_gpio_num,
        disp_gpio_num;
    gpio_num_t data_gpio_nums[ESP_LCD_RGB_BUS_WIDTH_MAX];
    struct {
        uint32_t fb_in_psram : 1;
    } flags;
};

struct FakePanel {
    esp_lcd_rgb_panel_config_t config;
    std::vector<uint16_t> frame;
    bool running = false;
};
inline FakePanel* fakePanel = nullptr;

inline esp_err_t esp_lcd_new_rgb_panel(const esp_lcd_rgb_panel_config_t* config,
                                       esp_lcd_panel_handle_t* panel) {
    fakePanel = *panel = new FakePanel{*config, {}, false};
    fakePanel->frame.assign(320 * 240, 0xFFFF);
    return ESP_OK;
}
inline esp_err_t esp_lcd_panel_reset(esp_lcd_panel_handle_t) { return ESP_OK; }
inline esp_err_t esp_lcd_panel_init(esp_lcd_panel_handle_t panel) {
    panel->running = true;
    return ESP_OK;
}
inline esp_err_t esp_lcd_panel_del(esp_lcd_panel_handle_t panel) {
    delete panel;
    fakePanel = nullptr;
    return ESP_OK;
}
inline esp_err_t esp_lcd_rgb_panel_get_frame_buffer(
    esp_lcd_panel_handle_t panel, uint32_t, void** frame) {
    *frame = panel->frame.data();
    return ESP_OK;
}
inline esp_err_t esp_lcd_panel_draw_bitmap(esp_lcd_panel_handle_t panel, int x0,
                                           int y0, int x1, int y1,
                                           const void* pixels) {
    const auto* source = static_cast<const uint16_t*>(pixels);
    for (int y = y0; y < y1; ++y) {
        for (int x = x0; x < x1; ++x) {
            panel->frame[std::size_t(y * 320 + x)] = *source++;
        }
    }
    return ESP_OK;
}
