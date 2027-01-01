#include <Windows.h>
#include <commctrl.h>
#include <commdlg.h>
#include <d2d1.h>
#include <dwmapi.h>
#include <dwrite.h>
#include <uxtheme.h>
#include <wrl/client.h>

#pragma comment(linker, "/manifestdependency:\"type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <string>
#include <vector>

#include "../ConversionCore/CandidateLearning.h"
#include "../ConversionCore/UserSettings.h"
#include "ImeTheme.h"
#include "UserDictionaryDialog.h"
#include "resource.h"

namespace {

using Microsoft::WRL::ComPtr;
using commonime::tsf::BadgeColors;
using commonime::tsf::BadgeTone;
using commonime::tsf::BlendColor;
using commonime::tsf::BuildFluentPalette;
using commonime::tsf::FluentPalette;
using commonime::tsf::HighContrastEnabled;
using commonime::tsf::AppsUseDarkMode;
using commonime::tsf::ReadSystemAccentColor;
using commonime::tsf::ResolveBadgeColors;

constexpr wchar_t kSettingsWindowClass[] = L"CommonIME.SettingsWindow";
constexpr wchar_t kPreviewWindowClass[] = L"CommonIME.SettingsPreview";
constexpr DWORD kUseImmersiveDarkMode = 20;
constexpr DWORD kWindowCornerPreference = 33;
constexpr DWORD kRoundCorners = 2;

constexpr int kClientLogicalWidth = 760;
constexpr int kClientLogicalHeight = 672;

[[nodiscard]] int Scale(int value, UINT dpi) noexcept {
    return MulDiv(value, static_cast<int>(dpi), 96);
}

[[nodiscard]] float ScaleF(float value, UINT dpi) noexcept {
    return value * static_cast<float>(dpi) / 96.0f;
}

[[nodiscard]] D2D1_COLOR_F ToD2DColor(COLORREF color, float alpha = 1.0f) noexcept {
    return D2D1::ColorF(
        static_cast<float>(GetRValue(color)) / 255.0f,
        static_cast<float>(GetGValue(color)) / 255.0f,
        static_cast<float>(GetBValue(color)) / 255.0f,
        alpha);
}

[[nodiscard]] D2D1_RECT_F ToRectF(const RECT& rect) noexcept {
    return D2D1::RectF(
        static_cast<float>(rect.left),
        static_cast<float>(rect.top),
        static_cast<float>(rect.right),
        static_cast<float>(rect.bottom));
}

void ConfigureSingleLine(
    IDWriteFactory* dw,
    IDWriteTextFormat* format,
    DWRITE_TEXT_ALIGNMENT alignment) {
    if (format == nullptr) return;
    format->SetTextAlignment(alignment);
    format->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    format->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    if (dw != nullptr) {
        ComPtr<IDWriteInlineObject> ellipsis;
        if (SUCCEEDED(dw->CreateEllipsisTrimmingSign(format, &ellipsis))) {
            DWRITE_TRIMMING trimming{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
            format->SetTrimming(&trimming, ellipsis.Get());
        }
    }
}

[[nodiscard]] float MeasureWidth(
    IDWriteFactory* dw, IDWriteTextFormat* format, const std::wstring& text) {
    if (dw == nullptr || format == nullptr || text.empty()) return 0.0f;
    ComPtr<IDWriteTextLayout> layout;
    if (FAILED(dw->CreateTextLayout(
            text.c_str(), static_cast<UINT32>(text.size()), format, 2048.0f, 128.0f, &layout)) ||
        layout == nullptr) {
        return 0.0f;
    }
    DWRITE_TEXT_METRICS metrics{};
    return SUCCEEDED(layout->GetMetrics(&metrics)) ? metrics.widthIncludingTrailingWhitespace : 0.0f;
}

struct SettingsPalette final {
    COLORREF canvas;
    COLORREF card;
    COLORREF card_border;
    COLORREF divider;
    COLORREF text;
    COLORREF muted;
    COLORREF button_bg;
    COLORREF button_hover;
    COLORREF button_pressed;
    COLORREF button_border;
    COLORREF danger_text;
    COLORREF danger_hover;
    COLORREF accent;
    COLORREF accent_hover;
    COLORREF accent_pressed;
    COLORREF accent_text;
    COLORREF switch_off_border;
    COLORREF switch_off_thumb;
    COLORREF row_hover;
};

[[nodiscard]] SettingsPalette BuildSettingsPalette(
    bool dark_mode, bool high_contrast, COLORREF accent) noexcept {
    if (high_contrast) {
        return {
            GetSysColor(COLOR_WINDOW),
            GetSysColor(COLOR_WINDOW),
            GetSysColor(COLOR_WINDOWFRAME),
            GetSysColor(COLOR_WINDOWFRAME),
            GetSysColor(COLOR_WINDOWTEXT),
            GetSysColor(COLOR_GRAYTEXT),
            GetSysColor(COLOR_BTNFACE),
            GetSysColor(COLOR_HIGHLIGHT),
            GetSysColor(COLOR_HIGHLIGHT),
            GetSysColor(COLOR_WINDOWFRAME),
            GetSysColor(COLOR_WINDOWTEXT),
            GetSysColor(COLOR_HIGHLIGHT),
            GetSysColor(COLOR_HIGHLIGHT),
            GetSysColor(COLOR_HIGHLIGHT),
            GetSysColor(COLOR_HIGHLIGHT),
            GetSysColor(COLOR_HIGHLIGHTTEXT),
            GetSysColor(COLOR_WINDOWTEXT),
            GetSysColor(COLOR_WINDOWTEXT),
            GetSysColor(COLOR_BTNFACE)};
    }
    if (dark_mode) {
        return {
            RGB(32, 32, 32),
            RGB(43, 43, 43),
            RGB(62, 62, 62),
            RGB(56, 56, 56),
            RGB(245, 245, 245),
            RGB(176, 176, 176),
            RGB(54, 54, 54),
            RGB(64, 64, 64),
            RGB(48, 48, 48),
            RGB(76, 76, 76),
            RGB(255, 146, 146),
            RGB(82, 42, 44),
            accent,
            BlendColor(accent, RGB(255, 255, 255), 26),
            BlendColor(accent, RGB(0, 0, 0), 34),
            RGB(16, 16, 16),
            RGB(154, 154, 154),
            RGB(205, 205, 205),
            RGB(52, 52, 52)};
    }
    return {
        RGB(243, 243, 243),
        RGB(255, 255, 255),
        RGB(224, 224, 224),
        RGB(236, 236, 236),
        RGB(26, 26, 26),
        RGB(96, 96, 96),
        RGB(251, 251, 251),
        RGB(244, 244, 244),
        RGB(236, 236, 236),
        RGB(208, 208, 208),
        RGB(184, 34, 34),
        RGB(253, 236, 236),
        accent,
        BlendColor(accent, RGB(255, 255, 255), 26),
        BlendColor(accent, RGB(0, 0, 0), 28),
        RGB(255, 255, 255),
        RGB(130, 130, 130),
        RGB(92, 92, 92),
        RGB(246, 246, 246)};
}

enum class ButtonKind {
    Secondary,
    Primary,
    Danger,
};

struct ToggleControlState final {
    std::wstring title;
    std::wstring description;
    bool hovered = false;
    bool pressed = false;
    bool tracking = false;
};

struct ButtonControlState final {
    std::wstring label;
    ButtonKind kind = ButtonKind::Secondary;
    bool on_card = true;
    bool hovered = false;
    bool pressed = false;
    bool tracking = false;
};

struct AppState final {
    HWND window = nullptr;
    HWND preview_hwnd = nullptr;
    HWND status_hwnd = nullptr;
    UINT dpi = 96;
    bool dark_mode = false;
    bool high_contrast = false;
    bool initializing = false;
    COLORREF accent_color = RGB(0, 103, 192);
    commonime::UserSettings current = commonime::UserSettings::Load();
    commonime::CandidateLearning learning;
    std::wstring status_text;
    bool status_is_error = false;

    HFONT ui_font = nullptr;
    HBRUSH combo_bg_brush = nullptr;
    HBRUSH canvas_brush = nullptr;

    ComPtr<ID2D1Factory> d2d_factory;
    ComPtr<IDWriteFactory> dwrite_factory;
    ComPtr<ID2D1DCRenderTarget> dc_target;
    ComPtr<ID2D1SolidColorBrush> brush;

    ComPtr<IDWriteTextFormat> title_format;
    ComPtr<IDWriteTextFormat> section_format;
    ComPtr<IDWriteTextFormat> body_format;
    ComPtr<IDWriteTextFormat> body_semibold_format;
    ComPtr<IDWriteTextFormat> desc_format;
    ComPtr<IDWriteTextFormat> button_format;
    ComPtr<IDWriteTextFormat> status_format;
    ComPtr<IDWriteTextFormat> preview_item_format;
    ComPtr<IDWriteTextFormat> preview_item_selected_format;
    ComPtr<IDWriteTextFormat> preview_number_format;
    ComPtr<IDWriteTextFormat> preview_badge_format;
    ComPtr<IDWriteTextFormat> preview_annotation_format;

    ToggleControlState toggle_live_conversion{
        L"ライブ変換を使う",
        L"区切りや入力の合間に自動でかな漢字変換します"};
    ToggleControlState toggle_incremental{
        L"入力中に候補を表示",
        L"ひらがな入力ごとに候補をリアルタイム更新します"};
    ToggleControlState toggle_prediction{
        L"予測候補を表示",
        L"前方一致予測と Tab の続き予測を有効にします"};
    ToggleControlState toggle_next_word{
        L"確定後に次の語を予測",
        L"確定直後に続きやすい語を表示し、1〜4キーで入力します"};
    ToggleControlState toggle_correction{
        L"入力ミスの補正候補を表示",
        L"かな・ローマ字の打ち間違いから候補を補います"};
    ToggleControlState toggle_learn{
        L"選んだ候補を新しく学習する",
        L"オフにしても、これまでの学習は引き続き使います"};

    ButtonControlState btn_user_dict{L"ユーザー辞書…", ButtonKind::Secondary, true};
    ButtonControlState btn_backup{L"バックアップ…", ButtonKind::Secondary, true};
    ButtonControlState btn_restore{L"復元…", ButtonKind::Secondary, true};
    ButtonControlState btn_clear{L"すべて消去…", ButtonKind::Danger, true};
    ButtonControlState btn_defaults{L"設定を初期値に戻す", ButtonKind::Secondary, false};
    ButtonControlState btn_licenses{L"OSS ライセンス…", ButtonKind::Secondary, false};
    ButtonControlState btn_privacy{L"プライバシーポリシー…", ButtonKind::Secondary, false};
    ButtonControlState btn_close{L"閉じる", ButtonKind::Primary, false};

    ~AppState() {
        if (ui_font != nullptr) DeleteObject(ui_font);
        if (combo_bg_brush != nullptr) DeleteObject(combo_bg_brush);
        if (canvas_brush != nullptr) DeleteObject(canvas_brush);
    }

    bool EnsureDirect2D() {
        if (d2d_factory == nullptr) {
            if (FAILED(D2D1CreateFactory(
                    D2D1_FACTORY_TYPE_SINGLE_THREADED, IID_PPV_ARGS(&d2d_factory)))) {
                return false;
            }
        }
        if (dwrite_factory == nullptr) {
            if (FAILED(DWriteCreateFactory(
                    DWRITE_FACTORY_TYPE_SHARED,
                    __uuidof(IDWriteFactory),
                    reinterpret_cast<IUnknown**>(dwrite_factory.GetAddressOf())))) {
                return false;
            }
        }
        if (dc_target == nullptr) {
            const D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
                D2D1_RENDER_TARGET_TYPE_DEFAULT,
                D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
                96.0f,
                96.0f,
                D2D1_RENDER_TARGET_USAGE_NONE,
                D2D1_FEATURE_LEVEL_DEFAULT);
            if (FAILED(d2d_factory->CreateDCRenderTarget(&props, &dc_target))) {
                return false;
            }
            dc_target->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_CLEARTYPE);
            brush.Reset();
        }
        if (brush == nullptr) {
            if (FAILED(dc_target->CreateSolidColorBrush(D2D1::ColorF(0.0f, 0.0f, 0.0f), &brush))) {
                return false;
            }
        }
        if (body_format == nullptr) {
            RecreateFormats();
        }
        return body_format != nullptr;
    }

