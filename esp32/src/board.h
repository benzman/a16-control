// ESP32-2432S028 "Cheap Yellow Display", ST7789 variant (240x320), XPT2046 touch.
#pragma once

#include <LovyanGFX.hpp>

namespace board {

// display (HSPI)
constexpr int TFT_SCLK = 14, TFT_MOSI = 13, TFT_MISO = 12, TFT_DC = 2, TFT_CS = 15, TFT_RST = -1, TFT_BL = 21;
// touch (VSPI, own pins)
constexpr int TOUCH_CLK = 25, TOUCH_MOSI = 32, TOUCH_MISO = 39, TOUCH_CS = 33, TOUCH_IRQ = 36;
// raw touch range -> screen (portrait, no axis swap), measured on this unit
constexpr int TOUCH_X_MIN = 200, TOUCH_X_MAX = 3800, TOUCH_Y_MIN = 200, TOUCH_Y_MAX = 3700;
constexpr int WIDTH = 240, HEIGHT = 320;

class Display : public lgfx::LGFX_Device {
    lgfx::Panel_ST7789 panel_;
    lgfx::Bus_SPI bus_;
    lgfx::Light_PWM light_;

public:
    Display() {
        auto b = bus_.config();
        b.spi_host = HSPI_HOST;
        b.spi_mode = 0;
        b.freq_write = 40000000;
        b.freq_read = 20000000;
        b.spi_3wire = false;
        b.use_lock = true;
        b.dma_channel = SPI_DMA_CH_AUTO;
        b.pin_sclk = TFT_SCLK;
        b.pin_mosi = TFT_MOSI;
        b.pin_miso = TFT_MISO;
        b.pin_dc = TFT_DC;
        bus_.config(b);
        panel_.setBus(&bus_);

        auto p = panel_.config();
        p.pin_cs = TFT_CS;
        p.pin_rst = TFT_RST;
        p.pin_busy = -1;
        p.memory_width = WIDTH;
        p.memory_height = HEIGHT;
        p.panel_width = WIDTH;
        p.panel_height = HEIGHT;
        p.offset_rotation = 0;
        p.readable = true;
        p.invert = false;
        p.rgb_order = false;
        p.bus_shared = false;
        panel_.config(p);

        auto l = light_.config();
        l.pin_bl = TFT_BL;
        l.invert = false;
        l.freq = 44100;
        l.pwm_channel = 7;
        light_.config(l);
        panel_.setLight(&light_);

        setPanel(&panel_);
    }
};

}  // namespace board
