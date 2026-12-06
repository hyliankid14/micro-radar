#pragma once

#include <Arduino.h>
#include "LGFX.h"
#include "ThemePalette.h"

// Enable UI_FIT_DEBUG to log any text slot that had to shrink or truncate
#ifndef UI_FIT_DEBUG
#define UI_FIT_DEBUG 1
#endif

namespace Ui
{
    // 4 px spacing grid & consistent radii
    constexpr int SP_1 = 4;
    constexpr int SP_2 = 8;
    constexpr int SP_3 = 12;
    constexpr int SP_4 = 16;
    constexpr int SP_6 = 24;

    constexpr int RAD_SM = 6;
    constexpr int RAD_MD = 10;

    using FontRole = ::UiFontRole;

    inline void InitFonts() { ::InitB612Fonts(); }

    template <typename Gfx>
    inline void SetFont(Gfx& g, FontRole role)
    {
        ::SetUiFont(g, role);
    }

    // Ellipsize text at word boundary when possible so it fits within maxW px
    template <typename Gfx>
    inline String Ellipsize(Gfx& g, const String& text, int maxW, const char* slotTag = nullptr)
    {
        if (maxW <= 8) return "";
        if (g.textWidth(text) <= maxW) return text;
#if UI_FIT_DEBUG
        static unsigned long lastLogMs = 0;
        if (slotTag && millis() - lastLogMs > 2000) {
            lastLogMs = millis();
            Serial.printf("[UI] '%s' (%dpx) truncated to %dpx [%s]\n",
                          text.c_str(), static_cast<int>(g.textWidth(text)), maxW, slotTag);
        }
#endif
        const String ell = "...";
        int ellW = g.textWidth(ell);
        if (ellW >= maxW) return "";
        String out = text;
        while (out.length() > 1 && g.textWidth(out) + ellW > maxW) {
            out.remove(out.length() - 1);
        }
        out.trim();
        return out + ell;
    }

    // Pick the largest font from `roles` (ordered largest -> smallest) where `text` fits inside `maxW`.
    // If none fits, selects the smallest role and returns the ellipsized string.
    template <typename Gfx>
    inline String FitText(Gfx& g, const String& text, int maxW, const FontRole* roles, size_t roleCount, const char* slotTag = nullptr)
    {
        for (size_t i = 0; i < roleCount; ++i) {
            SetFont(g, roles[i]);
            if (g.textWidth(text) <= maxW) {
                return text;
            }
        }
        SetFont(g, roles[roleCount - 1]);
        return Ellipsize(g, text, maxW, slotTag);
    }

    // Blend two 24-bit RGB888 colors (alpha 0..255 of fg over bg)
    inline uint32_t Blend(uint32_t bg, uint32_t fg, uint8_t alpha)
    {
        uint32_t br = (bg >> 16) & 0xFF, bgc = (bg >> 8) & 0xFF, bb = bg & 0xFF;
        uint32_t fr = (fg >> 16) & 0xFF, fgc = (fg >> 8) & 0xFF, fb = fg & 0xFF;
        uint8_t r = static_cast<uint8_t>((br * (255 - alpha) + fr * alpha) / 255);
        uint8_t g = static_cast<uint8_t>((bgc * (255 - alpha) + fgc * alpha) / 255);
        uint8_t b = static_cast<uint8_t>((bb * (255 - alpha) + fb * alpha) / 255);
        return lgfx::color888(r, g, b);
    }

    inline uint32_t HeaderTextPrimary(const ThemePalette& t)
    {
        return t.isLight ? lgfx::color888(248, 250, 252) : t.textPrimary;
    }

    inline uint32_t HeaderTextSecondary(const ThemePalette& t)
    {
        return t.isLight ? lgfx::color888(200, 212, 228) : t.textSecondary;
    }

    inline void DrawCard(LGFX_Sprite& buf, int x, int y, int w, int h, uint32_t fill, uint32_t border, int r = RAD_SM)
    {
        buf.fillRoundRect(x, y, w, h, r, fill);
        if (border != fill) {
            buf.drawRoundRect(x, y, w, h, r, border);
        }
    }

    inline void DrawPill(LGFX_Sprite& buf, int x, int y, int h, const String& label, uint32_t bg, uint32_t border, uint32_t fg, int maxW = 140)
    {
        SetFont(buf, FONT_XS);
        String fit = Ellipsize(buf, label, maxW - 14);
        int w = max(44, static_cast<int>(buf.textWidth(fit)) + 14);
        buf.fillRoundRect(x, y, w, h, 4, bg);
        if (border != bg) buf.drawRoundRect(x, y, w, h, 4, border);
        buf.setTextColor(fg);
        int ty = y + (h - buf.fontHeight()) / 2;
        buf.drawCentreString(fit, x + w / 2, ty);
    }

