#include "ModeIndicatorWindow.h"

#include <dwmapi.h>

#include <algorithm>

#include "ImeTheme.h"
#include "Module.h"

namespace commonime::tsf {
namespace {

constexpr wchar_t kModeIndicatorWindowClass[] = L"CommonIME.ModeIndicatorWindow";
constexpr UINT_PTR kHoldTimer = 1;
constexpr UINT_PTR kFadeTimer = 2;
constexpr UINT kHoldMilliseconds = 550;
constexpr ULONGLONG kFadeDurationMilliseconds = 180;
constexpr UINT kFadeIntervalMilliseconds = 16;
constexpr int kLogicalWindowSize = 44;
constexpr int kLogicalAnchorOffset = 6;
constexpr int kLogicalFontSize = 22;
constexpr BYTE kStandardAlpha = 242;
constexpr DWORD kUseImmersiveDarkMode = 20;
constexpr DWORD kWindowCornerPreference = 33;
constexpr DWORD kWindowBorderColor = 34;
constexpr DWORD kRoundCorners = 2;

struct ModePalette final {
    COLORREF background;
    COLORREF border;
    COLORREF text;
    COLORREF accent_bar;
    bool show_accent_bar;
};

[[nodiscard]] int Scale(int value, UINT dpi) noexcept {
    return MulDiv(value, static_cast<int>(dpi), 96);
}

void FillSolid(HDC device_context, const RECT& rectangle, COLORREF color) {
    HBRUSH brush = CreateSolidBrush(color);
    if (brush != nullptr) {
        FillRect(device_context, &rectangle, brush);
        DeleteObject(brush);
    }
}

[[nodiscard]] bool AnimationsEnabled() noexcept {
    BOOL enabled = TRUE;
    if (!SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &enabled, 0)) {
        return true;
    }
    return enabled != FALSE;
}

[[nodiscard]] ModePalette Colors(
    bool japanese_input, bool dark_mode, bool high_contrast, COLORREF accent) noexcept {
    if (high_contrast) {
        return {
            GetSysColor(COLOR_WINDOW),
            GetSysColor(COLOR_WINDOWFRAME),
            GetSysColor(COLOR_WINDOWTEXT),
            GetSysColor(COLOR_HIGHLIGHT),
            japanese_input};
    }
    const FluentPalette fluent = BuildFluentPalette(dark_mode, false, accent);
    if (japanese_input) {
        return {
            BlendColor(fluent.background, fluent.accent, dark_mode ? 38 : 22),
            BlendColor(fluent.border, fluent.accent, dark_mode ? 130 : 120),
            fluent.accent,
            fluent.accent,
            true};
    }
    return {
        fluent.background,
        fluent.border,
        fluent.muted_text,
        fluent.border,
        false};
}

}  // namespace

ModeIndicatorWindow::~ModeIndicatorWindow() {
    if (window_ != nullptr) {
        KillTimer(window_, kHoldTimer);
        KillTimer(window_, kFadeTimer);
        DestroyWindow(window_);
        window_ = nullptr;
    }
    if (font_ != nullptr) {
        DeleteObject(font_);
        font_ = nullptr;
    }
}

void ModeIndicatorWindow::Show(HWND owner, POINT anchor, bool japanese_input) {
    if (!EnsureWindow(owner)) {
        return;
    }
    japanese_input_ = japanese_input;
    anchor_ = anchor;
    RefreshVisualSettings();
    ApplyWindowBorderAttribute();
    Position(anchor);
    start_alpha_ = high_contrast_ ? 255 : kStandardAlpha;
    SetLayeredWindowAttributes(window_, 0, start_alpha_, LWA_ALPHA);
    KillTimer(window_, kHoldTimer);
    KillTimer(window_, kFadeTimer);
    SetTimer(window_, kHoldTimer, kHoldMilliseconds, nullptr);
    visible_ = true;
    InvalidateRect(window_, nullptr, FALSE);
    ShowWindow(window_, SW_SHOWNOACTIVATE);
}

void ModeIndicatorWindow::Hide() {
    visible_ = false;
    if (window_ != nullptr) {
        KillTimer(window_, kHoldTimer);
        KillTimer(window_, kFadeTimer);
        ShowWindow(window_, SW_HIDE);
    }
}

LRESULT CALLBACK ModeIndicatorWindow::WindowProcedure(
    HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    ModeIndicatorWindow* indicator = reinterpret_cast<ModeIndicatorWindow*>(
        GetWindowLongPtrW(window, GWLP_USERDATA));
    if (message == WM_NCCREATE) {
        const auto* create = reinterpret_cast<const CREATESTRUCTW*>(lparam);
        indicator = static_cast<ModeIndicatorWindow*>(create->lpCreateParams);
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(indicator));
    }
    return indicator != nullptr
               ? indicator->HandleMessage(window, message, wparam, lparam)
               : DefWindowProcW(window, message, wparam, lparam);
}

