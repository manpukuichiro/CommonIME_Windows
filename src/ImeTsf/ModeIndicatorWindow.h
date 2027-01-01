#pragma once

#include <Windows.h>

#include <algorithm>

namespace commonime::tsf {

[[nodiscard]] constexpr POINT CalculateModeIndicatorOrigin(
    POINT anchor,
    int window_size,
    RECT work_area,
    int offset) noexcept {
    const int min_x = static_cast<int>(work_area.left);
    const int max_x = (std::max)(min_x, static_cast<int>(work_area.right) - window_size);
    const int min_y = static_cast<int>(work_area.top);
    const int max_y = (std::max)(min_y, static_cast<int>(work_area.bottom) - window_size);
    const int x = (std::clamp)(static_cast<int>(anchor.x) + offset, min_x, max_x);
    const int y = (std::clamp)(static_cast<int>(anchor.y) + offset, min_y, max_y);
    return POINT{x, y};
}

[[nodiscard]] constexpr BYTE CalculateModeIndicatorFadeAlpha(
    BYTE start_alpha,
    ULONGLONG elapsed_ms,
    ULONGLONG duration_ms) noexcept {
    if (duration_ms == 0 || elapsed_ms >= duration_ms) {
        return 0;
    }
    const ULONGLONG remaining = duration_ms - elapsed_ms;
    const ULONGLONG scaled =
        (static_cast<ULONGLONG>(start_alpha) * remaining * remaining) /
        (duration_ms * duration_ms);
    return static_cast<BYTE>((std::min)(scaled, static_cast<ULONGLONG>(start_alpha)));
}

class ModeIndicatorWindow final {
public:
    ModeIndicatorWindow() = default;
    ~ModeIndicatorWindow();

    ModeIndicatorWindow(const ModeIndicatorWindow&) = delete;
    ModeIndicatorWindow& operator=(const ModeIndicatorWindow&) = delete;

    void Show(HWND owner, POINT anchor, bool japanese_input);
    void Hide();
    [[nodiscard]] bool IsVisible() const noexcept { return visible_; }

private:
    static LRESULT CALLBACK WindowProcedure(HWND window, UINT message, WPARAM wparam, LPARAM lparam);
    LRESULT HandleMessage(HWND window, UINT message, WPARAM wparam, LPARAM lparam);
    bool EnsureWindow(HWND owner);
    void Paint();
    void Position(POINT anchor);
    void RefreshVisualSettings();
    void RecreateFont();
    void ApplyWindowBorderAttribute();
    void StartFadeOut();
    void UpdateFadeOut();

    HWND window_ = nullptr;
    HWND owner_ = nullptr;
    HFONT font_ = nullptr;
    POINT anchor_{};
    UINT dpi_ = 96;
    ULONGLONG fade_start_tick_ = 0;
    COLORREF accent_color_ = RGB(0, 103, 192);
    BYTE start_alpha_ = 242;
    bool japanese_input_ = true;
    bool visible_ = false;
    bool dark_mode_ = false;
    bool high_contrast_ = false;
    bool visual_settings_initialized_ = false;
    bool dwm_border_supported_ = false;
};

}  // namespace commonime::tsf
