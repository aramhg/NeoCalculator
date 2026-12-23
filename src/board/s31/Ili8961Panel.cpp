// SPDX-License-Identifier: GPL-3.0-or-later
// Port of NumOS (NeoCalculator) to the ESP32-S31 calculator board, 2026.

#include "../../Config.h"

#if NUMOS_BOARD_CALC_S31

#include "Ili8961Panel.h"

#include <Arduino.h>
#include <cstring>
#include <esp_cache.h>
#include <esp_lcd_panel_rgb.h>

#include "BoardPins.h"

namespace numos::board {

namespace {

// ILI8961 datasheet V0.03, section 16.5 (parallel RGB, HV mode): 6.2 MHz typ,
// 390 clocks per line with 61 before the image, 21 lines before the image.
constexpr uint32_t kPixelClockHz = 6'200'000;
constexpr uint32_t kHsyncWidth = 1;
constexpr uint32_t kHsyncBackPorch = 60;
constexpr uint32_t kHsyncFrontPorch = 9;
constexpr uint32_t kVsyncWidth = 1;
constexpr uint32_t kVsyncBackPorch = 20;
constexpr uint32_t kVsyncFrontPorch = 1;
constexpr uint32_t kFrameMs = 17;  // 390 * 262 / 6.2 MHz = 16.5 ms

struct RegisterValue {
    uint8_t address;
    uint8_t value;
};

constexpr uint8_t kRegPowerControl = 0x05;
constexpr uint8_t kRegStandby = 0x2B;

// Only what must differ from the reset defaults. NOT YET SEEN ON A REAL PANEL.
constexpr RegisterValue kInitSequence[] = {
    // GRB = 0: reset all registers.
    {kRegPowerControl, 0x1C},
    // GRB = 1, PWM_EN = 0: the board has its own backlight driver (TPS61169).
    {kRegPowerControl, 0x5C},
    // CF_SEL = 1: RGB stripe colour filter. The reset default is delta; stripe
    // is read off the panel drawing (3 x 0.06125 mm columns per pixel).
    {0x2F, 0x71},
    // STB = 1: leave standby.
    {kRegStandby, 0x01},
};

constexpr int kOutputPins[] = {
    kLcdPclk, kLcdDe, kLcdHsync, kLcdVsync, kLcdSpiCs, kLcdSpiClk, kLcdSpiData,
};

void waitFrames(const uint32_t frames) { delay(frames * kFrameMs); }

} // namespace

void Ili8961Panel::holdUnpowered() {
    // WHY: a high level on any signal would feed the unpowered controller
    // through its input protection diodes.
    const auto low = [](const int pin) {
        pinMode(pin, OUTPUT);
        digitalWrite(pin, LOW);
    };
    low(kLcdPower);
    for (const int pin : kLcdData) low(pin);
    for (const int pin : kOutputPins) low(pin);
    low(kLcdStandbyN);
}

void Ili8961Panel::writeRegister(const uint8_t address, const uint8_t value) {
    // Frame: A6, R/W (0 = write), A5..A0, D7..D0. The controller samples on
    // the rising clock edge; all minimum widths are 50 ns, 400 ns between frames.
    const uint16_t frame = uint16_t(((address & 0x40U) << 9U) |
                                    ((address & 0x3FU) << 8U) | value);
    digitalWrite(kLcdSpiClk, LOW);
    digitalWrite(kLcdSpiCs, LOW);
    delayMicroseconds(1);
    for (int bit = 15; bit >= 0; --bit) {
        digitalWrite(kLcdSpiData, (frame >> bit) & 1U ? HIGH : LOW);
        delayMicroseconds(1);
        digitalWrite(kLcdSpiClk, HIGH);
        delayMicroseconds(1);
        digitalWrite(kLcdSpiClk, LOW);
    }
    delayMicroseconds(1);
    digitalWrite(kLcdSpiCs, HIGH);
    delayMicroseconds(1);
}

esp_err_t Ili8961Panel::powerOn() {
    if (_panel) return ESP_OK;

    holdUnpowered();
    digitalWrite(kLcdPower, HIGH);
    delay(10);
    digitalWrite(kLcdSpiCs, HIGH);
    digitalWrite(kLcdStandbyN, HIGH);
    delay(10);

    esp_lcd_rgb_panel_config_t config = {};
    config.clk_src = LCD_CLK_SRC_DEFAULT;
    config.timings.pclk_hz = kPixelClockHz;
    config.timings.h_res = kWidth;
    config.timings.v_res = kHeight;
    config.timings.hsync_pulse_width = kHsyncWidth;
    config.timings.hsync_back_porch = kHsyncBackPorch;
    config.timings.hsync_front_porch = kHsyncFrontPorch;
    config.timings.vsync_pulse_width = kVsyncWidth;
    config.timings.vsync_back_porch = kVsyncBackPorch;
    config.timings.vsync_front_porch = kVsyncFrontPorch;
    // The controller latches on the rising edge, so data changes on the falling
    // one. HSYNC and VSYNC are active low, DE active high (R0Ch defaults).
    config.timings.flags.pclk_active_neg = 1;
    config.data_width = kLcdData.size();
    config.in_color_format = LCD_COLOR_FMT_RGB565;
    config.out_color_format = LCD_COLOR_FMT_RGB565;
    config.num_fbs = 1;
    // WHY no bounce buffers: they are refilled by an interrupt that stalls
    // while LittleFS writes flash. DMA straight from PSRAM does not, and the
    // S31 has PSRAM on its own bus.
    config.bounce_buffer_size_px = 0;
    config.dma_burst_size = 64;
    config.hsync_gpio_num = gpio_num_t(kLcdHsync);
    config.vsync_gpio_num = gpio_num_t(kLcdVsync);
    config.de_gpio_num = gpio_num_t(kLcdDe);
    config.pclk_gpio_num = gpio_num_t(kLcdPclk);
    config.disp_gpio_num = GPIO_NUM_NC;
    for (int& pin : reinterpret_cast<int(&)[ESP_LCD_RGB_BUS_WIDTH_MAX]>(
             config.data_gpio_nums)) {
        pin = -1;
    }
    for (std::size_t i = 0; i < kLcdData.size(); ++i) {
        config.data_gpio_nums[i] = gpio_num_t(kLcdData[i]);
    }
    config.flags.fb_in_psram = 1;

    esp_err_t error = esp_lcd_new_rgb_panel(&config, &_panel);
    if (error == ESP_OK) error = esp_lcd_panel_reset(_panel);
    if (error == ESP_OK) error = esp_lcd_panel_init(_panel);
    if (error != ESP_OK) {
        if (_panel) esp_lcd_panel_del(_panel);
        _panel = nullptr;
        holdUnpowered();
        return error;
    }

    void* frame = nullptr;
    if (esp_lcd_rgb_panel_get_frame_buffer(_panel, 1, &frame) == ESP_OK) {
        const std::size_t bytes = std::size_t(kWidth) * kHeight * 2U;
        std::memset(frame, 0, bytes);
        esp_cache_msync(frame, bytes,
                        ESP_CACHE_MSYNC_FLAG_DIR_C2M |
                            ESP_CACHE_MSYNC_FLAG_UNALIGNED);
    }

    waitFrames(2);
    for (const auto& step : kInitSequence) {
        writeRegister(step.address, step.value);
        waitFrames(2);
    }
    // Charge pumps and VCOM settle before the caller turns the backlight on.
    waitFrames(8);
    return ESP_OK;
}

void Ili8961Panel::powerOff() {
    if (_panel) {
        writeRegister(kRegStandby, 0x00);
        waitFrames(6);
        esp_lcd_panel_del(_panel);
        _panel = nullptr;
    }
    holdUnpowered();
}

void Ili8961Panel::draw(const int x0, const int y0, const int x1, const int y1,
                        const uint16_t* pixels) {
    if (_panel) esp_lcd_panel_draw_bitmap(_panel, x0, y0, x1, y1, pixels);
}

} // namespace numos::board

#endif