LRESULT ModeIndicatorWindow::HandleMessage(
    HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    switch (message) {
    case WM_PAINT:
        Paint();
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_TIMER:
        if (wparam == kHoldTimer) {
            StartFadeOut();
            return 0;
        }
        if (wparam == kFadeTimer) {
            UpdateFadeOut();
            return 0;
        }
        break;
    case WM_SETTINGCHANGE:
    case WM_THEMECHANGED:
        visual_settings_initialized_ = false;
        RefreshVisualSettings();
        ApplyWindowBorderAttribute();
        if (visible_) {
            Position(anchor_);
            InvalidateRect(window_, nullptr, FALSE);
        }
        return 0;
    case WM_DPICHANGED:
        dpi_ = HIWORD(wparam);
        RecreateFont();
        UNREFERENCED_PARAMETER(lparam);
        if (visible_) {
            Position(anchor_);
            InvalidateRect(window_, nullptr, FALSE);
        }
        return 0;
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;
    case WM_NCHITTEST:
        return HTTRANSPARENT;
    case WM_DESTROY:
        visible_ = false;
        if (window_ == window) {
            window_ = nullptr;
        }
        return 0;
    default:
        break;
    }
    return DefWindowProcW(window, message, wparam, lparam);
}

bool ModeIndicatorWindow::EnsureWindow(HWND owner) {
    if (window_ != nullptr) {
        if (owner_ != owner) {
            owner_ = owner;
            SetWindowLongPtrW(window_, GWLP_HWNDPARENT, reinterpret_cast<LONG_PTR>(owner_));
        }
        return true;
    }

    WNDCLASSEXW window_class{};
    window_class.cbSize = sizeof(window_class);
    window_class.lpfnWndProc = WindowProcedure;
    window_class.hInstance = g_module_instance;
    window_class.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    window_class.lpszClassName = kModeIndicatorWindowClass;
    if (RegisterClassExW(&window_class) == 0 && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        return false;
    }

    owner_ = owner;
    const int initial_size = Scale(kLogicalWindowSize, dpi_);
    window_ = CreateWindowExW(
        WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE | WS_EX_LAYERED | WS_EX_TRANSPARENT,
        kModeIndicatorWindowClass,
        L"CommonIME input mode",
        WS_POPUP,
        0,
        0,
        initial_size,
        initial_size,
        owner_,
        nullptr,
        g_module_instance,
        this);
    return window_ != nullptr;
}