    inline void DrawStatTile(
        LGFX_Sprite& buf,
        int x, int y, int w, int h,
        const char* label,
        const String& value,
        const String& unitOrSub,
        const ThemePalette& theme,
        FontRole valueRole = FONT_MD)
    {
        DrawCard(buf, x, y, w, h, theme.bgSecondary, theme.borderSecondary, RAD_SM);

        SetFont(buf, FONT_XS);
        int subW = unitOrSub.isEmpty() ? 0 : (static_cast<int>(buf.textWidth(unitOrSub)) + 8);
        buf.setTextColor(theme.textMuted);
        buf.drawString(Ellipsize(buf, label, w - 16 - subW, label), x + 8, y + 6);
        if (!unitOrSub.isEmpty()) {
            buf.setTextColor(theme.textAccent);
            buf.drawRightString(unitOrSub, x + w - 8, y + 6);
        }

        const FontRole roles[3] = { valueRole, FONT_MONO, FONT_SM };
        String fitVal = FitText(buf, value, w - 16, roles, 3, label);
        buf.setTextColor(theme.textPrimary);
        int valY = y + h - buf.fontHeight() - 6;
        buf.drawString(fitVal, x + 8, max(y + 18, valY));
    }

    // Small crisp aircraft icon for headers (replaces the old striped "AIR" box)
    inline void DrawPlaneGlyph(LGFX_Sprite& buf, int cx, int cy, uint32_t color, int size = 10)
    {
        int s = size;
        // Fuselage pointing right
        buf.fillRoundRect(cx - s, cy - 1, s * 2, 3, 1, color);
        // Swept wings
        buf.fillTriangle(cx + 2, cy - 1, cx - 3, cy - s + 1, cx - 4, cy - 1, color);
        buf.fillTriangle(cx + 2, cy + 1, cx - 3, cy + s - 1, cx - 4, cy + 1, color);
        // Tail fin
        buf.fillTriangle(cx - s + 3, cy, cx - s, cy - s / 2 - 1, cx - s, cy, color);
    }

    inline void DrawPinGlyph(LGFX_Sprite& buf, int cx, int cy, uint32_t color)
    {
        // Classic upright pushpin / thumbtack centred around (cx, cy)
        buf.fillRoundRect(cx - 4, cy - 7, 9, 3, 1, color);           // Top cap
        buf.fillRect(cx - 2, cy - 4, 5, 4, color);                   // Neck
        buf.fillRoundRect(cx - 6, cy, 13, 3, 1, color);              // Base flange
        buf.fillTriangle(cx - 1, cy + 3, cx + 1, cy + 3, cx, cy + 8, color); // Needle
    }

    inline void DrawPinButton(LGFX_Sprite& buf, int x, int y, int w, int h, bool pinned, const ThemePalette& theme)
    {
        uint32_t bg = pinned ? theme.textPinned : Blend(theme.bgHeader, theme.bgSecondary, 140);
        uint32_t border = pinned ? theme.textPinned : theme.borderSecondary;
        uint32_t fg = pinned ? lgfx::color888(15, 15, 20) : HeaderTextSecondary(theme);
        buf.fillRoundRect(x, y, w, h, 6, bg);
        buf.drawRoundRect(x, y, w, h, 6, border);
        DrawPinGlyph(buf, x + w / 2, y + h / 2, fg);
    }

    // Crisp vector arrow indicating vertical movement: dir > 0 (climb ↗), dir < 0 (descent ↘), dir == 0 (level →)
    inline void DrawVerticalArrow(LGFX_Sprite& buf, int cx, int cy, int dir, uint32_t color)
    {
        if (dir > 0) {
            buf.drawLine(cx - 4, cy + 4, cx + 2, cy - 2, color);
            buf.drawLine(cx - 4, cy + 3, cx + 1, cy - 2, color);
            buf.drawLine(cx - 3, cy + 4, cx + 2, cy - 1, color);
            buf.fillTriangle(cx + 5, cy - 5, cx - 1, cy - 4, cx + 4, cy + 1, color);
        } else if (dir < 0) {
            buf.drawLine(cx - 4, cy - 4, cx + 2, cy + 2, color);
            buf.drawLine(cx - 4, cy - 3, cx + 1, cy + 2, color);
            buf.drawLine(cx - 3, cy - 4, cx + 2, cy + 1, color);
            buf.fillTriangle(cx + 5, cy + 5, cx - 1, cy + 4, cx + 4, cy - 1, color);
        } else {
            buf.fillRect(cx - 5, cy - 1, 6, 3, color);
            buf.fillTriangle(cx + 5, cy, cx + 1, cy - 4, cx + 1, cy + 4, color);
        }
    }
} // namespace Ui