    void RecreatePreviewFormats() {
        preview_item_format.Reset();
        preview_item_selected_format.Reset();
        preview_number_format.Reset();
        preview_badge_format.Reset();
        preview_annotation_format.Reset();
        if (dwrite_factory == nullptr) return;

        const float item_size = ScaleF(static_cast<float>(current.font_size), dpi);
        const float num_size = ScaleF(static_cast<float>((std::max)(11, current.font_size - 2)), dpi);
        const float ann_size = ScaleF(static_cast<float>((std::max)(11, current.font_size - 3)), dpi);
        const float badge_size = ScaleF(11.0f, dpi);

        (void)dwrite_factory->CreateTextFormat(
            L"Yu Gothic UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL, item_size, L"ja-JP", &preview_item_format);
        ConfigureSingleLine(dwrite_factory.Get(), preview_item_format.Get(), DWRITE_TEXT_ALIGNMENT_LEADING);

        (void)dwrite_factory->CreateTextFormat(
            L"Yu Gothic UI", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_FONT_STYLE_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL, item_size, L"ja-JP", &preview_item_selected_format);
        ConfigureSingleLine(dwrite_factory.Get(), preview_item_selected_format.Get(), DWRITE_TEXT_ALIGNMENT_LEADING);

        (void)dwrite_factory->CreateTextFormat(
            L"Yu Gothic UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL, num_size, L"ja-JP", &preview_number_format);
        ConfigureSingleLine(dwrite_factory.Get(), preview_number_format.Get(), DWRITE_TEXT_ALIGNMENT_CENTER);

        (void)dwrite_factory->CreateTextFormat(
            L"Yu Gothic UI", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_FONT_STYLE_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL, badge_size, L"ja-JP", &preview_badge_format);
        ConfigureSingleLine(dwrite_factory.Get(), preview_badge_format.Get(), DWRITE_TEXT_ALIGNMENT_CENTER);

        (void)dwrite_factory->CreateTextFormat(
            L"Yu Gothic UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL, ann_size, L"ja-JP", &preview_annotation_format);
        ConfigureSingleLine(dwrite_factory.Get(), preview_annotation_format.Get(), DWRITE_TEXT_ALIGNMENT_LEADING);
    }

    void RecreateFormats() {
        if (ui_font != nullptr) DeleteObject(ui_font);
        ui_font = CreateFontW(
            -Scale(13, dpi), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
            OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
            DEFAULT_PITCH | FF_DONTCARE, L"Yu Gothic UI");

        title_format.Reset();
        section_format.Reset();
        body_format.Reset();
        body_semibold_format.Reset();
        desc_format.Reset();
        button_format.Reset();
        status_format.Reset();

        if (dwrite_factory == nullptr) return;
        (void)dwrite_factory->CreateTextFormat(
            L"Yu Gothic UI", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_FONT_STYLE_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL, ScaleF(19.0f, dpi), L"ja-JP", &title_format);
        ConfigureSingleLine(dwrite_factory.Get(), title_format.Get(), DWRITE_TEXT_ALIGNMENT_LEADING);

        (void)dwrite_factory->CreateTextFormat(
            L"Yu Gothic UI", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_FONT_STYLE_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL, ScaleF(13.0f, dpi), L"ja-JP", &section_format);
        ConfigureSingleLine(dwrite_factory.Get(), section_format.Get(), DWRITE_TEXT_ALIGNMENT_LEADING);

        (void)dwrite_factory->CreateTextFormat(
            L"Yu Gothic UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL, ScaleF(13.5f, dpi), L"ja-JP", &body_format);
        ConfigureSingleLine(dwrite_factory.Get(), body_format.Get(), DWRITE_TEXT_ALIGNMENT_LEADING);

        (void)dwrite_factory->CreateTextFormat(
            L"Yu Gothic UI", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_FONT_STYLE_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL, ScaleF(13.0f, dpi), L"ja-JP", &body_semibold_format);
        ConfigureSingleLine(dwrite_factory.Get(), body_semibold_format.Get(), DWRITE_TEXT_ALIGNMENT_LEADING);

        (void)dwrite_factory->CreateTextFormat(
            L"Yu Gothic UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL, ScaleF(11.5f, dpi), L"ja-JP", &desc_format);
        ConfigureSingleLine(dwrite_factory.Get(), desc_format.Get(), DWRITE_TEXT_ALIGNMENT_LEADING);

        (void)dwrite_factory->CreateTextFormat(
            L"Yu Gothic UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL, ScaleF(12.5f, dpi), L"ja-JP", &button_format);
        ConfigureSingleLine(dwrite_factory.Get(), button_format.Get(), DWRITE_TEXT_ALIGNMENT_CENTER);

        (void)dwrite_factory->CreateTextFormat(
            L"Yu Gothic UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL, ScaleF(12.0f, dpi), L"ja-JP", &status_format);
        ConfigureSingleLine(dwrite_factory.Get(), status_format.Get(), DWRITE_TEXT_ALIGNMENT_LEADING);

        RecreatePreviewFormats();
    }

    void RefreshTheme() {
        high_contrast = HighContrastEnabled();
        dark_mode = !high_contrast && AppsUseDarkMode();
        accent_color = ReadSystemAccentColor(dark_mode);
        const SettingsPalette pal = BuildSettingsPalette(dark_mode, high_contrast, accent_color);

        if (combo_bg_brush != nullptr) DeleteObject(combo_bg_brush);
        combo_bg_brush = CreateSolidBrush(pal.button_bg);
        if (canvas_brush != nullptr) DeleteObject(canvas_brush);
        canvas_brush = CreateSolidBrush(pal.canvas);

        if (window != nullptr) {
            const BOOL use_dark = dark_mode ? TRUE : FALSE;
            DwmSetWindowAttribute(window, kUseImmersiveDarkMode, &use_dark, sizeof(use_dark));
            DwmSetWindowAttribute(window, kWindowCornerPreference, &kRoundCorners, sizeof(kRoundCorners));
            for (int id : {IDC_LIVE_HINT_DELAY, IDC_PUNCTUATION, IDC_KATAKANA, IDC_FONT_SIZE, IDC_UI_LANGUAGE}) {
                HWND combo = GetDlgItem(window, id);
                if (combo != nullptr) {
                    SetWindowTheme(
                        combo,
                        high_contrast ? L"" : (dark_mode ? L"DarkMode_CFD" : L"CFD"),
                        nullptr);
                }
            }
        }
    }
};

template <typename DrawFn>
void PaintBufferedD2D(HWND hwnd, AppState& state, DrawFn&& draw) {
    PAINTSTRUCT paint{};
    HDC paint_dc = BeginPaint(hwnd, &paint);
    if (paint_dc == nullptr) return;

    RECT client{};
    GetClientRect(hwnd, &client);
    if (client.right <= 0 || client.bottom <= 0) {
        EndPaint(hwnd, &paint);
        return;
    }

    HDC buffer_dc = CreateCompatibleDC(paint_dc);
    HBITMAP bitmap = nullptr;
    HGDIOBJ old_bitmap = nullptr;
    if (buffer_dc != nullptr) {
        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        info.bmiHeader.biWidth = client.right;
        info.bmiHeader.biHeight = -client.bottom;
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        info.bmiHeader.biCompression = BI_RGB;
        void* bits = nullptr;
        bitmap = CreateDIBSection(buffer_dc, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (bitmap != nullptr) {
            old_bitmap = SelectObject(buffer_dc, bitmap);
        } else {
            DeleteDC(buffer_dc);
            buffer_dc = nullptr;
        }
    }

    bool painted = false;
    if (buffer_dc != nullptr && state.EnsureDirect2D()) {
        if (SUCCEEDED(state.dc_target->BindDC(buffer_dc, &client))) {
            state.dc_target->BeginDraw();
            draw(state.dc_target.Get(), state.brush.Get(), client);
            const HRESULT end_result = state.dc_target->EndDraw();
            if (end_result == D2DERR_RECREATE_TARGET) {
                state.dc_target.Reset();
                state.brush.Reset();
            } else if (SUCCEEDED(end_result)) {
                painted = true;
            }
        }
    }

    if (!painted) {
        const SettingsPalette pal = BuildSettingsPalette(
            state.dark_mode, state.high_contrast, state.accent_color);
        HBRUSH fallback = CreateSolidBrush(pal.canvas);
        FillRect(buffer_dc != nullptr ? buffer_dc : paint_dc, &client, fallback);
        DeleteObject(fallback);
    }

    if (buffer_dc != nullptr) {
        BitBlt(paint_dc, 0, 0, client.right, client.bottom, buffer_dc, 0, 0, SRCCOPY);
        SelectObject(buffer_dc, old_bitmap);
        DeleteObject(bitmap);
        DeleteDC(buffer_dc);
    }
    EndPaint(hwnd, &paint);
}

int ComboSelection(HWND window, int id) {
    const LRESULT sel = SendDlgItemMessageW(window, id, CB_GETCURSEL, 0, 0);
    return sel == CB_ERR ? 0 : static_cast<int>(sel);
}

commonime::UserSettings ReadSettingsFromControls(HWND window) {
    const int katakana_idx = (std::clamp)(ComboSelection(window, IDC_KATAKANA), 0, 2);
    const int font_idx = (std::clamp)(ComboSelection(window, IDC_FONT_SIZE), 0, 2);
    const int punct_idx = (std::clamp)(ComboSelection(window, IDC_PUNCTUATION), 0, 3);
    const int hint_idx = (std::clamp)(ComboSelection(window, IDC_LIVE_HINT_DELAY), 0, 4);
    const int lang_idx = (std::clamp)(ComboSelection(window, IDC_UI_LANGUAGE), 0, 2);
    return {
        IsDlgButtonChecked(window, IDC_INCREMENTAL) == BST_CHECKED,
        IsDlgButtonChecked(window, IDC_PREDICTION) == BST_CHECKED,
        IsDlgButtonChecked(window, IDC_CORRECTION) == BST_CHECKED,
        std::array{2, 3, 0}.at(static_cast<std::size_t>(katakana_idx)),
        std::array{13, 15, 19}.at(static_cast<std::size_t>(font_idx)),
        punct_idx,
        IsDlgButtonChecked(window, IDC_LEARN) == BST_CHECKED,
        IsDlgButtonChecked(window, IDC_LIVE_CONVERSION) == BST_CHECKED,
        std::array{0, 400, 600, 800, 1000}.at(static_cast<std::size_t>(hint_idx)),
        IsDlgButtonChecked(window, IDC_NEXT_WORD) == BST_CHECKED,
        lang_idx};
}

void RepopulateCombo(HWND window, int id, std::initializer_list<const wchar_t*> items, int selection) {
    HWND combo = GetDlgItem(window, id);
    if (combo == nullptr) return;
    SendMessageW(combo, CB_RESETCONTENT, 0, 0);
    for (const wchar_t* item : items) {
        SendMessageW(combo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(item));
    }
    SendMessageW(combo, CB_SETCURSEL, (std::max)(0, selection), 0);
}

void ApplyUiLanguage(AppState& state) {
    const bool en = state.current.UseEnglishUi();
    if (en) {
        state.toggle_live_conversion.title = L"Enable live conversion";
        state.toggle_live_conversion.description = L"Convert kana to kanji automatically as you type";
        state.toggle_incremental.title = L"Show candidates while typing";
        state.toggle_incremental.description = L"Update candidates in real time for each kana";
        state.toggle_prediction.title = L"Show predictions";
        state.toggle_prediction.description = L"Enable prefix predictions and Tab continuation";
        state.toggle_next_word.title = L"Predict next word after commit";
        state.toggle_next_word.description = L"Show likely next words after committing (keys 1-4)";
        state.toggle_correction.title = L"Show typo corrections";
        state.toggle_correction.description = L"Suggest corrections for kana and romaji typos";
        state.toggle_learn.title = L"Learn selected candidates";
        state.toggle_learn.description = L"Existing learned data is kept even when turned off";

        state.btn_user_dict.label = L"User Dict…";
        state.btn_backup.label = L"Backup…";
        state.btn_restore.label = L"Restore…";
        state.btn_clear.label = L"Clear All…";
        state.btn_defaults.label = L"Reset Defaults";
        state.btn_licenses.label = L"OSS Licenses…";
        state.btn_privacy.label = L"Privacy Policy…";
        state.btn_close.label = L"Close";
    } else {
        state.toggle_live_conversion.title = L"ライブ変換を使う";
        state.toggle_live_conversion.description = L"区切りや入力の合間に自動でかな漢字変換します";
        state.toggle_incremental.title = L"入力中に候補を表示";
        state.toggle_incremental.description = L"ひらがな入力ごとに候補をリアルタイム更新します";
        state.toggle_prediction.title = L"予測候補を表示";
        state.toggle_prediction.description = L"前方一致予測と Tab の続き予測を有効にします";
        state.toggle_next_word.title = L"確定後に次の語を予測";
        state.toggle_next_word.description = L"確定直後に続きやすい語を表示し、1〜4キーで入力します";
        state.toggle_correction.title = L"入力ミスの補正候補を表示";
        state.toggle_correction.description = L"かな・ローマ字の打ち間違いから候補を補います";
        state.toggle_learn.title = L"選んだ候補を新しく学習する";
        state.toggle_learn.description = L"オフにしても、これまでの学習は引き続き使います";

        state.btn_user_dict.label = L"ユーザー辞書…";
        state.btn_backup.label = L"バックアップ…";
        state.btn_restore.label = L"復元…";
        state.btn_clear.label = L"すべて消去…";
        state.btn_defaults.label = L"設定を初期値に戻す";
        state.btn_licenses.label = L"OSS ライセンス…";
        state.btn_privacy.label = L"プライバシーポリシー…";
        state.btn_close.label = L"閉じる";
    }

    if (state.window == nullptr) return;
    SetWindowTextW(state.window, en ? L"CommonIME Settings" : L"日本語共通ライブ入力 の設定");

    const auto sync_text = [window = state.window](int id, const std::wstring& text) {
        if (HWND ctrl = GetDlgItem(window, id); ctrl != nullptr) {
            SetWindowTextW(ctrl, text.c_str());
            InvalidateRect(ctrl, nullptr, FALSE);
        }
    };
    sync_text(IDC_LIVE_CONVERSION, state.toggle_live_conversion.title);
    sync_text(IDC_INCREMENTAL, state.toggle_incremental.title);
    sync_text(IDC_PREDICTION, state.toggle_prediction.title);
    sync_text(IDC_NEXT_WORD, state.toggle_next_word.title);
    sync_text(IDC_CORRECTION, state.toggle_correction.title);
    sync_text(IDC_LEARN, state.toggle_learn.title);
    sync_text(IDC_USER_DICTIONARY, state.btn_user_dict.label);
    sync_text(IDC_BACKUP, state.btn_backup.label);
    sync_text(IDC_RESTORE, state.btn_restore.label);
    sync_text(IDC_CLEAR, state.btn_clear.label);
    sync_text(IDC_DEFAULTS, state.btn_defaults.label);
    sync_text(IDC_LICENSES, state.btn_licenses.label);
    sync_text(IDC_PRIVACY, state.btn_privacy.label);
    sync_text(IDCANCEL, state.btn_close.label);

    const bool prev_init = state.initializing;
    state.initializing = true;
    const int hint_sel = ComboSelection(state.window, IDC_LIVE_HINT_DELAY);
    const int kata_sel = ComboSelection(state.window, IDC_KATAKANA);
    const int font_sel = ComboSelection(state.window, IDC_FONT_SIZE);
    const int lang_sel = state.current.ui_language;
    if (en) {
        RepopulateCombo(state.window, IDC_LIVE_HINT_DELAY, {L"Off", L"400ms", L"600ms", L"800ms", L"1000ms"}, hint_sel);
        RepopulateCombo(state.window, IDC_KATAKANA, {L"2nd", L"3rd", L"No priority"}, kata_sel);
        RepopulateCombo(state.window, IDC_FONT_SIZE, {L"Small", L"Normal", L"Large"}, font_sel);
        RepopulateCombo(state.window, IDC_UI_LANGUAGE, {L"Auto (Windows)", L"日本語", L"English"}, lang_sel);
    } else {
        RepopulateCombo(state.window, IDC_LIVE_HINT_DELAY, {L"オフ", L"400ms", L"600ms", L"800ms", L"1000ms"}, hint_sel);
        RepopulateCombo(state.window, IDC_KATAKANA, {L"2位", L"3位", L"優先しない"}, kata_sel);
        RepopulateCombo(state.window, IDC_FONT_SIZE, {L"小", L"標準", L"大"}, font_sel);
        RepopulateCombo(state.window, IDC_UI_LANGUAGE, {L"自動（Windows）", L"日本語", L"English"}, lang_sel);
    }
    state.initializing = prev_init;

    InvalidateRect(state.window, nullptr, TRUE);
    if (state.preview_hwnd != nullptr) {
        InvalidateRect(state.preview_hwnd, nullptr, FALSE);
    }
}

void SetStatus(AppState& state, std::wstring message, bool is_error = false) {
    state.status_text = std::move(message);
    state.status_is_error = is_error;
    if (state.status_hwnd != nullptr) {
        SetWindowTextW(state.status_hwnd, state.status_text.c_str());
    }
    if (state.window != nullptr) {
        RECT footer{
            0, Scale(604, state.dpi),
            Scale(kClientLogicalWidth, state.dpi), Scale(kClientLogicalHeight, state.dpi)};
        InvalidateRect(state.window, &footer, FALSE);
    }
}

void RefreshPreview(AppState& state) {
    state.current = ReadSettingsFromControls(state.window);
    state.RecreatePreviewFormats();
    if (state.preview_hwnd != nullptr) {
        InvalidateRect(state.preview_hwnd, nullptr, FALSE);
    }
}

void SaveCurrentSettings(AppState& state, const wchar_t* success_message) {
    RefreshPreview(state);
    if (!state.current.Save()) {
        const wchar_t* err = state.current.UseEnglishUi()
            ? L"Could not save settings."
            : L"設定を保存できませんでした。";
        SetStatus(state, err, true);
        MessageBoxW(state.window, err, L"CommonIME", MB_OK | MB_ICONERROR);
        return;
    }
    SetStatus(state, success_message, false);
}

void FillControlsFromSettings(AppState& state, const commonime::UserSettings& settings) {
    state.initializing = true;
    state.current = settings;
    CheckDlgButton(state.window, IDC_LIVE_CONVERSION, settings.live_conversion ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(state.window, IDC_INCREMENTAL, settings.incremental ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(state.window, IDC_PREDICTION, settings.prediction ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(state.window, IDC_NEXT_WORD, settings.next_word_prediction ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(state.window, IDC_CORRECTION, settings.correction ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(state.window, IDC_LEARN, settings.learn ? BST_CHECKED : BST_UNCHECKED);
    const int hint_idx = settings.live_hint_delay_ms == 0 ? 0
        : (settings.live_hint_delay_ms == 400 ? 1
        : (settings.live_hint_delay_ms == 600 ? 2
        : (settings.live_hint_delay_ms == 800 ? 3 : 4)));
    SendDlgItemMessageW(state.window, IDC_LIVE_HINT_DELAY, CB_SETCURSEL, hint_idx, 0);
    SendDlgItemMessageW(
        state.window, IDC_KATAKANA, CB_SETCURSEL,
        settings.katakana_rank == 2 ? 0 : (settings.katakana_rank == 3 ? 1 : 2), 0);
    SendDlgItemMessageW(
        state.window, IDC_FONT_SIZE, CB_SETCURSEL,
        settings.font_size == 13 ? 0 : (settings.font_size == 15 ? 1 : 2), 0);
    SendDlgItemMessageW(state.window, IDC_PUNCTUATION, CB_SETCURSEL, settings.punctuation, 0);
    SendDlgItemMessageW(state.window, IDC_UI_LANGUAGE, CB_SETCURSEL, settings.ui_language, 0);
    ApplyUiLanguage(state);
    state.initializing = false;
    RefreshPreview(state);
    for (int id : {IDC_LIVE_CONVERSION, IDC_INCREMENTAL, IDC_PREDICTION, IDC_NEXT_WORD, IDC_CORRECTION, IDC_LEARN}) {
        if (HWND ctrl = GetDlgItem(state.window, id); ctrl != nullptr) {
            InvalidateRect(ctrl, nullptr, FALSE);
        }
    }
}

std::filesystem::path ChooseFile(HWND window, bool save, bool english_ui) {
    wchar_t filename[32768] = L"CommonIME-learning.bin";
    OPENFILENAMEW dialog{sizeof(dialog)};
    dialog.hwndOwner = window;
    dialog.lpstrFilter = english_ui
        ? L"CommonIME Learning Data (*.bin)\0*.bin\0\0"
        : L"CommonIME 学習データ (*.bin)\0*.bin\0\0";
    dialog.lpstrFile = filename;
    dialog.nMaxFile = static_cast<DWORD>(std::size(filename));
    dialog.lpstrDefExt = L"bin";
    dialog.Flags = OFN_EXPLORER | OFN_NOCHANGEDIR | OFN_PATHMUSTEXIST |
                   (save ? OFN_OVERWRITEPROMPT : OFN_FILEMUSTEXIST);
    if (save ? GetSaveFileNameW(&dialog) : GetOpenFileNameW(&dialog)) return filename;
    if (CommDlgExtendedError()) {
        MessageBoxW(
            window,
            english_ui ? L"Could not open file dialog." : L"ファイル選択画面を開けませんでした。",
            L"CommonIME",
            MB_OK | MB_ICONERROR);
    }
    return {};
}

LRESULT CALLBACK ToggleSubclassProc(
    HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam,
    UINT_PTR subclass_id, DWORD_PTR ref_data) {
    auto* state = reinterpret_cast<AppState*>(ref_data);
    auto* toggle = reinterpret_cast<ToggleControlState*>(subclass_id);

    switch (message) {
    case WM_ERASEBKGND:
        return 1;
    case WM_SETCURSOR:
        if (LOWORD(lparam) == HTCLIENT) {
            SetCursor(LoadCursorW(nullptr, IDC_HAND));
            return TRUE;
        }
        break;
    case WM_MOUSEMOVE:
        if (!toggle->tracking) {
            TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, hwnd, 0};
            if (TrackMouseEvent(&track)) toggle->tracking = true;
        }
        if (!toggle->hovered) {
            toggle->hovered = true;
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        break;
    case WM_MOUSELEAVE:
        toggle->tracking = false;
        toggle->hovered = false;
        toggle->pressed = false;
        InvalidateRect(hwnd, nullptr, FALSE);
        break;
    case WM_LBUTTONDOWN:
        toggle->pressed = true;
        InvalidateRect(hwnd, nullptr, FALSE);
        break;
    case WM_LBUTTONUP:
        toggle->pressed = false;
        InvalidateRect(hwnd, nullptr, FALSE);
        break;
    case WM_SETFOCUS:
    case WM_KILLFOCUS:
        InvalidateRect(hwnd, nullptr, FALSE);
        break;
    case BM_SETCHECK: {
        const LRESULT result = DefSubclassProc(hwnd, message, wparam, lparam);
        InvalidateRect(hwnd, nullptr, FALSE);
        return result;
    }
    case WM_PAINT: {
        const bool checked = SendMessageW(hwnd, BM_GETCHECK, 0, 0) == BST_CHECKED;
        const bool focused = GetFocus() == hwnd;
        PaintBufferedD2D(hwnd, *state, [&](ID2D1DCRenderTarget* rt, ID2D1SolidColorBrush* brush, const RECT& client) {
            const UINT dpi = state->dpi;
            const SettingsPalette pal = BuildSettingsPalette(
                state->dark_mode, state->high_contrast, state->accent_color);
            rt->Clear(ToD2DColor(pal.card));

            if (toggle->hovered || focused) {
                const D2D1_RECT_F bg = D2D1::RectF(
                    ScaleF(4.0f, dpi), ScaleF(3.0f, dpi),
                    static_cast<float>(client.right) - ScaleF(4.0f, dpi),
                    static_cast<float>(client.bottom) - ScaleF(3.0f, dpi));
                if (toggle->hovered) {
                    brush->SetColor(ToD2DColor(pal.row_hover));
                    rt->FillRoundedRectangle(
                        D2D1::RoundedRect(bg, ScaleF(6.0f, dpi), ScaleF(6.0f, dpi)), brush);
                }
                if (focused) {
                    brush->SetColor(ToD2DColor(pal.accent));
                    rt->DrawRoundedRectangle(
                        D2D1::RoundedRect(bg, ScaleF(6.0f, dpi), ScaleF(6.0f, dpi)),
                        brush, (std::max)(1.0f, ScaleF(1.2f, dpi)));
                }
            }

            const float switch_w = ScaleF(40.0f, dpi);
            const float switch_h = ScaleF(20.0f, dpi);
            const float switch_right = static_cast<float>(client.right) - ScaleF(10.0f, dpi);
            const float switch_left = switch_right - switch_w;
            const float switch_top = (static_cast<float>(client.bottom) - switch_h) * 0.5f;
            const D2D1_RECT_F track = D2D1::RectF(
                switch_left, switch_top, switch_right, switch_top + switch_h);
            const float radius = switch_h * 0.5f;

            if (checked) {
                const COLORREF fill = toggle->pressed
                                          ? pal.accent_pressed
                                          : (toggle->hovered ? pal.accent_hover : pal.accent);
                brush->SetColor(ToD2DColor(fill));
                rt->FillRoundedRectangle(D2D1::RoundedRect(track, radius, radius), brush);
            } else {
                const float stroke = (std::max)(1.0f, ScaleF(1.25f, dpi));
                brush->SetColor(ToD2DColor(pal.switch_off_border));
                rt->DrawRoundedRectangle(
                    D2D1::RoundedRect(
                        D2D1::RectF(track.left + stroke * 0.5f, track.top + stroke * 0.5f,
                                    track.right - stroke * 0.5f, track.bottom - stroke * 0.5f),
                        radius, radius),
                    brush, stroke);
            }

            const float thumb_r = toggle->hovered ? ScaleF(6.5f, dpi) : ScaleF(6.0f, dpi);
            const float thumb_cx = checked ? (switch_right - radius) : (switch_left + radius);
            const float thumb_cy = switch_top + radius;
            brush->SetColor(ToD2DColor(checked ? pal.accent_text : pal.switch_off_thumb));
            rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(thumb_cx, thumb_cy), thumb_r, thumb_r), brush);

            const float text_left = ScaleF(14.0f, dpi);
            const float text_right = switch_left - ScaleF(12.0f, dpi);
            if (text_right > text_left) {
                const D2D1_RECT_F title_rect = D2D1::RectF(
                    text_left, ScaleF(6.0f, dpi), text_right, ScaleF(26.0f, dpi));
                brush->SetColor(ToD2DColor(pal.text));
                rt->DrawTextW(
                    toggle->title.c_str(), static_cast<UINT32>(toggle->title.size()),
                    state->body_format.Get(), title_rect, brush, D2D1_DRAW_TEXT_OPTIONS_CLIP);

                const D2D1_RECT_F desc_rect = D2D1::RectF(
                    text_left, ScaleF(25.0f, dpi), text_right, ScaleF(43.0f, dpi));
                brush->SetColor(ToD2DColor(pal.muted));
                rt->DrawTextW(
                    toggle->description.c_str(), static_cast<UINT32>(toggle->description.size()),
                    state->desc_format.Get(), desc_rect, brush, D2D1_DRAW_TEXT_OPTIONS_CLIP);
            }
        });
        return 0;
    }
    case WM_NCDESTROY:
        RemoveWindowSubclass(hwnd, ToggleSubclassProc, subclass_id);
        break;
    default:
        break;
    }
    return DefSubclassProc(hwnd, message, wparam, lparam);
}

LRESULT CALLBACK ButtonSubclassProc(
    HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam,
    UINT_PTR subclass_id, DWORD_PTR ref_data) {
    auto* state = reinterpret_cast<AppState*>(ref_data);
    auto* button = reinterpret_cast<ButtonControlState*>(subclass_id);

    switch (message) {
    case WM_ERASEBKGND:
        return 1;
    case WM_SETCURSOR:
        if (LOWORD(lparam) == HTCLIENT) {
            SetCursor(LoadCursorW(nullptr, IDC_HAND));
            return TRUE;
        }
        break;
    case WM_MOUSEMOVE:
        if (!button->tracking) {
            TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, hwnd, 0};
            if (TrackMouseEvent(&track)) button->tracking = true;
        }
        if (!button->hovered) {
            button->hovered = true;
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        break;
    case WM_MOUSELEAVE:
        button->tracking = false;
        button->hovered = false;
        button->pressed = false;
        InvalidateRect(hwnd, nullptr, FALSE);
        break;
    case WM_LBUTTONDOWN:
        button->pressed = true;
        InvalidateRect(hwnd, nullptr, FALSE);
        break;
    case WM_LBUTTONUP:
        button->pressed = false;
        InvalidateRect(hwnd, nullptr, FALSE);
        break;
    case WM_SETFOCUS:
    case WM_KILLFOCUS:
        InvalidateRect(hwnd, nullptr, FALSE);
        break;
    case WM_PAINT: {
        const bool focused = GetFocus() == hwnd;
        PaintBufferedD2D(hwnd, *state, [&](ID2D1DCRenderTarget* rt, ID2D1SolidColorBrush* brush, const RECT& client) {
            const UINT dpi = state->dpi;
            const SettingsPalette pal = BuildSettingsPalette(
                state->dark_mode, state->high_contrast, state->accent_color);
            rt->Clear(ToD2DColor(button->on_card ? pal.card : pal.canvas));

            const float inset = ScaleF(1.0f, dpi);
            const float radius = ScaleF(5.0f, dpi);
            const D2D1_RECT_F rect = D2D1::RectF(
                inset, inset,
                static_cast<float>(client.right) - inset,
                static_cast<float>(client.bottom) - inset);

            COLORREF fill = pal.button_bg;
            COLORREF border = pal.button_border;
            COLORREF text = pal.text;
            if (button->kind == ButtonKind::Primary) {
                fill = button->pressed ? pal.accent_pressed
                                       : (button->hovered ? pal.accent_hover : pal.accent);
                border = fill;
                text = pal.accent_text;
            } else if (button->kind == ButtonKind::Danger) {
                fill = button->pressed ? pal.danger_hover
                                       : (button->hovered ? pal.danger_hover : pal.button_bg);
                border = button->hovered ? pal.danger_text : pal.button_border;
                text = pal.danger_text;
            } else {
                fill = button->pressed ? pal.button_pressed
                                       : (button->hovered ? pal.button_hover : pal.button_bg);
            }

            brush->SetColor(ToD2DColor(fill));
            rt->FillRoundedRectangle(D2D1::RoundedRect(rect, radius, radius), brush);

            brush->SetColor(ToD2DColor(focused ? pal.accent : border));
            rt->DrawRoundedRectangle(
                D2D1::RoundedRect(rect, radius, radius),
                brush, focused ? (std::max)(1.5f, ScaleF(1.5f, dpi)) : 1.0f);

            brush->SetColor(ToD2DColor(text));
            rt->DrawTextW(
                button->label.c_str(), static_cast<UINT32>(button->label.size()),
                state->button_format.Get(), rect, brush, D2D1_DRAW_TEXT_OPTIONS_CLIP);
        });
        return 0;
    }
    case WM_NCDESTROY:
        RemoveWindowSubclass(hwnd, ButtonSubclassProc, subclass_id);
        break;
    default:
        break;
    }
    return DefSubclassProc(hwnd, message, wparam, lparam);
}

struct PreviewRow final {
    std::wstring text;
    std::wstring annotation;
    std::wstring badge;
    BadgeTone tone = BadgeTone::Neutral;
    bool separator_before = false;
};

std::vector<PreviewRow> BuildPreviewRows(const commonime::UserSettings& settings) {
    const bool en = settings.UseEnglishUi();
    std::vector<PreviewRow> rows;
    rows.push_back({L"漢字", {}, en ? L"Learned" : L"学習", BadgeTone::Learned, false});
    if (settings.katakana_rank == 2) {
        rows.push_back({L"カンジ", {}, en ? L"Kana" : L"かな", BadgeTone::Neutral, false});
        rows.push_back({L"感じ", {}, {}, BadgeTone::Neutral, false});
    } else if (settings.katakana_rank == 3) {
        rows.push_back({L"感じ", {}, {}, BadgeTone::Neutral, false});
        rows.push_back({L"カンジ", {}, en ? L"Kana" : L"かな", BadgeTone::Neutral, false});
    } else {
        rows.push_back({L"感じ", {}, {}, BadgeTone::Neutral, false});
        rows.push_back({L"幹事", {}, {}, BadgeTone::Neutral, false});
    }
    if (settings.correction) {
        rows.push_back({L"幹事", L"← かんじ", en ? L"Fix" : L"補正", BadgeTone::Correction, true});
    } else if (settings.prediction) {
        rows.push_back({L"漢字変換", {}, en ? L"Predict" : L"予測", BadgeTone::Prediction, true});
    } else {
        rows.push_back({L"監事", {}, {}, BadgeTone::Neutral, false});
    }
    return rows;
}

LRESULT CALLBACK PreviewWindowProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
    auto* state = reinterpret_cast<AppState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (message == WM_NCCREATE) {
        const auto* create = reinterpret_cast<const CREATESTRUCTW*>(lparam);
        state = static_cast<AppState*>(create->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(state));
        return TRUE;
    }
    if (state == nullptr) {
        return DefWindowProcW(hwnd, message, wparam, lparam);
    }
    if (message == WM_ERASEBKGND) {
        return 1;
    }
    if (message == WM_PAINT) {
        PaintBufferedD2D(hwnd, *state, [&](ID2D1DCRenderTarget* rt, ID2D1SolidColorBrush* brush, const RECT& client) {
            const UINT dpi = state->dpi;
            const SettingsPalette sp = BuildSettingsPalette(
                state->dark_mode, state->high_contrast, state->accent_color);
            const FluentPalette fp = BuildFluentPalette(
                state->dark_mode, state->high_contrast, state->accent_color);
            rt->Clear(ToD2DColor(sp.card));

            const bool en = state->current.UseEnglishUi();
            const std::wstring sample =
                (en ? L"Sample: " : L"入力例：") + state->current.Punctuate(L"きょうは、てんきです。");
            const D2D1_RECT_F sample_rect = D2D1::RectF(
                ScaleF(2.0f, dpi), 0.0f,
                static_cast<float>(client.right) - ScaleF(2.0f, dpi), ScaleF(22.0f, dpi));
            brush->SetColor(ToD2DColor(sp.muted));
            rt->DrawTextW(
                sample.c_str(), static_cast<UINT32>(sample.size()),
                state->desc_format.Get(), sample_rect, brush, D2D1_DRAW_TEXT_OPTIONS_CLIP);

            const float popup_top = ScaleF(28.0f, dpi);
            const float popup_bottom = static_cast<float>(client.bottom) - ScaleF(2.0f, dpi);
            const float popup_radius = ScaleF(8.0f, dpi);
            const D2D1_RECT_F popup_rect = D2D1::RectF(
                ScaleF(2.0f, dpi), popup_top,
                static_cast<float>(client.right) - ScaleF(2.0f, dpi), popup_bottom);

            brush->SetColor(ToD2DColor(fp.background));
            rt->FillRoundedRectangle(
                D2D1::RoundedRect(popup_rect, popup_radius, popup_radius), brush);

            const std::vector<PreviewRow> rows = BuildPreviewRows(state->current);
            const float footer_h = ScaleF(24.0f, dpi);
            const float list_top = popup_rect.top + ScaleF(4.0f, dpi);
            const float list_bottom = popup_rect.bottom - footer_h;
            const float available_h = (std::max)(ScaleF(60.0f, dpi), list_bottom - list_top);
            const float row_h = (std::min)(
                ScaleF(static_cast<float>(state->current.font_size + 18), dpi),
                available_h / static_cast<float>(rows.size()));

            const float pad_x = ScaleF(10.0f, dpi);
            const float row_inset_x = ScaleF(6.0f, dpi);
            const float row_inset_y = ScaleF(2.0f, dpi);
            const float pill_radius = ScaleF(5.5f, dpi);

            for (std::size_t i = 0; i < rows.size(); ++i) {
                const float rtop = list_top + static_cast<float>(i) * row_h;
                const float rbot = rtop + row_h;
                if (rbot > list_bottom + 1.0f) break;

                if (rows[i].separator_before) {
                    brush->SetColor(ToD2DColor(fp.separator));
                    rt->DrawLine(
                        D2D1::Point2F(popup_rect.left + pad_x, rtop + 0.5f),
                        D2D1::Point2F(popup_rect.right - pad_x, rtop + 0.5f),
                        brush, 1.0f);
                }

                const bool selected = (i == 0);
                if (selected) {
                    const D2D1_RECT_F pill = D2D1::RectF(
                        popup_rect.left + row_inset_x, rtop + row_inset_y,
                        popup_rect.right - row_inset_x, rbot - row_inset_y);
                    brush->SetColor(ToD2DColor(fp.selected_background));
                    rt->FillRoundedRectangle(
                        D2D1::RoundedRect(pill, pill_radius, pill_radius), brush);
                    if (!state->high_contrast) {
                        const float bar_w = (std::max)(3.0f, ScaleF(3.0f, dpi));
                        const float bar_h = (std::min)(
                            ScaleF(16.0f, dpi), (pill.bottom - pill.top) - ScaleF(6.0f, dpi));
                        const float bar_top = (pill.top + pill.bottom - bar_h) * 0.5f;
                        const D2D1_RECT_F bar = D2D1::RectF(
                            pill.left + ScaleF(1.0f, dpi), bar_top,
                            pill.left + ScaleF(1.0f, dpi) + bar_w, bar_top + bar_h);
                        brush->SetColor(ToD2DColor(fp.accent));
                        rt->FillRoundedRectangle(
                            D2D1::RoundedRect(bar, bar_w * 0.5f, bar_w * 0.5f), brush);
                    }
                }

                float tx_left = popup_rect.left + pad_x + ScaleF(2.0f, dpi);
                float tx_right = popup_rect.right - pad_x;

                const std::wstring number = std::to_wstring(i + 1);
                const float num_w = ScaleF(18.0f, dpi);
                const D2D1_RECT_F num_rect = D2D1::RectF(tx_left, rtop, tx_left + num_w, rbot);
                brush->SetColor(ToD2DColor(
                    selected ? (state->high_contrast ? fp.selected_text : fp.accent) : fp.subtle_text));
                rt->DrawTextW(
                    number.c_str(), static_cast<UINT32>(number.size()),
                    state->preview_number_format.Get(), num_rect, brush, D2D1_DRAW_TEXT_OPTIONS_CLIP);
                tx_left += num_w + ScaleF(6.0f, dpi);

                if (!rows[i].badge.empty()) {
                    const float bw = MeasureWidth(
                                         state->dwrite_factory.Get(),
                                         state->preview_badge_format.Get(),
                                         rows[i].badge) +
                                     ScaleF(12.0f, dpi);
                    const float bh = ScaleF(17.0f, dpi);
                    const float btop = (rtop + rbot - bh) * 0.5f;
                    const D2D1_RECT_F brect = D2D1::RectF(tx_right - bw, btop, tx_right, btop + bh);
                    const BadgeColors bc = ResolveBadgeColors(
                        rows[i].tone, fp, state->dark_mode, state->high_contrast, selected);
                    const float br = ScaleF(4.0f, dpi);
                    brush->SetColor(ToD2DColor(bc.background));
                    rt->FillRoundedRectangle(D2D1::RoundedRect(brect, br, br), brush);
                    brush->SetColor(ToD2DColor(bc.text));
                    rt->DrawTextW(
                        rows[i].badge.c_str(), static_cast<UINT32>(rows[i].badge.size()),
                        state->preview_badge_format.Get(), brect, brush, D2D1_DRAW_TEXT_OPTIONS_CLIP);
                    tx_right = brect.left - ScaleF(8.0f, dpi);
                }

                IDWriteTextFormat* fmt =
                    selected ? state->preview_item_selected_format.Get()
                             : state->preview_item_format.Get();
                brush->SetColor(ToD2DColor(selected ? fp.selected_text : fp.text));
                if (!rows[i].annotation.empty() && tx_right > tx_left) {
                    const float pw = MeasureWidth(state->dwrite_factory.Get(), fmt, rows[i].text);
                    const float gap = ScaleF(6.0f, dpi);
                    const float pbox = (std::min)(pw + ScaleF(2.0f, dpi), (tx_right - tx_left) * 0.55f);
                    const D2D1_RECT_F prect = D2D1::RectF(tx_left, rtop, tx_left + pbox, rbot);
                    rt->DrawTextW(
                        rows[i].text.c_str(), static_cast<UINT32>(rows[i].text.size()),
                        fmt, prect, brush, D2D1_DRAW_TEXT_OPTIONS_CLIP);
                    const D2D1_RECT_F arect = D2D1::RectF(prect.right + gap, rtop, tx_right, rbot);
                    brush->SetColor(ToD2DColor(fp.muted_text));
                    rt->DrawTextW(
                        rows[i].annotation.c_str(), static_cast<UINT32>(rows[i].annotation.size()),
                        state->preview_annotation_format.Get(), arect, brush, D2D1_DRAW_TEXT_OPTIONS_CLIP);
                } else if (tx_right > tx_left) {
                    const D2D1_RECT_F prect = D2D1::RectF(tx_left, rtop, tx_right, rbot);
                    rt->DrawTextW(
                        rows[i].text.c_str(), static_cast<UINT32>(rows[i].text.size()),
                        fmt, prect, brush, D2D1_DRAW_TEXT_OPTIONS_CLIP);
                }
            }

            const D2D1_RECT_F footer_rect = D2D1::RectF(
                popup_rect.left + ScaleF(1.0f, dpi), list_bottom,
                popup_rect.right - ScaleF(1.0f, dpi), popup_rect.bottom - ScaleF(1.0f, dpi));
            brush->SetColor(ToD2DColor(fp.chrome_background));
            rt->FillRoundedRectangle(
                D2D1::RoundedRect(footer_rect, ScaleF(6.0f, dpi), ScaleF(6.0f, dpi)), brush);
            brush->SetColor(ToD2DColor(fp.separator));
            rt->DrawLine(
                D2D1::Point2F(popup_rect.left + ScaleF(1.0f, dpi), list_bottom + 0.5f),
                D2D1::Point2F(popup_rect.right - ScaleF(1.0f, dpi), list_bottom + 0.5f),
                brush, 1.0f);

            const std::wstring footer_note =
                en ? (state->current.live_conversion
                          ? L"Live conversion on (Space / Arrows to edit)"
                          : (state->current.incremental
                                 ? (state->current.prediction ? L"While typing · Predictions on" : L"Show while typing")
                                 : L"Show on Space only"))
                   : (state->current.live_conversion
                          ? L"ライブ変換オン（Space・矢印で修正）"
                          : (state->current.incremental
                                 ? (state->current.prediction ? L"入力中表示・予測オン" : L"入力中表示オン")
                                 : L"Space 変換時のみ表示"));
            const D2D1_RECT_F ftext_rect = D2D1::RectF(
                popup_rect.left + pad_x, list_bottom,
                popup_rect.right - pad_x, popup_rect.bottom);
            brush->SetColor(ToD2DColor(fp.muted_text));
            rt->DrawTextW(
                footer_note.c_str(), static_cast<UINT32>(footer_note.size()),
                state->desc_format.Get(), ftext_rect, brush, D2D1_DRAW_TEXT_OPTIONS_CLIP);

            brush->SetColor(ToD2DColor(fp.border));
            rt->DrawRoundedRectangle(
                D2D1::RoundedRect(popup_rect, popup_radius, popup_radius), brush, 1.0f);
        });
        return 0;
    }
    return DefWindowProcW(hwnd, message, wparam, lparam);
}

void LayoutControls(AppState& state) {
    const UINT dpi = state.dpi;
    const auto move = [window = state.window, dpi](int id, int x, int y, int w, int h) {
        if (HWND ctrl = GetDlgItem(window, id); ctrl != nullptr) {
            MoveWindow(ctrl, Scale(x, dpi), Scale(y, dpi), Scale(w, dpi), Scale(h, dpi), TRUE);
        }
    };

    // Left column: 入力 card (x=20..416, y=88..428)
    move(IDC_LIVE_CONVERSION, 26, 92, 384, 46);
    move(IDC_LIVE_HINT_DELAY, 256, 149, 144, 150);
    move(IDC_INCREMENTAL, 26, 188, 384, 46);
    move(IDC_PREDICTION, 26, 236, 384, 46);
    move(IDC_NEXT_WORD, 26, 284, 384, 46);
    move(IDC_CORRECTION, 26, 332, 384, 46);
    move(IDC_PUNCTUATION, 256, 389, 144, 150);

    // Left column: 学習データ・辞書 card (x=20..416, y=464..596)
    move(IDC_LEARN, 26, 468, 384, 46);
    move(IDC_USER_DICTIONARY, 34, 536, 92, 34);
    move(IDC_BACKUP, 132, 536, 88, 34);
    move(IDC_RESTORE, 226, 536, 78, 34);
    move(IDC_CLEAR, 310, 536, 92, 34);

    // Right column: 候補表示 card (x=432..740, y=88..596)
    move(IDC_KATAKANA, 600, 100, 126, 120);
    move(IDC_FONT_SIZE, 600, 144, 126, 120);
    move(IDC_UI_LANGUAGE, 600, 190, 126, 120);
    move(IDC_PREVIEW, 446, 236, 280, 346);

    // Footer bar (y=616..652)
    move(IDC_DEFAULTS, 20, 620, 128, 34);
    move(IDC_LICENSES, 156, 620, 118, 34);
    move(IDC_PRIVACY, 282, 620, 148, 34);
    move(IDC_STATUS, 438, 620, 198, 34);
    move(IDCANCEL, 644, 620, 96, 34);
    move(IDC_SAVE, 0, 0, 1, 1);

    for (int id : {IDC_LIVE_HINT_DELAY, IDC_PUNCTUATION, IDC_KATAKANA, IDC_FONT_SIZE, IDC_UI_LANGUAGE}) {
        if (HWND combo = GetDlgItem(state.window, id); combo != nullptr) {
            SendMessageW(combo, WM_SETFONT, reinterpret_cast<WPARAM>(state.ui_font), TRUE);
            SendMessageW(combo, CB_SETITEMHEIGHT, static_cast<WPARAM>(-1), Scale(22, dpi));
        }
    }
}

void PaintMainWindow(HWND hwnd, AppState& state) {
    PaintBufferedD2D(hwnd, state, [&](ID2D1DCRenderTarget* rt, ID2D1SolidColorBrush* brush, const RECT& client) {
        const UINT dpi = state.dpi;
        const bool en = state.current.UseEnglishUi();
        const SettingsPalette pal = BuildSettingsPalette(
            state.dark_mode, state.high_contrast, state.accent_color);
        rt->Clear(ToD2DColor(pal.canvas));

        // Page header
        const D2D1_RECT_F title_rect = D2D1::RectF(
            ScaleF(22.0f, dpi), ScaleF(14.0f, dpi),
            static_cast<float>(client.right) - ScaleF(22.0f, dpi), ScaleF(40.0f, dpi));
        brush->SetColor(ToD2DColor(pal.text));
        const wchar_t* title = en ? L"CommonIME Settings" : L"日本語共通ライブ入力 の設定";
        rt->DrawTextW(title, static_cast<UINT32>(wcslen(title)),
                      state.title_format.Get(), title_rect, brush);

        const D2D1_RECT_F sub_rect = D2D1::RectF(
            ScaleF(22.0f, dpi), ScaleF(40.0f, dpi),
            static_cast<float>(client.right) - ScaleF(22.0f, dpi), ScaleF(58.0f, dpi));
        brush->SetColor(ToD2DColor(pal.muted));
        const wchar_t* subtitle = en
            ? L"Changes are saved automatically and take effect on the next input"
            : L"変更は自動で保存され、次の入力開始時から反映されます";
        rt->DrawTextW(subtitle, static_cast<UINT32>(wcslen(subtitle)),
                      state.desc_format.Get(), sub_rect, brush);

        const auto draw_section = [&](const wchar_t* label, float x, float y, float w) {
            const D2D1_RECT_F r = D2D1::RectF(
                ScaleF(x, dpi), ScaleF(y, dpi), ScaleF(x + w, dpi), ScaleF(y + 20.0f, dpi));
            brush->SetColor(ToD2DColor(pal.text));
            rt->DrawTextW(label, static_cast<UINT32>(wcslen(label)),
                          state.section_format.Get(), r, brush);
        };

        const auto draw_card = [&](float x, float y, float w, float h) {
            const float radius = ScaleF(8.0f, dpi);
            const D2D1_RECT_F r = D2D1::RectF(
                ScaleF(x, dpi), ScaleF(y, dpi), ScaleF(x + w, dpi), ScaleF(y + h, dpi));
            brush->SetColor(ToD2DColor(pal.card));
            rt->FillRoundedRectangle(D2D1::RoundedRect(r, radius, radius), brush);
            brush->SetColor(ToD2DColor(pal.card_border));
            rt->DrawRoundedRectangle(D2D1::RoundedRect(r, radius, radius), brush, 1.0f);
        };

        const auto draw_divider = [&](float x1, float x2, float y) {
            brush->SetColor(ToD2DColor(pal.divider));
            const float py = ScaleF(y, dpi) + 0.5f;
            rt->DrawLine(D2D1::Point2F(ScaleF(x1, dpi), py),
                         D2D1::Point2F(ScaleF(x2, dpi), py), brush, 1.0f);
        };

        // Left: Input card
        draw_section(en ? L"Input" : L"入力", 22.0f, 66.0f, 200.0f);
        draw_card(20.0f, 88.0f, 396.0f, 342.0f);
        draw_divider(34.0f, 402.0f, 139.0f);
        draw_divider(34.0f, 402.0f, 187.0f);
        draw_divider(34.0f, 402.0f, 235.0f);
        draw_divider(34.0f, 402.0f, 283.0f);
        draw_divider(34.0f, 402.0f, 331.0f);
        draw_divider(34.0f, 402.0f, 379.0f);

        brush->SetColor(ToD2DColor(pal.text));
        const wchar_t* hint_label = en ? L"Live conversion hint delay" : L"ライブ変換の待機ヒント";
        rt->DrawTextW(hint_label, static_cast<UINT32>(wcslen(hint_label)), state.body_format.Get(),
                      D2D1::RectF(ScaleF(40.0f, dpi), ScaleF(144.0f, dpi),
                                  ScaleF(246.0f, dpi), ScaleF(164.0f, dpi)),
                      brush);
        brush->SetColor(ToD2DColor(pal.muted));
        const wchar_t* hint_desc = en
            ? L"Wait time before showing top 4 candidates"
            : L"無入力で上位4候補を表示する待ち時間";
        rt->DrawTextW(hint_desc, static_cast<UINT32>(wcslen(hint_desc)),
                      state.desc_format.Get(),
                      D2D1::RectF(ScaleF(40.0f, dpi), ScaleF(163.0f, dpi),
                                  ScaleF(246.0f, dpi), ScaleF(181.0f, dpi)),
                      brush);

        brush->SetColor(ToD2DColor(pal.text));
        const wchar_t* punct_label = en ? L"Punctuation" : L"句読点";
        rt->DrawTextW(punct_label, static_cast<UINT32>(wcslen(punct_label)), state.body_format.Get(),
                      D2D1::RectF(ScaleF(40.0f, dpi), ScaleF(384.0f, dpi),
                                  ScaleF(240.0f, dpi), ScaleF(404.0f, dpi)),
                      brush);
        brush->SetColor(ToD2DColor(pal.muted));
        const wchar_t* punct_desc = en
            ? L"Full-width comma and period style"
            : L"全角の読点・句点の組み合わせ";
        rt->DrawTextW(punct_desc, static_cast<UINT32>(wcslen(punct_desc)),
                      state.desc_format.Get(),
                      D2D1::RectF(ScaleF(40.0f, dpi), ScaleF(403.0f, dpi),
                                  ScaleF(246.0f, dpi), ScaleF(421.0f, dpi)),
                      brush);

        // Left: Learning & Dictionary card
        draw_section(en ? L"Learning & Dictionary" : L"学習データ・辞書", 22.0f, 442.0f, 240.0f);
        draw_card(20.0f, 464.0f, 396.0f, 128.0f);
        draw_divider(34.0f, 402.0f, 520.0f);

        // Right: Candidates & Preview card
        draw_section(en ? L"Display & Preview" : L"候補表示とプレビュー", 434.0f, 66.0f, 240.0f);
        draw_card(432.0f, 88.0f, 308.0f, 504.0f);
        draw_divider(446.0f, 726.0f, 136.0f);
        draw_divider(446.0f, 726.0f, 182.0f);
        draw_divider(446.0f, 726.0f, 226.0f);

        brush->SetColor(ToD2DColor(pal.text));
        const wchar_t* katakana_label = en ? L"Katakana rank" : L"カタカナ候補の位置";
        rt->DrawTextW(katakana_label, static_cast<UINT32>(wcslen(katakana_label)), state.body_format.Get(),
                      D2D1::RectF(ScaleF(446.0f, dpi), ScaleF(96.0f, dpi),
                                  ScaleF(594.0f, dpi), ScaleF(130.0f, dpi)),
                      brush);
        const wchar_t* font_label = en ? L"Candidate font size" : L"候補の文字サイズ";
        rt->DrawTextW(font_label, static_cast<UINT32>(wcslen(font_label)), state.body_format.Get(),
                      D2D1::RectF(ScaleF(446.0f, dpi), ScaleF(140.0f, dpi),
                                  ScaleF(594.0f, dpi), ScaleF(176.0f, dpi)),
                      brush);
        const wchar_t* lang_label = en ? L"Display language" : L"表示言語";
        rt->DrawTextW(lang_label, static_cast<UINT32>(wcslen(lang_label)), state.body_format.Get(),
                      D2D1::RectF(ScaleF(446.0f, dpi), ScaleF(186.0f, dpi),
                                  ScaleF(594.0f, dpi), ScaleF(220.0f, dpi)),
                      brush);

        // Footer divider & status text
        draw_divider(20.0f, 740.0f, 608.0f);
        if (!state.status_text.empty()) {
            brush->SetColor(ToD2DColor(state.status_is_error ? pal.danger_text : pal.muted));
            const D2D1_RECT_F status_rect = D2D1::RectF(
                ScaleF(438.0f, dpi), ScaleF(620.0f, dpi),
                ScaleF(636.0f, dpi), ScaleF(654.0f, dpi));
            rt->DrawTextW(
                state.status_text.c_str(), static_cast<UINT32>(state.status_text.size()),
                state.status_format.Get(), status_rect, brush, D2D1_DRAW_TEXT_OPTIONS_CLIP);
        }
    });
}

void CreateChildControls(HWND window, HINSTANCE instance, AppState& state) {
    const auto create_toggle = [&](int id, ToggleControlState& toggle_state) {
        HWND hwnd = CreateWindowExW(
            0, L"BUTTON", toggle_state.title.c_str(),
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX,
            0, 0, 10, 10, window,
            reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), instance, nullptr);
        if (hwnd != nullptr) {
            SetWindowSubclass(
                hwnd, ToggleSubclassProc,
                reinterpret_cast<UINT_PTR>(&toggle_state),
                reinterpret_cast<DWORD_PTR>(&state));
        }
    };

    const auto create_combo = [&](int id, std::initializer_list<const wchar_t*> items) {
        HWND hwnd = CreateWindowExW(
            0, L"COMBOBOX", L"",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWNLIST,
            0, 0, 10, 10, window,
            reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), instance, nullptr);
        if (hwnd != nullptr) {
            for (const wchar_t* item : items) {
                SendMessageW(hwnd, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(item));
            }
        }
    };

    const auto create_button = [&](int id, ButtonControlState& btn_state, DWORD extra_style = 0) {
        HWND hwnd = CreateWindowExW(
            0, L"BUTTON", btn_state.label.c_str(),
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON | extra_style,
            0, 0, 10, 10, window,
            reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), instance, nullptr);
        if (hwnd != nullptr) {
            SetWindowSubclass(
                hwnd, ButtonSubclassProc,
                reinterpret_cast<UINT_PTR>(&btn_state),
                reinterpret_cast<DWORD_PTR>(&state));
        }
    };

    create_toggle(IDC_LIVE_CONVERSION, state.toggle_live_conversion);
    create_combo(IDC_LIVE_HINT_DELAY, {L"オフ", L"400ms", L"600ms", L"800ms", L"1000ms"});
    create_toggle(IDC_INCREMENTAL, state.toggle_incremental);
    create_toggle(IDC_PREDICTION, state.toggle_prediction);
    create_toggle(IDC_NEXT_WORD, state.toggle_next_word);
    create_toggle(IDC_CORRECTION, state.toggle_correction);
    create_combo(IDC_PUNCTUATION, {L"、。", L"，。", L"，．", L"、．"});

    create_toggle(IDC_LEARN, state.toggle_learn);
    create_button(IDC_USER_DICTIONARY, state.btn_user_dict);
    create_button(IDC_BACKUP, state.btn_backup);
    create_button(IDC_RESTORE, state.btn_restore);
    create_button(IDC_CLEAR, state.btn_clear);

    create_combo(IDC_KATAKANA, {L"2位", L"3位", L"優先しない"});
    create_combo(IDC_FONT_SIZE, {L"小", L"標準", L"大"});
    create_combo(IDC_UI_LANGUAGE, {L"自動（Windows）", L"日本語", L"English"});

    state.preview_hwnd = CreateWindowExW(
        0, kPreviewWindowClass, L"",
        WS_CHILD | WS_VISIBLE,
        0, 0, 10, 10, window,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_PREVIEW)), instance, &state);

    create_button(IDC_DEFAULTS, state.btn_defaults);
    create_button(IDC_LICENSES, state.btn_licenses);
    create_button(IDC_PRIVACY, state.btn_privacy);
    // Keep IDC_STATUS & IDC_SAVE child handles for accessibility and UI test compatibility.
    state.status_hwnd = CreateWindowExW(
        0, L"STATIC", L"",
        WS_CHILD,
        0, 0, 1, 1, window,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_STATUS)), instance, nullptr);
    (void)CreateWindowExW(
        0, L"BUTTON", L"保存",
        WS_CHILD | BS_PUSHBUTTON,
        0, 0, 1, 1, window,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_SAVE)), instance, nullptr);
    create_button(IDCANCEL, state.btn_close, BS_DEFPUSHBUTTON);
}

void ShowInfoTextDialog(
    HWND owner, UINT dpi, bool dark_mode, bool english_ui,
    const wchar_t* title, const wchar_t* body_text) {
    constexpr wchar_t kClassName[] = L"CommonIME.InfoTextDialog";
    struct InfoDialogState final {
        bool closed = false;
        HFONT font = nullptr;
        HBRUSH bg_brush = nullptr;
        bool dark_mode = false;
    };
    const auto wnd_proc = [](HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) -> LRESULT {
        auto* st = reinterpret_cast<InfoDialogState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (msg == WM_NCCREATE) {
            const auto* cs = reinterpret_cast<const CREATESTRUCTW*>(lp);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
            return TRUE;
        }
        if (msg == WM_CTLCOLORSTATIC || msg == WM_CTLCOLOREDIT) {
            if (st != nullptr && st->dark_mode) {
                HDC dc = reinterpret_cast<HDC>(wp);
                SetTextColor(dc, RGB(240, 240, 240));
                SetBkColor(dc, RGB(43, 43, 43));
                return reinterpret_cast<LRESULT>(st->bg_brush);
            }
        }
        if (msg == WM_COMMAND && (LOWORD(wp) == IDOK || LOWORD(wp) == IDCANCEL)) {
            if (st != nullptr) st->closed = true;
            DestroyWindow(hwnd);
            return 0;
        }
        if (msg == WM_CLOSE) {
            if (st != nullptr) st->closed = true;
            DestroyWindow(hwnd);
            return 0;
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
    };

    HINSTANCE instance = GetModuleHandleW(nullptr);
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = wnd_proc;
    wc.hInstance = instance;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = dark_mode ? CreateSolidBrush(RGB(32, 32, 32))
                                 : reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
    wc.lpszClassName = kClassName;
    (void)RegisterClassExW(&wc);

    InfoDialogState dlg_state{};
    dlg_state.dark_mode = dark_mode;
    dlg_state.bg_brush = CreateSolidBrush(dark_mode ? RGB(43, 43, 43) : RGB(255, 255, 255));
    dlg_state.font = CreateFontW(
        -Scale(13, dpi), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
        CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Yu Gothic UI");

    const int dlg_w = Scale(600, dpi);
    const int dlg_h = Scale(480, dpi);
    RECT owner_rect{};
    GetWindowRect(owner, &owner_rect);
    const int x = owner_rect.left + ((owner_rect.right - owner_rect.left) - dlg_w) / 2;
    const int y = owner_rect.top + ((owner_rect.bottom - owner_rect.top) - dlg_h) / 2;

    HWND dlg = CreateWindowExW(
        WS_EX_DLGMODALFRAME, kClassName, title,
        WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_VISIBLE,
        x, y, dlg_w, dlg_h, owner, nullptr, instance, &dlg_state);
    if (dlg != nullptr) {
        const BOOL dark = dark_mode ? TRUE : FALSE;
        (void)DwmSetWindowAttribute(dlg, kUseImmersiveDarkMode, &dark, sizeof(dark));
        const DWORD round = kRoundCorners;
        (void)DwmSetWindowAttribute(dlg, kWindowCornerPreference, &round, sizeof(round));

        RECT client{};
        GetClientRect(dlg, &client);
        const int pad = Scale(14, dpi);
        const int btn_w = Scale(96, dpi);
        const int btn_h = Scale(32, dpi);
        const int edit_h = (client.bottom - client.top) - pad * 3 - btn_h;

        HWND edit = CreateWindowExW(
            WS_EX_CLIENTEDGE, L"EDIT", body_text,
            WS_CHILD | WS_VISIBLE | WS_VSCROLL | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL,
            pad, pad, (client.right - client.left) - pad * 2, edit_h,
            dlg, nullptr, instance, nullptr);
        HWND close_btn = CreateWindowExW(
            0, L"BUTTON", english_ui ? L"Close" : L"閉じる",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON,
            client.right - pad - btn_w, client.bottom - pad - btn_h, btn_w, btn_h,
            dlg, reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDOK)), instance, nullptr);
        if (dlg_state.font != nullptr) {
            SendMessageW(edit, WM_SETFONT, reinterpret_cast<WPARAM>(dlg_state.font), TRUE);
            SendMessageW(close_btn, WM_SETFONT, reinterpret_cast<WPARAM>(dlg_state.font), TRUE);
        }
        SendMessageW(edit, EM_SETSEL, 0, 0);

        EnableWindow(owner, FALSE);
        MSG msg{};
        while (!dlg_state.closed && GetMessageW(&msg, nullptr, 0, 0) > 0) {
            if (msg.message == WM_KEYDOWN && msg.wParam == VK_ESCAPE) {
                DestroyWindow(dlg);
                break;
            }
            if (!IsDialogMessageW(dlg, &msg)) {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
        }
        EnableWindow(owner, TRUE);
        SetActiveWindow(owner);
    }

    if (dlg_state.font != nullptr) DeleteObject(dlg_state.font);
    if (dlg_state.bg_brush != nullptr) DeleteObject(dlg_state.bg_brush);
    if (dark_mode && wc.hbrBackground != nullptr) DeleteObject(wc.hbrBackground);
    UnregisterClassW(kClassName, instance);
}

void ShowLicensesDialog(HWND owner, UINT dpi, bool dark_mode, bool english_ui) {
    static constexpr wchar_t kLicenseTextJa[] =
        L"日本語共通ライブ入力 (CommonIME) オープンソースライセンス・出典情報\r\n"
        L"==================================================\r\n\r\n"
        L"■ UniDic（かな漢字変換辞書）\r\n"
        L"国立国語研究所「現代書き言葉UniDic ver.2025.12」から読み・表記・語コストを抽出して生成しています。\r\n"
        L"Copyright (c) 2023 National Institute for Japanese Language and Linguistics\r\n"
        L"License: 修正BSDライセンス (BSD 3-Clause)\r\n\r\n"
        L"■ llm-jp/llm-jp-3-1.8b（第2段蒸留Transformerリランカー）\r\n"
        L"国立情報学研究所（NII）LLM-jp チームの llm-jp/llm-jp-3-1.8b を学習時の教師モデルとして使用し、知識蒸留により小型int8モデルを生成しています（本体は非同梱）。\r\n"
        L"License: Apache License 2.0\r\n"
        L"https://huggingface.co/llm-jp/llm-jp-3-1.8b\r\n\r\n"
        L"■ Wikipedia 日本語版（同梱言語モデル）\r\n"
        L"Wikipedia日本語版ダンプ（2026-10-01）の本文から統計を推定しています。\r\n"
        L"License: Creative Commons Attribution-ShareAlike 4.0 (CC BY-SA 4.0)\r\n"
        L"https://creativecommons.org/licenses/by-sa/4.0/\r\n\r\n"
        L"■ Tatoeba（言語モデル・リランカー学習）\r\n"
        L"Tatoeba contributors の日本語文データから統計・学習例を抽出しています。\r\n"
        L"License: Creative Commons Attribution 2.0 France (CC BY 2.0 FR)\r\n"
        L"https://tatoeba.org/en/downloads\r\n\r\n"
        L"■ Web NDL Authorities / NDLSH（国立国会図書館）\r\n"
        L"国立国会図書館件名標目表（NDLSH）の典拠データを編集・加工して追加辞書を生成しています。\r\n"
        L"https://id.ndl.go.jp/information/download/\r\n\r\n"
        L"■ Wikidata（固有名詞候補）\r\n"
        L"Wikidata の日本語ラベルおよび読み仮名（P1814）スナップショットから生成しています。\r\n"
        L"License: Creative Commons CC0 1.0 Universal\r\n"
        L"https://creativecommons.org/publicdomain/zero/1.0/\r\n\r\n"
        L"■ Unihan / Unicode Character Database（常用漢字判定）\r\n"
        L"Copyright (c) 1991-2026 Unicode, Inc.\r\n"
        L"License: Unicode License V3\r\n\r\n"
        L"■ 官公庁オープンデータ（デジタル庁・中小企業庁・農林水産省・厚生労働省・気象庁）\r\n"
        L"公共データ利用規約第1.0版（PDL 1.0）に従って統計を作成しています。\r\n"
        L"https://www.digital.go.jp/resources/open_data/public_data_license_v1.0\r\n\r\n"
        L"■ Microsoft Windows-classic-samples（TSF実装参照）\r\n"
        L"Copyright (c) Microsoft Corporation\r\n"
        L"License: MIT License\r\n"
        L"https://github.com/microsoft/Windows-classic-samples\r\n";

    static constexpr wchar_t kLicenseTextEn[] =
        L"CommonIME Open Source Licenses & Attributions\r\n"
        L"==================================================\r\n\r\n"
        L"* UniDic (Kana-Kanji Conversion Dictionary)\r\n"
        L"Generated from readings, surfaces, and word costs extracted from NINJAL UniDic ver.2025.12.\r\n"
        L"Copyright (c) 2023 National Institute for Japanese Language and Linguistics\r\n"
        L"License: BSD 3-Clause License\r\n\r\n"
        L"* llm-jp/llm-jp-3-1.8b (Stage-2 Distilled Transformer Reranker)\r\n"
        L"Used as the offline teacher model during knowledge distillation to train a compact int8 reranker (model weights not bundled).\r\n"
        L"License: Apache License 2.0\r\n"
        L"https://huggingface.co/llm-jp/llm-jp-3-1.8b\r\n\r\n"
        L"* Japanese Wikipedia (Bundled Language Model)\r\n"
        L"Statistics estimated from Japanese Wikipedia dump (2026-10-01).\r\n"
        L"License: Creative Commons Attribution-ShareAlike 4.0 (CC BY-SA 4.0)\r\n"
        L"https://creativecommons.org/licenses/by-sa/4.0/\r\n\r\n"
        L"* Tatoeba (Language Model & Reranker Training)\r\n"
        L"Statistics and training examples extracted from Japanese sentences by Tatoeba contributors.\r\n"
        L"License: Creative Commons Attribution 2.0 France (CC BY 2.0 FR)\r\n"
        L"https://tatoeba.org/en/downloads\r\n\r\n"
        L"* Web NDL Authorities / NDLSH (National Diet Library)\r\n"
        L"Supplemental dictionary generated by processing NDL Subject Headings authority data.\r\n"
        L"https://id.ndl.go.jp/information/download/\r\n\r\n"
        L"* Wikidata (Proper Noun Candidates)\r\n"
        L"Generated from Japanese labels and readings (P1814) in Wikidata.\r\n"
        L"License: Creative Commons CC0 1.0 Universal\r\n"
        L"https://creativecommons.org/publicdomain/zero/1.0/\r\n\r\n"
        L"* Unihan / Unicode Character Database\r\n"
        L"Copyright (c) 1991-2026 Unicode, Inc.\r\n"
        L"License: Unicode License V3\r\n\r\n"
        L"* Japanese Government Open Data\r\n"
        L"Statistics created under Public Data License 1.0 (PDL 1.0).\r\n"
        L"https://www.digital.go.jp/resources/open_data/public_data_license_v1.0\r\n\r\n"
        L"* Microsoft Windows-classic-samples (TSF Reference)\r\n"
        L"Copyright (c) Microsoft Corporation\r\n"
        L"License: MIT License\r\n"
        L"https://github.com/microsoft/Windows-classic-samples\r\n";

    ShowInfoTextDialog(
        owner, dpi, dark_mode, english_ui,
        english_ui ? L"CommonIME — OSS Licenses" : L"日本語共通ライブ入力 — OSS ライセンス・出典",
        english_ui ? kLicenseTextEn : kLicenseTextJa);
}

void ShowPrivacyPolicyDialog(HWND owner, UINT dpi, bool dark_mode, bool english_ui) {
    static constexpr wchar_t kPrivacyTextJa[] =
        L"日本語共通ライブ入力 (CommonIME) プライバシーポリシー\r\n"
        L"==================================================\r\n\r\n"
        L"1. 完全オフライン動作・外部送信なし\r\n"
        L"日本語共通ライブ入力（CommonIME）は完全オフラインで動作します。\r\n"
        L"入力された文字、変換履歴、直前文脈テキスト、学習データ、ユーザー辞書、設定内容、端末情報のいずれも外部サーバーへ一切送信しません。\r\n"
        L"広告 SDK、クラッシュレポート自動送信、アクセス解析（テレメトリ）も一切含まれていません。\r\n\r\n"
        L"2. ローカル端末に保存されるデータ\r\n"
        L"本アプリは現在の Windows ユーザーのローカルフォルダー（%LOCALAPPDATA%\\CommonIME\\）にのみ、以下のファイルを保存します。\r\n"
        L"・settings.bin：設定画面で変更した動作設定\r\n"
        L"・learning.bin：候補を明示的に選び直して確定した単語の学習データ（学習がオンの場合のみ）\r\n"
        L"・user-dictionary.tsv：ユーザーが明示的に登録した単語辞書\r\n\r\n"
        L"3. 直前文脈の参照について\r\n"
        L"自然な変換候補を提示するため、入力中アプリの同一行にある確定済み直前テキストをメモリ上でのみ一時的に参照します。\r\n"
        L"参照した本文はファイルへの保存も外部送信も一切行いません。\r\n\r\n"
        L"4. ユーザーによるデータの管理と削除\r\n"
        L"学習機能は設定画面からいつでもオン／オフを切り替えられます。\r\n"
        L"保存された学習データは設定画面の「すべて消去…」ボタンからいつでも削除できるほか、%LOCALAPPDATA%\\CommonIME\\ フォルダーを削除することで全データを完全に消去できます。\r\n\r\n"
        L"5. ソースコードの公開\r\n"
        L"透明性確保のため、本アプリのソースコードは GitHub で公開しています。\r\n"
        L"https://github.com/manpukuichiro/CommonIME_Windows\r\n";

    static constexpr wchar_t kPrivacyTextEn[] =
        L"CommonIME Privacy Policy\r\n"
        L"==================================================\r\n\r\n"
        L"1. 100% Offline — No External Transmission\r\n"
        L"CommonIME runs completely offline.\r\n"
        L"Typed text, conversion history, preceding context, learning data, user dictionary entries, settings, and device information are never transmitted to any external server.\r\n"
        L"CommonIME contains no ad SDKs, crash reporting, or analytics/telemetry.\r\n\r\n"
        L"2. Data Stored Locally on Your Device\r\n"
        L"CommonIME stores only the following files in your local Windows user folder (%LOCALAPPDATA%\\CommonIME\\):\r\n"
        L"- settings.bin: Your IME preferences configured in Settings\r\n"
        L"- learning.bin: Candidates you explicitly selected and committed (only when learning is enabled)\r\n"
        L"- user-dictionary.tsv: Custom words you explicitly registered\r\n\r\n"
        L"3. Preceding Context Reference\r\n"
        L"To improve conversion accuracy, CommonIME temporarily reads committed text on the same line in memory only.\r\n"
        L"This text is never written to disk or transmitted anywhere.\r\n\r\n"
        L"4. User Control & Data Deletion\r\n"
        L"You can enable or disable learning at any time in Settings.\r\n"
        L"You can delete all learned data using the \"Clear All…\" button, or remove all local data completely by deleting %LOCALAPPDATA%\\CommonIME\\.\r\n\r\n"
        L"5. Open Source Transparency\r\n"
        L"The source code of CommonIME is publicly available on GitHub:\r\n"
        L"https://github.com/manpukuichiro/CommonIME_Windows\r\n";

    ShowInfoTextDialog(
        owner, dpi, dark_mode, english_ui,
        english_ui ? L"CommonIME — Privacy Policy" : L"日本語共通ライブ入力 — プライバシーポリシー",
        english_ui ? kPrivacyTextEn : kPrivacyTextJa);
}

LRESULT CALLBACK MainWindowProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
    auto* state = reinterpret_cast<AppState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    try {
        switch (message) {
        case WM_NCCREATE: {
            const auto* create = reinterpret_cast<const CREATESTRUCTW*>(lparam);
            state = static_cast<AppState*>(create->lpCreateParams);
            state->window = hwnd;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(state));
            return TRUE;
        }
        case WM_CREATE: {
            state->dpi = GetDpiForWindow(hwnd);
            if (state->dpi == 0) state->dpi = 96;
            (void)state->EnsureDirect2D();
            state->RecreateFormats();
            CreateChildControls(hwnd, reinterpret_cast<LPCREATESTRUCTW>(lparam)->hInstance, *state);
            state->RefreshTheme();
            LayoutControls(*state);
            FillControlsFromSettings(*state, state->current);
            return 0;
        }
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT:
            if (state != nullptr) {
                PaintMainWindow(hwnd, *state);
            }
            return 0;
        case WM_CTLCOLORLISTBOX:
        case WM_CTLCOLOREDIT:
        case WM_CTLCOLORSTATIC: {
            if (state != nullptr && !state->high_contrast && state->dark_mode) {
                const SettingsPalette pal = BuildSettingsPalette(true, false, state->accent_color);
                HDC dc = reinterpret_cast<HDC>(wparam);
                SetTextColor(dc, pal.text);
                SetBkColor(dc, pal.button_bg);
                return reinterpret_cast<LRESULT>(state->combo_bg_brush);
            }
            break;
        }
        case WM_SETTINGCHANGE:
        case WM_THEMECHANGED:
            if (state != nullptr) {
                state->RefreshTheme();
                InvalidateRect(hwnd, nullptr, TRUE);
                if (state->preview_hwnd != nullptr) {
                    InvalidateRect(state->preview_hwnd, nullptr, FALSE);
                }
            }
            return 0;
        case WM_DPICHANGED: {
            if (state != nullptr) {
                state->dpi = HIWORD(wparam);
                if (state->dpi == 0) state->dpi = 96;
                state->RecreateFormats();
                const auto* suggested = reinterpret_cast<const RECT*>(lparam);
                SetWindowPos(
                    hwnd, nullptr,
                    suggested->left, suggested->top,
                    suggested->right - suggested->left,
                    suggested->bottom - suggested->top,
                    SWP_NOZORDER | SWP_NOACTIVATE);
                LayoutControls(*state);
                InvalidateRect(hwnd, nullptr, TRUE);
            }
            return 0;
        }
        case WM_COMMAND: {
            if (state == nullptr || state->initializing) return 0;
            const int id = LOWORD(wparam);
            const int notify = HIWORD(wparam);

            if (id == IDCANCEL) {
                DestroyWindow(hwnd);
                return 0;
            }
            const bool en = state->current.UseEnglishUi();
            if ((id == IDC_LIVE_CONVERSION || id == IDC_INCREMENTAL || id == IDC_PREDICTION ||
                 id == IDC_NEXT_WORD || id == IDC_CORRECTION || id == IDC_LEARN) &&
                notify == BN_CLICKED) {
                SaveCurrentSettings(
                    *state,
                    en ? L"✓ Saved (applies on next input)"
                       : L"✓ 保存しました（次の入力開始時から反映）");
                return 0;
            }
            if ((id == IDC_LIVE_HINT_DELAY || id == IDC_PUNCTUATION ||
                 id == IDC_KATAKANA || id == IDC_FONT_SIZE || id == IDC_UI_LANGUAGE) &&
                notify == CBN_SELCHANGE) {
                state->current = ReadSettingsFromControls(hwnd);
                if (id == IDC_UI_LANGUAGE) {
                    ApplyUiLanguage(*state);
                }
                const bool now_en = state->current.UseEnglishUi();
                SaveCurrentSettings(
                    *state,
                    now_en ? L"✓ Saved (applies on next input)"
                           : L"✓ 保存しました（次の入力開始時から反映）");
                return 0;
            }
            if (id == IDC_USER_DICTIONARY && notify == BN_CLICKED) {
                if (commonime::settings::ShowUserDictionaryDialog(
                        hwnd, GetModuleHandleW(nullptr), state->dpi, state->dark_mode, en)) {
                    SetStatus(
                        *state,
                        en ? L"✓ User dictionary updated"
                           : L"✓ ユーザー辞書を更新しました（次の入力開始時から反映）",
                        false);
                }
                return 0;
            }
            if (id == IDC_SAVE) {
                SaveCurrentSettings(
                    *state,
                    en ? L"✓ Saved (applies on next input)"
                       : L"✓ 保存しました（次の入力開始時から反映）");
                return 0;
            }
            if (id == IDC_LICENSES && notify == BN_CLICKED) {
                ShowLicensesDialog(hwnd, state->dpi, state->dark_mode, en);
                return 0;
            }
            if (id == IDC_PRIVACY && notify == BN_CLICKED) {
                ShowPrivacyPolicyDialog(hwnd, state->dpi, state->dark_mode, en);
                return 0;
            }
            if (id == IDC_DEFAULTS) {
                FillControlsFromSettings(*state, {});
                const bool now_en = state->current.UseEnglishUi();
                SaveCurrentSettings(
                    *state,
                    now_en ? L"✓ Reset to defaults (learning kept)"
                           : L"✓ 初期値に戻して保存しました（学習データは保持）");
                return 0;
            }
            if (id == IDC_BACKUP || id == IDC_RESTORE || id == IDC_CLEAR) {
                if (id != IDC_BACKUP &&
                    MessageBoxW(
                        hwnd,
                        id == IDC_CLEAR
                            ? (en ? L"Clear all learned data?\nThis cannot be undone. Back up first if needed."
                                  : L"これまでの学習をすべて消去しますか？\nこの操作は元に戻せません。必要なら先にバックアップしてください。")
                            : (en ? L"Replace current learning data with the selected file?\nSettings will not be changed."
                                  : L"選んだファイルで、現在の学習を置き換えますか？\n設定は変更しません。"),
                        en ? L"CommonIME Learning Data" : L"日本語共通ライブ入力 学習データ",
                        MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) != IDYES) {
                    return 0;
                }
                bool success = false;
                if (id == IDC_CLEAR) {
                    success = state->learning.ClearLearning();
                } else {
                    const auto path = ChooseFile(hwnd, id == IDC_BACKUP, en);
                    if (path.empty()) return 0;
                    success = id == IDC_BACKUP ? state->learning.Backup(path)
                                               : state->learning.Restore(path);
                }
                if (!success) {
                    SetStatus(
                        *state,
                        en ? L"Learning data operation failed."
                           : L"学習データの操作に失敗しました。",
                        true);
                    MessageBoxW(
                        hwnd,
                        en ? L"Operation failed. Please check the file format, destination, and permissions."
                           : L"操作に失敗しました。ファイルの形式・保存先・アクセス権を確認してください。",
                        L"CommonIME",
                        MB_OK | MB_ICONERROR);
                } else {
                    SetStatus(
                        *state,
                        id == IDC_BACKUP
                            ? (en ? L"✓ Learning data backed up." : L"✓ 学習データをバックアップしました。")
                            : (en ? L"✓ Learning data updated." : L"✓ 学習データを更新しました（次の入力から反映）"),
                        false);
                }
                return 0;
            }
            return 0;
        }
        case WM_CLOSE:
            DestroyWindow(hwnd);
            return 0;
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
        default:
            break;
        }
    } catch (...) {
        const bool en = state != nullptr && state->current.UseEnglishUi();
        MessageBoxW(
            hwnd,
            en ? L"An error occurred while processing settings." : L"設定の処理に失敗しました。",
            L"CommonIME",
            MB_OK | MB_ICONERROR);
        return 0;
    }
    return DefWindowProcW(hwnd, message, wparam, lparam);
}

}  // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int show_command) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&controls);

    WNDCLASSEXW preview_class{};
    preview_class.cbSize = sizeof(preview_class);
    preview_class.lpfnWndProc = PreviewWindowProc;
    preview_class.hInstance = instance;
    preview_class.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    preview_class.lpszClassName = kPreviewWindowClass;
    if (RegisterClassExW(&preview_class) == 0 && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        return 1;
    }

    WNDCLASSEXW main_class{};
    main_class.cbSize = sizeof(main_class);
    main_class.lpfnWndProc = MainWindowProc;
    main_class.hInstance = instance;
    main_class.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(IDI_SETTINGS_APP));
    main_class.hIconSm = main_class.hIcon;
    main_class.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    main_class.lpszClassName = kSettingsWindowClass;
    if (RegisterClassExW(&main_class) == 0 && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        return 1;
    }

    AppState state;
    const UINT initial_dpi = GetDpiForSystem();
    const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_CLIPCHILDREN;
    RECT rect{0, 0, Scale(kClientLogicalWidth, initial_dpi), Scale(kClientLogicalHeight, initial_dpi)};
    AdjustWindowRectExForDpi(&rect, style, FALSE, 0, initial_dpi);
    const int window_w = rect.right - rect.left;
    const int window_h = rect.bottom - rect.top;

    POINT center_anchor{0, 0};
    GetCursorPos(&center_anchor);
    HMONITOR monitor = MonitorFromPoint(center_anchor, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO monitor_info{sizeof(monitor_info)};
    GetMonitorInfoW(monitor, &monitor_info);
    const int pos_x = monitor_info.rcWork.left +
                      ((monitor_info.rcWork.right - monitor_info.rcWork.left) - window_w) / 2;
    const int pos_y = monitor_info.rcWork.top +
                      ((monitor_info.rcWork.bottom - monitor_info.rcWork.top) - window_h) / 2;

    HWND window = CreateWindowExW(
        0,
        kSettingsWindowClass,
        state.current.UseEnglishUi() ? L"CommonIME Settings" : L"日本語共通ライブ入力 の設定",
        style,
        (std::max)(static_cast<int>(monitor_info.rcWork.left), pos_x),
        (std::max)(static_cast<int>(monitor_info.rcWork.top), pos_y),
        window_w,
        window_h,
        nullptr,
        nullptr,
        instance,
        &state);
    if (window == nullptr) {
        return 1;
    }

    ShowWindow(window, show_command);
    UpdateWindow(window);

    MSG message{};
    while (GetMessageW(&message, nullptr, 0, 0) > 0) {
        if (!IsDialogMessageW(window, &message)) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
    }
    return static_cast<int>(message.wParam);
}
