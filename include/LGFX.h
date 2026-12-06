#pragma once

#include <LovyanGFX.hpp>

#ifdef CROWPANEL_7
#include <lgfx/v1/platforms/esp32s3/Panel_RGB.hpp>
#include <lgfx/v1/platforms/esp32s3/Bus_RGB.hpp>
#ifdef CROWPANEL_BUFFERED
#include "CrowPanelRGB.h"
#else
#include <hal/lcd_ll.h>
#endif

class LGFX : public lgfx::LGFX_Device
{
#ifdef CROWPANEL_BUFFERED
    CrowPanelRGBPanel panel;
    CrowPanelRGBBus bus;
#else
    lgfx::Panel_RGB panel;
    lgfx::Bus_RGB bus;
#endif

public:
    LGFX()
    {
        auto cfg = bus.config();
        cfg.panel = &panel;
        cfg.pin_d0 = 15; cfg.pin_d1 = 7; cfg.pin_d2 = 6; cfg.pin_d3 = 5; cfg.pin_d4 = 4;
        cfg.pin_d5 = 9; cfg.pin_d6 = 46; cfg.pin_d7 = 3; cfg.pin_d8 = 8; cfg.pin_d9 = 16; cfg.pin_d10 = 1;
        cfg.pin_d11 = 14; cfg.pin_d12 = 21; cfg.pin_d13 = 47; cfg.pin_d14 = 48; cfg.pin_d15 = 45;
        cfg.pin_henable = 41; cfg.pin_vsync = 40; cfg.pin_hsync = 39; cfg.pin_pclk = 0;
        cfg.freq_write = 14000000;
        cfg.hsync_polarity = 0; cfg.hsync_front_porch = 40;
        cfg.hsync_pulse_width = 48; cfg.hsync_back_porch = 40;
        cfg.vsync_polarity = 0; cfg.vsync_front_porch = 1;
        cfg.vsync_pulse_width = 31; cfg.vsync_back_porch = 13;
        cfg.pclk_active_neg = 1;
        cfg.de_idle_high = 0;
        cfg.pclk_idle_high = 0;
        bus.config(cfg);
        auto panelCfg = panel.config();
        panelCfg.memory_width = panelCfg.panel_width = 800;
        panelCfg.memory_height = panelCfg.panel_height = 480;
        panel.config(panelCfg);
        panel.setBus(&bus);
        setPanel(&panel);
    }

#ifndef CROWPANEL_BUFFERED
    bool init()
    {
        if (!lgfx::LGFX_Device::init()) return false;
        // LovyanGFX's RGB bus ignores pclk_active_neg when configuring LCD_CAM.
        lcd_ll_set_pixel_clock_edge(&LCD_CAM, bus.config().pclk_active_neg);
        LCD_CAM.lcd_user.lcd_update = 1;
        return true;
    }
#endif
};
#else
class LGFX : public lgfx::LGFX_Device
{
    lgfx::Panel_ST7789 _panel_instance;
    lgfx::Bus_SPI _bus_instance;
    lgfx::Light_PWM _light_instance;

public:
    LGFX(void)
    {
        {
            auto cfg = _bus_instance.config();
            cfg.spi_host = SPI2_HOST;
            cfg.freq_write = 40000000;
            cfg.spi_mode = 0;
            cfg.pin_sclk = 38;
            cfg.pin_mosi = 39;
            cfg.pin_miso = -1;
            cfg.pin_dc = 45;
            
            _bus_instance.config(cfg);
            _panel_instance.setBus(&_bus_instance);
        }
        {
            auto cfg = _panel_instance.config();
            cfg.pin_cs = 21;
            cfg.pin_rst = 40;
            cfg.pin_busy = -1;
            cfg.memory_width = 240;
            cfg.memory_height = 240;
            cfg.offset_x = 0;
            cfg.offset_y = 0;
            cfg.offset_rotation = 0;
            cfg.dummy_read_pixel = 8;
            cfg.dummy_read_bits = 1;
            cfg.readable = false;
            cfg.invert = false;
            cfg.rgb_order = false;
            cfg.dlen_16bit = false;
            cfg.bus_shared = false;
            
            _panel_instance.config(cfg);
        }
        {
            auto cfg = _light_instance.config();
            cfg.pin_bl = 46;
            cfg.invert = false;
            cfg.freq = 44100;
            cfg.pwm_channel = 7;
            
            _light_instance.config(cfg);
            _panel_instance.setLight(&_light_instance);
        }
        
        setPanel(&_panel_instance);
    }
};
#endif

