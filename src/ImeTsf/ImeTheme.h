#pragma once

#include <Windows.h>

#include <algorithm>
#include <cstdint>

namespace commonime::tsf {

enum class BadgeTone {
    Neutral,
    Correction,
    Prediction,
    Learned,
};

struct BadgeColors final {
    COLORREF background;
    COLORREF text;
};

struct FluentPalette final {
    COLORREF background;
    COLORREF chrome_background;
    COLORREF text;
    COLORREF muted_text;
    COLORREF subtle_text;
    COLORREF selected_background;
    COLORREF selected_text;
    COLORREF hover_background;
    COLORREF preview_background;
    COLORREF preview_bar;
    COLORREF border;
    COLORREF separator;
    COLORREF accent;
};

[[nodiscard]] constexpr COLORREF BlendColor(
    COLORREF base, COLORREF overlay, int overlay_alpha_255) noexcept {
    const int alpha = (std::clamp)(overlay_alpha_255, 0, 255);
    const int inverse = 255 - alpha;
    const int r = (static_cast<int>(GetRValue(base)) * inverse +
                   static_cast<int>(GetRValue(overlay)) * alpha + 127) / 255;
    const int g = (static_cast<int>(GetGValue(base)) * inverse +
                   static_cast<int>(GetGValue(overlay)) * alpha + 127) / 255;
    const int b = (static_cast<int>(GetBValue(base)) * inverse +
                   static_cast<int>(GetBValue(overlay)) * alpha + 127) / 255;
    return RGB(r, g, b);
}

[[nodiscard]] constexpr int ColorLuminance(COLORREF color) noexcept {
    return (299 * static_cast<int>(GetRValue(color)) +
            587 * static_cast<int>(GetGValue(color)) +
            114 * static_cast<int>(GetBValue(color))) / 1000;
}

[[nodiscard]] constexpr COLORREF NormalizeAccentColor(COLORREF raw, bool dark_mode) noexcept {
    const int luma = ColorLuminance(raw);
    if (dark_mode) {
        if (luma >= 150) {
            return raw;
        }
        const int lift = (std::clamp)((160 - luma) * 255 / (std::max)(1, 255 - luma), 48, 175);
        return BlendColor(raw, RGB(255, 255, 255), lift);
    }
    if (luma <= 135) {
        return raw;
    }
    const int darken = (std::clamp)((luma - 125) * 255 / (std::max)(1, luma), 48, 175);
    return BlendColor(raw, RGB(0, 0, 0), darken);
}

[[nodiscard]] inline bool HighContrastEnabled() noexcept {
    HIGHCONTRASTW high_contrast{};
    high_contrast.cbSize = sizeof(high_contrast);
    return SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(high_contrast), &high_contrast, 0) &&
           (high_contrast.dwFlags & HCF_HIGHCONTRASTON) != 0;
}

[[nodiscard]] inline bool AppsUseDarkMode() noexcept {
    DWORD light_theme = 1;
    DWORD size = sizeof(light_theme);
    const LSTATUS status = RegGetValueW(
        HKEY_CURRENT_USER,
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
        L"AppsUseLightTheme",
        RRF_RT_REG_DWORD,
        nullptr,
        &light_theme,
        &size);
    return status == ERROR_SUCCESS && light_theme == 0;
}

[[nodiscard]] inline COLORREF ReadSystemAccentColor(bool dark_mode) noexcept {
    DWORD abgr = 0;
    DWORD size = sizeof(abgr);
    const LSTATUS status = RegGetValueW(
        HKEY_CURRENT_USER,
        L"Software\\Microsoft\\Windows\\DWM",
        L"AccentColor",
        RRF_RT_REG_DWORD,
        nullptr,
        &abgr,
        &size);
    if (status == ERROR_SUCCESS && (abgr & 0x00FFFFFFu) != 0) {
        const COLORREF raw = static_cast<COLORREF>(abgr & 0x00FFFFFFu);
        return NormalizeAccentColor(raw, dark_mode);
    }
    return dark_mode ? RGB(76, 194, 255) : RGB(0, 103, 192);
}

[[nodiscard]] inline FluentPalette BuildFluentPalette(
    bool dark_mode, bool high_contrast, COLORREF accent) noexcept {
    if (high_contrast) {
        return {
            GetSysColor(COLOR_WINDOW),
            GetSysColor(COLOR_BTNFACE),
            GetSysColor(COLOR_WINDOWTEXT),
            GetSysColor(COLOR_GRAYTEXT),
            GetSysColor(COLOR_GRAYTEXT),
            GetSysColor(COLOR_HIGHLIGHT),
            GetSysColor(COLOR_HIGHLIGHTTEXT),
            GetSysColor(COLOR_BTNFACE),
            GetSysColor(COLOR_WINDOW),
            GetSysColor(COLOR_HIGHLIGHT),
            GetSysColor(COLOR_WINDOWFRAME),
            GetSysColor(COLOR_WINDOWFRAME),
            GetSysColor(COLOR_HIGHLIGHT)};
    }
    if (dark_mode) {
        const COLORREF background = RGB(36, 36, 36);
        return {
            background,
            RGB(44, 44, 44),
            RGB(245, 245, 245),
            RGB(178, 178, 178),
            RGB(138, 138, 138),
            BlendColor(background, accent, 42),
            RGB(255, 255, 255),
            RGB(50, 50, 50),
            BlendColor(background, accent, 20),
            BlendColor(background, accent, 128),
            RGB(70, 70, 70),
            RGB(54, 54, 54),
            accent};
    }
    const COLORREF background = RGB(252, 252, 252);
    return {
        background,
        RGB(246, 246, 246),
        RGB(26, 26, 26),
        RGB(98, 98, 98),
        RGB(132, 132, 132),
        BlendColor(background, accent, 26),
        RGB(20, 20, 20),
        RGB(241, 241, 241),
        BlendColor(background, accent, 12),
        BlendColor(background, accent, 118),
        RGB(218, 218, 218),
        RGB(234, 234, 234),
        accent};
}

[[nodiscard]] inline BadgeColors ResolveBadgeColors(
    BadgeTone tone,
    const FluentPalette& palette,
    bool dark_mode,
    bool high_contrast,
    bool selected) noexcept {
    if (high_contrast) {
        if (selected) {
            return {palette.selected_background, palette.selected_text};
        }
        return {palette.chrome_background, palette.text};
    }
    if (dark_mode) {
        switch (tone) {
        case BadgeTone::Correction:
            return {RGB(72, 52, 24), RGB(255, 204, 120)};
        case BadgeTone::Prediction:
            return {RGB(24, 62, 62), RGB(116, 222, 214)};
        case BadgeTone::Learned:
            return {
                BlendColor(palette.background, palette.accent, selected ? 82 : 52),
                palette.accent};
        case BadgeTone::Neutral:
        default:
            return {selected ? RGB(64, 64, 64) : RGB(54, 54, 54), RGB(194, 194, 194)};
        }
    }
    switch (tone) {
    case BadgeTone::Correction:
        return {RGB(254, 242, 220), RGB(148, 78, 0)};
    case BadgeTone::Prediction:
        return {RGB(224, 245, 244), RGB(0, 108, 104)};
    case BadgeTone::Learned:
        return {
            BlendColor(palette.background, palette.accent, selected ? 52 : 28),
            palette.accent};
    case BadgeTone::Neutral:
    default:
        return {selected ? RGB(230, 234, 238) : RGB(238, 238, 238), RGB(92, 92, 92)};
    }
}

}  // namespace commonime::tsf