void ModeIndicatorWindow::Paint() {
    PAINTSTRUCT paint{};
    HDC paint_dc = BeginPaint(window_, &paint);
    if (paint_dc == nullptr) {
        return;
    }

    RECT client{};
    GetClientRect(window_, &client);

    HDC device_context = paint_dc;
    HDC buffer_dc = nullptr;
    HBITMAP buffer_bitmap = nullptr;
    HGDIOBJ old_buffer_bitmap = nullptr;
    if (client.right > 0 && client.bottom > 0) {
        buffer_dc = CreateCompatibleDC(paint_dc);
        if (buffer_dc != nullptr) {
            buffer_bitmap = CreateCompatibleBitmap(paint_dc, client.right, client.bottom);
            if (buffer_bitmap != nullptr) {
                old_buffer_bitmap = SelectObject(buffer_dc, buffer_bitmap);
                device_context = buffer_dc;
            } else {
                DeleteDC(buffer_dc);
                buffer_dc = nullptr;
            }
        }
    }

    const ModePalette palette = Colors(japanese_input_, dark_mode_, high_contrast_, accent_color_);
    FillSolid(device_context, client, palette.background);

    if (palette.show_accent_bar) {
        const int bar_height = (std::max)(2, Scale(3, dpi_));
        const int inset = Scale(10, dpi_);
        RECT bar{
            client.left + inset,
            client.bottom - bar_height - Scale(3, dpi_),
            client.right - inset,
            client.bottom - Scale(3, dpi_)};
        if (bar.right > bar.left) {
            FillSolid(device_context, bar, palette.accent_bar);
        }
    }

    SetBkMode(device_context, TRANSPARENT);
    SetTextColor(device_context, palette.text);
    const HGDIOBJ old_font = SelectObject(
        device_context,
        font_ != nullptr ? static_cast<HGDIOBJ>(font_)
                         : GetStockObject(DEFAULT_GUI_FONT));

    RECT glyph_rect = client;
    if (palette.show_accent_bar) {
        glyph_rect.bottom -= Scale(2, dpi_);
    }
    const wchar_t label[] = {japanese_input_ ? L'あ' : L'A', L'\0'};
    DrawTextW(
        device_context,
        label,
        1,
        &glyph_rect,
        DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    SelectObject(device_context, old_font);

    if (!dwm_border_supported_ || high_contrast_) {
        HPEN border_pen = CreatePen(PS_SOLID, (std::max)(1, Scale(1, dpi_)), palette.border);
        if (border_pen != nullptr) {
            const HGDIOBJ old_pen = SelectObject(device_context, border_pen);
            const HGDIOBJ old_brush = SelectObject(device_context, GetStockObject(NULL_BRUSH));
            Rectangle(device_context, 0, 0, client.right, client.bottom);
            SelectObject(device_context, old_brush);
            SelectObject(device_context, old_pen);
            DeleteObject(border_pen);
        }
    }

    if (buffer_dc != nullptr) {
        BitBlt(paint_dc, 0, 0, client.right, client.bottom, buffer_dc, 0, 0, SRCCOPY);
        SelectObject(buffer_dc, old_buffer_bitmap);
        DeleteObject(buffer_bitmap);
        DeleteDC(buffer_dc);
    }
    EndPaint(window_, &paint);
}

void ModeIndicatorWindow::Position(POINT anchor) {
    const int window_size = Scale(kLogicalWindowSize, dpi_);
    const int offset = Scale(kLogicalAnchorOffset, dpi_);
    HMONITOR monitor = MonitorFromPoint(anchor, MONITOR_DEFAULTTONEAREST);
    MONITORINFO monitor_info{};
    monitor_info.cbSize = sizeof(monitor_info);
    GetMonitorInfoW(monitor, &monitor_info);
    const POINT origin = CalculateModeIndicatorOrigin(
        anchor, window_size, monitor_info.rcWork, offset);
    SetWindowPos(
        window_,
        HWND_TOPMOST,
        origin.x,
        origin.y,
        window_size,
        window_size,
        SWP_NOACTIVATE | SWP_SHOWWINDOW);
}

void ModeIndicatorWindow::RefreshVisualSettings() {
    const UINT new_dpi = owner_ != nullptr ? GetDpiForWindow(owner_) : GetDpiForWindow(window_);
    if (new_dpi != 0 && new_dpi != dpi_) {
        dpi_ = new_dpi;
        RecreateFont();
    } else if (font_ == nullptr) {
        RecreateFont();
    }
    if (!visual_settings_initialized_) {
        high_contrast_ = HighContrastEnabled();
        dark_mode_ = !high_contrast_ && AppsUseDarkMode();
        accent_color_ = ReadSystemAccentColor(dark_mode_);
        const BOOL use_dark = dark_mode_ ? TRUE : FALSE;
        DwmSetWindowAttribute(window_, kUseImmersiveDarkMode, &use_dark, sizeof(use_dark));
        DwmSetWindowAttribute(
            window_, kWindowCornerPreference, &kRoundCorners, sizeof(kRoundCorners));
        visual_settings_initialized_ = true;
    }
}

void ModeIndicatorWindow::RecreateFont() {
    if (font_ != nullptr) {
        DeleteObject(font_);
        font_ = nullptr;
    }
    font_ = CreateFontW(
        -Scale(kLogicalFontSize, dpi_),
        0,
        0,
        0,
        FW_SEMIBOLD,
        FALSE,
        FALSE,
        FALSE,
        DEFAULT_CHARSET,
        OUT_DEFAULT_PRECIS,
        CLIP_DEFAULT_PRECIS,
        CLEARTYPE_QUALITY,
        DEFAULT_PITCH | FF_DONTCARE,
        L"Yu Gothic UI");
}

void ModeIndicatorWindow::ApplyWindowBorderAttribute() {
    if (window_ == nullptr) {
        return;
    }
    const ModePalette palette = Colors(japanese_input_, dark_mode_, high_contrast_, accent_color_);
    const COLORREF border_color = palette.border;
    dwm_border_supported_ = SUCCEEDED(
        DwmSetWindowAttribute(window_, kWindowBorderColor, &border_color, sizeof(border_color)));
}

void ModeIndicatorWindow::StartFadeOut() {
    if (window_ == nullptr) {
        visible_ = false;
        return;
    }
    KillTimer(window_, kHoldTimer);
    if (high_contrast_ || !AnimationsEnabled()) {
        Hide();
        return;
    }
    fade_start_tick_ = GetTickCount64();
    if (SetTimer(window_, kFadeTimer, kFadeIntervalMilliseconds, nullptr) == 0) {
        Hide();
    }
}

void ModeIndicatorWindow::UpdateFadeOut() {
    if (window_ == nullptr || !visible_) {
        Hide();
        return;
    }
    const ULONGLONG elapsed = GetTickCount64() - fade_start_tick_;
    const BYTE alpha = CalculateModeIndicatorFadeAlpha(
        start_alpha_, elapsed, kFadeDurationMilliseconds);
    if (alpha == 0) {
        Hide();
        return;
    }
    SetLayeredWindowAttributes(window_, 0, alpha, LWA_ALPHA);
}

}  // namespace commonime::tsf