// ---------------------------------------------------------------------------
// UI typography. On the 7" CrowPanel the legacy bitmap fonts (1/2/4/6) are replaced
// by anti-aliased DejaVu faces for a cleaner look. Set UI_SMOOTH_FONTS to 0 to revert.
// ---------------------------------------------------------------------------
#ifdef CROWPANEL_7
#include "B612Fonts.h"
#endif

enum UiFontRole : uint8_t {
    FONT_XS   = 0, // B612 Regular 11px — micro labels, tags, captions
    FONT_SM   = 1, // B612 Regular 13px — body, airline name, city pairs
    FONT_MONO = 2, // B612 Mono Bold 14px — tabular numbers, callsigns
    FONT_MD   = 3, // B612 Bold 16px — button labels, section headers
    FONT_LG   = 4, // B612 Bold 22px — card callsign, stat values
    FONT_XL   = 5, // B612 Mono Bold 34px — airport IATA codes, clock
    FONT_CLOCK = 6, // B612 Bold 96px — smooth ambient clock digits
    FONT_COUNT = 7
};

#ifdef CROWPANEL_7
struct B612FontSlot {
    lgfx::PointerWrapper data;
    lgfx::VLWfont vlw;
    bool loaded = false;
};

inline B612FontSlot& GetB612FontSlot(UiFontRole role)
{
    static B612FontSlot slots[FONT_COUNT];
    return slots[static_cast<uint8_t>(role)];
}

inline void InitB612Fonts()
{
    struct Spec { UiFontRole role; const uint8_t* bytes; uint32_t len; };
    const Spec specs[FONT_COUNT] = {
        { FONT_XS,   B612_XS_11_VLW,   sizeof(B612_XS_11_VLW) },
        { FONT_SM,   B612_SM_13_VLW,   sizeof(B612_SM_13_VLW) },
        { FONT_MONO, B612_MONO_14_VLW, sizeof(B612_MONO_14_VLW) },
        { FONT_MD,   B612_MD_16_VLW,   sizeof(B612_MD_16_VLW) },
        { FONT_LG,    B612_LG_22_VLW,    sizeof(B612_LG_22_VLW) },
        { FONT_XL,    B612_XL_34_VLW,    sizeof(B612_XL_34_VLW) },
        { FONT_CLOCK, B612_CLOCK_96_VLW, sizeof(B612_CLOCK_96_VLW) },
    };
    for (const auto& s : specs) {
        B612FontSlot& slot = GetB612FontSlot(s.role);
        if (slot.loaded) continue;
        slot.data.set(s.bytes, s.len);
        slot.loaded = slot.vlw.loadFont(&slot.data);
        if (!slot.loaded) {
            Serial.printf("[UI] Failed to load VLW font role %d\n", static_cast<int>(s.role));
        }
    }
}

template <typename Gfx>
inline void SetUiFont(Gfx& g, UiFontRole role)
{
    B612FontSlot& slot = GetB612FontSlot(role);
    if (slot.loaded) {
        g.setFont(&slot.vlw);
        return;
    }
    switch (role) {
        case FONT_XS:   g.setFont(&lgfx::fonts::DejaVu9);  break;
        case FONT_SM:   g.setFont(&lgfx::fonts::DejaVu12); break;
        case FONT_MONO: g.setFont(&lgfx::fonts::DejaVu12); break;
        case FONT_MD:   g.setFont(&lgfx::fonts::DejaVu12); break;
        case FONT_LG:   g.setFont(&lgfx::fonts::DejaVu24); break;
        case FONT_XL:   g.setFont(&lgfx::fonts::DejaVu40); break;
        default:        g.setFont(&lgfx::fonts::DejaVu12); break;
    }
}
#else
inline void InitB612Fonts() {}
template <typename Gfx>
inline void SetUiFont(Gfx& g, UiFontRole role)
{
    g.setTextFont(role >= FONT_LG ? 4 : (role >= FONT_SM ? 2 : 1));
}
#endif

template <typename Gfx>
inline void UseFont(Gfx& g, int legacyFont)
{
#ifdef CROWPANEL_7
    switch (legacyFont) {
        case 1:  SetUiFont(g, FONT_XS); break;
        case 2:  SetUiFont(g, FONT_SM); break;
        case 4:  SetUiFont(g, FONT_LG); break;
        case 6:  SetUiFont(g, FONT_XL); break;
        default: SetUiFont(g, FONT_SM); break;
    }
#else
    g.setTextFont(legacyFont);
#endif
}
