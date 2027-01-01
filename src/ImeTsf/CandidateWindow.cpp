#include "CandidateWindow.h"

#include <d2d1.h>
#include <dwmapi.h>
#include <dwrite.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <string>
#include <utility>

#include "ImeTheme.h"
#include "Module.h"

namespace commonime::tsf {
namespace {

constexpr wchar_t kCandidateWindowClass[] = L"CommonIME.CandidateWindow";
constexpr DWORD kUseImmersiveDarkMode = 20;
constexpr DWORD kWindowCornerPreference = 33;
constexpr DWORD kWindowBorderColor = 34;
constexpr DWORD kRoundCorners = 2;

using Microsoft::WRL::ComPtr;

struct BadgeInfo final {
    const wchar_t* label = L"";
    BadgeTone tone = BadgeTone::Neutral;
};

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

void FillSolid(HDC device_context, const RECT& rectangle, COLORREF color) {
    HBRUSH brush = CreateSolidBrush(color);
    if (brush != nullptr) {
        FillRect(device_context, &rectangle, brush);
        DeleteObject(brush);
    }
}

void FrameSolid(HDC device_context, const RECT& rectangle, COLORREF color) {
    HBRUSH brush = CreateSolidBrush(color);
    if (brush != nullptr) {
        FrameRect(device_context, &rectangle, brush);
        DeleteObject(brush);
    }
}

[[nodiscard]] std::size_t PageStart(std::size_t selected_index) noexcept {
    return selected_index / CandidateWindow::kPageSize * CandidateWindow::kPageSize;
}

[[nodiscard]] std::size_t PageCount(std::size_t candidate_count) noexcept {
    if (candidate_count == 0) {
        return 0;
    }
    return (candidate_count + CandidateWindow::kPageSize - 1) / CandidateWindow::kPageSize;
}

[[nodiscard]] std::wstring FilterLabel(commonime::CandidateFilter filter, bool english_ui) {
    switch (filter) {
    case commonime::CandidateFilter::Normal:
        return english_ui ? L"Normal" : L"通常";
    case commonime::CandidateFilter::SingleKanji:
        return english_ui ? L"Kanji" : L"単漢字";
    case commonime::CandidateFilter::Kana:
        return english_ui ? L"Kana" : L"かな";
    default:
        return english_ui ? L"All" : L"すべて";
    }
}

[[nodiscard]] BadgeInfo CandidateBadgeInfo(
    const commonime::ConversionCandidate& candidate, bool english_ui) noexcept {
    if (HasCandidateUiFlag(candidate.ui_flags, kCandidateUiCorrection)) {
        return {english_ui ? L"Fix" : L"補正", BadgeTone::Correction};
    }
    if (HasCandidateUiFlag(candidate.ui_flags, kCandidateUiLearned)) {
        return {english_ui ? L"Learned" : L"学習", BadgeTone::Learned};
    }
    if (HasCandidateUiFlag(candidate.ui_flags, kCandidateUiPrediction)) {
        return {english_ui ? L"Predict" : L"予測", BadgeTone::Prediction};
    }
    if (HasCandidateUiFlag(candidate.ui_flags, kCandidateUiOrthographicVariant)) {
        return {english_ui ? L"Variant" : L"表記", BadgeTone::Neutral};
    }
    if (HasCandidateUiFlag(candidate.ui_flags, kCandidateUiSingleKanji)) {
        return {english_ui ? L"Kanji" : L"単漢字", BadgeTone::Neutral};
    }
    if (HasCandidateUiFlag(candidate.ui_flags, kCandidateUiProperNoun)) {
        return {english_ui ? L"Proper" : L"固有", BadgeTone::Neutral};
    }
    if (HasCandidateUiFlag(candidate.ui_flags, kCandidateUiKana)) {
        return {english_ui ? L"Kana" : L"かな", BadgeTone::Neutral};
    }
    if (HasCandidateUiFlag(candidate.ui_flags, kCandidateUiSymbol)) {
        return {english_ui ? L"Symbol" : L"記号", BadgeTone::Neutral};
    }
    return {};
}

[[nodiscard]] bool IsSuggestionCandidate(const commonime::ConversionCandidate& candidate) noexcept {
    return HasCandidateUiFlag(candidate.ui_flags, kCandidateUiPrediction) ||
           HasCandidateUiFlag(candidate.ui_flags, kCandidateUiCorrection);
}

[[nodiscard]] std::wstring CandidateAnnotation(const commonime::ConversionCandidate& candidate) {
    if (HasCandidateUiFlag(candidate.ui_flags, kCandidateUiCorrection) &&
        !candidate.corrected_reading.empty()) {
        return L"← " + candidate.corrected_reading;
    }
    return {};
}

[[nodiscard]] std::wstring FooterLeftLabel(
    bool preview_mode,
    bool show_number_shortcuts,
    std::size_t candidate_count,
    std::size_t active_segment_index,
    std::size_t segment_count,
    bool english_ui) {
    if (preview_mode && show_number_shortcuts) {
        const std::size_t max_shortcut = (std::min)(candidate_count, CandidateWindow::kPageSize);
        if (max_shortcut >= 2) {
            return english_ui
                ? (L"1-" + std::to_wstring(max_shortcut) + L" Select  ·  Space Details")
                : (L"1-" + std::to_wstring(max_shortcut) + L" で選択  ・  Space 詳細");
        }
    }
    if (segment_count > 1) {
        return (english_ui ? L"Clause " : L"文節 ") +
               std::to_wstring(active_segment_index + 1) + L" / " +
               std::to_wstring(segment_count);
    }
    if (preview_mode) {
        return english_ui ? L"Space Convert  ·  Tab Predict" : L"Space 変換  ・  Tab 予測";
    }
    return {};
}

void ConfigureSingleLineFormat(
    IDWriteFactory* dwrite_factory,
    IDWriteTextFormat* format,
    DWRITE_TEXT_ALIGNMENT alignment) {
    if (format == nullptr) {
        return;
    }
    format->SetTextAlignment(alignment);
    format->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    format->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    if (dwrite_factory != nullptr) {
        ComPtr<IDWriteInlineObject> ellipsis;
        if (SUCCEEDED(dwrite_factory->CreateEllipsisTrimmingSign(format, &ellipsis))) {
            DWRITE_TRIMMING trimming{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
            format->SetTrimming(&trimming, ellipsis.Get());
        }
    }
}

[[nodiscard]] float MeasureDirectWriteWidth(
    IDWriteFactory* dwrite_factory,
    IDWriteTextFormat* format,
    const std::wstring& text) {
    if (dwrite_factory == nullptr || format == nullptr || text.empty()) {
        return 0.0f;
    }
    ComPtr<IDWriteTextLayout> layout;
    if (FAILED(dwrite_factory->CreateTextLayout(
            text.c_str(),
            static_cast<UINT32>(text.size()),
            format,
            2048.0f,
            128.0f,
            &layout)) ||
        layout == nullptr) {
        return 0.0f;
    }
    DWRITE_TEXT_METRICS metrics{};
    if (FAILED(layout->GetMetrics(&metrics))) {
        return 0.0f;
    }
    return metrics.widthIncludingTrailingWhitespace;
}

}  // namespace

struct CandidateWindow::RenderResources final {
    ComPtr<ID2D1Factory> d2d_factory;
    ComPtr<IDWriteFactory> dwrite_factory;
    ComPtr<ID2D1DCRenderTarget> dc_target;
    ComPtr<ID2D1SolidColorBrush> brush;
    ComPtr<IDWriteTextFormat> text_format;
    ComPtr<IDWriteTextFormat> selected_text_format;
    ComPtr<IDWriteTextFormat> number_format;
    ComPtr<IDWriteTextFormat> annotation_format;
    ComPtr<IDWriteTextFormat> badge_format;
    ComPtr<IDWriteTextFormat> tab_format;
    ComPtr<IDWriteTextFormat> active_tab_format;
    ComPtr<IDWriteTextFormat> footer_format;
    ComPtr<IDWriteTextFormat> pager_format;
    bool failed = false;

    void ResetFormats() {
        text_format.Reset();
        selected_text_format.Reset();
        number_format.Reset();
        annotation_format.Reset();
        badge_format.Reset();
        tab_format.Reset();
        active_tab_format.Reset();
        footer_format.Reset();
        pager_format.Reset();
    }

    void RecreateFormats(UINT dpi, int font_size) {
        ResetFormats();
        if (dwrite_factory == nullptr) {
            return;
        }
        const float body_size = ScaleF(static_cast<float>(font_size), dpi);
        const float number_size = ScaleF(static_cast<float>((std::max)(11, font_size - 2)), dpi);
        const float annotation_size = ScaleF(static_cast<float>((std::max)(11, font_size - 3)), dpi);
        const float badge_size = ScaleF(11.0f, dpi);
        const float chrome_size = ScaleF(12.0f, dpi);

        (void)dwrite_factory->CreateTextFormat(
            L"Yu Gothic UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL, body_size, L"ja-JP", &text_format);
        ConfigureSingleLineFormat(dwrite_factory.Get(), text_format.Get(), DWRITE_TEXT_ALIGNMENT_LEADING);

        (void)dwrite_factory->CreateTextFormat(
            L"Yu Gothic UI", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_FONT_STYLE_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL, body_size, L"ja-JP", &selected_text_format);
        ConfigureSingleLineFormat(dwrite_factory.Get(), selected_text_format.Get(), DWRITE_TEXT_ALIGNMENT_LEADING);

        (void)dwrite_factory->CreateTextFormat(
            L"Yu Gothic UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL, number_size, L"ja-JP", &number_format);
        ConfigureSingleLineFormat(dwrite_factory.Get(), number_format.Get(), DWRITE_TEXT_ALIGNMENT_CENTER);

        (void)dwrite_factory->CreateTextFormat(
            L"Yu Gothic UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL, annotation_size, L"ja-JP", &annotation_format);
        ConfigureSingleLineFormat(dwrite_factory.Get(), annotation_format.Get(), DWRITE_TEXT_ALIGNMENT_LEADING);

        (void)dwrite_factory->CreateTextFormat(
            L"Yu Gothic UI", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_FONT_STYLE_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL, badge_size, L"ja-JP", &badge_format);
        ConfigureSingleLineFormat(dwrite_factory.Get(), badge_format.Get(), DWRITE_TEXT_ALIGNMENT_CENTER);

        (void)dwrite_factory->CreateTextFormat(
            L"Yu Gothic UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL, chrome_size, L"ja-JP", &tab_format);
        ConfigureSingleLineFormat(dwrite_factory.Get(), tab_format.Get(), DWRITE_TEXT_ALIGNMENT_CENTER);

        (void)dwrite_factory->CreateTextFormat(
            L"Yu Gothic UI", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_FONT_STYLE_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL, chrome_size, L"ja-JP", &active_tab_format);
        ConfigureSingleLineFormat(dwrite_factory.Get(), active_tab_format.Get(), DWRITE_TEXT_ALIGNMENT_CENTER);

        (void)dwrite_factory->CreateTextFormat(
            L"Yu Gothic UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL, chrome_size, L"ja-JP", &footer_format);
        ConfigureSingleLineFormat(dwrite_factory.Get(), footer_format.Get(), DWRITE_TEXT_ALIGNMENT_LEADING);

        (void)dwrite_factory->CreateTextFormat(
            L"Yu Gothic UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL, chrome_size, L"ja-JP", &pager_format);
        ConfigureSingleLineFormat(dwrite_factory.Get(), pager_format.Get(), DWRITE_TEXT_ALIGNMENT_CENTER);
    }
};

CandidateWindow::CandidateWindow() = default;

CandidateWindow::~CandidateWindow() {
    if (window_ != nullptr) {
        DestroyWindow(window_);
        window_ = nullptr;
    }
    if (font_ != nullptr) DeleteObject(font_);
    if (bold_font_ != nullptr) DeleteObject(bold_font_);
    if (small_font_ != nullptr) DeleteObject(small_font_);
    render_.reset();
}

void CandidateWindow::SetFontSize(int size) {
    if (font_size_ != size) {
        font_size_ = size;
        RecreateFonts();
    }
}

void CandidateWindow::Show(
    HWND owner,
    RECT text_rectangle,
    const std::vector<commonime::ConversionCandidate>& candidates,
    std::size_t selected_index,
    std::size_t active_segment_index,
    std::size_t segment_count,
    bool show_number_shortcuts,
    commonime::CandidateFilter active_filter,
    std::vector<commonime::CandidateFilter> available_filters,
    bool preview_mode) {
    if (candidates.empty() || selected_index >= candidates.size() ||
        (candidates.size() <= 1 && segment_count <= 1 &&
         !HasCandidateUiFlag(candidates.front().ui_flags, kCandidateUiPrediction) &&
         !HasCandidateUiFlag(candidates.front().ui_flags, kCandidateUiCorrection)) ||
        !EnsureWindow(owner)) {
        Hide();
        return;
    }
    candidates_ = candidates;
    selected_index_ = selected_index;
    active_segment_index_ = active_segment_index;
    segment_count_ = segment_count;
    show_number_shortcuts_ = show_number_shortcuts;
    preview_mode_ = preview_mode;
    active_filter_ = active_filter;
    available_filters_ = std::move(available_filters);
    text_rectangle_ = text_rectangle;
    visible_ = true;
    RefreshVisualSettings();
    ApplyWindowBorderAttribute();
    ResizeAndPosition(text_rectangle);
    InvalidateRect(window_, nullptr, FALSE);
    ShowWindow(window_, SW_SHOWNOACTIVATE);
}

void CandidateWindow::Hide() {
    visible_ = false;
    tracking_mouse_ = false;
    hover_ = {};
    sticky_width_ = 0;
    last_placed_above_.reset();
    wheel_delta_accumulator_ = 0;
    tab_hit_boxes_.clear();
    prev_page_rect_ = {};
    next_page_rect_ = {};
    if (window_ != nullptr) ShowWindow(window_, SW_HIDE);
    candidates_.clear();
    available_filters_.clear();
    selected_index_ = 0;
    active_segment_index_ = 0;
    segment_count_ = 0;
    show_number_shortcuts_ = false;
    preview_mode_ = false;
    active_filter_ = commonime::CandidateFilter::All;
}

LRESULT CALLBACK CandidateWindow::WindowProcedure(
    HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    CandidateWindow* candidate_window = reinterpret_cast<CandidateWindow*>(
        GetWindowLongPtrW(window, GWLP_USERDATA));
    if (message == WM_NCCREATE) {
        const auto* create = reinterpret_cast<const CREATESTRUCTW*>(lparam);
        candidate_window = static_cast<CandidateWindow*>(create->lpCreateParams);
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(candidate_window));
    }
    return candidate_window != nullptr
               ? candidate_window->HandleMessage(window, message, wparam, lparam)
               : DefWindowProcW(window, message, wparam, lparam);
}

LRESULT CandidateWindow::HandleMessage(
    HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    switch (message) {
    case WM_PAINT:
        Paint();
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;
    case WM_NCHITTEST:
        return HTCLIENT;
    case WM_SETCURSOR:
        if (LOWORD(lparam) == HTCLIENT) {
            SetCursor(LoadCursorW(
                nullptr, hover_.kind != HoverKind::None ? IDC_HAND : IDC_ARROW));
            return TRUE;
        }
        break;
    case WM_MOUSEMOVE: {
        if (!tracking_mouse_) {
            TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, window, 0};
            if (TrackMouseEvent(&track)) {
                tracking_mouse_ = true;
            }
        }
        const POINT point{
            static_cast<short>(LOWORD(lparam)),
            static_cast<short>(HIWORD(lparam))};
        UpdateHover(point);
        return 0;
    }
    case WM_MOUSELEAVE:
        tracking_mouse_ = false;
        ClearHover();
        return 0;
    case WM_MOUSEWHEEL: {
        if (navigate_callback_ == nullptr || candidates_.empty()) {
            return 0;
        }
        wheel_delta_accumulator_ += GET_WHEEL_DELTA_WPARAM(wparam);
        const bool by_page = (GET_KEYSTATE_WPARAM(wparam) & MK_SHIFT) != 0;
        while (wheel_delta_accumulator_ >= WHEEL_DELTA) {
            wheel_delta_accumulator_ -= WHEEL_DELTA;
            navigate_callback_(navigate_context_, -1, by_page);
        }
        while (wheel_delta_accumulator_ <= -WHEEL_DELTA) {
            wheel_delta_accumulator_ += WHEEL_DELTA;
            navigate_callback_(navigate_context_, 1, by_page);
        }
        return 0;
    }
    case WM_LBUTTONDOWN: {
        const POINT point{
            static_cast<short>(LOWORD(lparam)),
            static_cast<short>(HIWORD(lparam))};
        const HoverTarget target = HitTest(point);
        switch (target.kind) {
        case HoverKind::Tab:
            if (filter_callback_ != nullptr && target.index < tab_hit_boxes_.size()) {
                const commonime::CandidateFilter filter = tab_hit_boxes_[target.index].filter;
                filter_callback_(filter_context_, filter);
            }
            return 0;
        case HoverKind::PrevPage:
            if (navigate_callback_ != nullptr) {
                navigate_callback_(navigate_context_, -1, true);
            }
            return 0;
        case HoverKind::NextPage:
            if (navigate_callback_ != nullptr) {
                navigate_callback_(navigate_context_, 1, true);
            }
            return 0;
        case HoverKind::Row: {
            const std::size_t index = PageStart(selected_index_) + target.index;
            if (selection_callback_ != nullptr &&
                target.index < kPageSize &&
                index < candidates_.size()) {
                // Copy before invoking TSF: committing may hide or destroy this window.
                const std::wstring text = candidates_[index].text;
                selection_callback_(selection_context_, index, text);
            }
            return 0;
        }
        case HoverKind::None:
        default:
            return 0;
        }
    }
    case WM_SETTINGCHANGE:
    case WM_THEMECHANGED:
        visual_settings_initialized_ = false;
        RefreshVisualSettings();
        ApplyWindowBorderAttribute();
        if (!candidates_.empty()) {
            ResizeAndPosition(text_rectangle_);
            InvalidateRect(window_, nullptr, FALSE);
        }
        return 0;
    case WM_DPICHANGED: {
        dpi_ = HIWORD(wparam);
        RecreateFonts();
        UNREFERENCED_PARAMETER(lparam);
        ResizeAndPosition(text_rectangle_);
        InvalidateRect(window_, nullptr, FALSE);
        return 0;
    }
    case WM_DESTROY:
        visible_ = false;
        tracking_mouse_ = false;
        if (window_ == window) window_ = nullptr;
        return 0;
    default:
        break;
    }
    return DefWindowProcW(window, message, wparam, lparam);
}

bool CandidateWindow::EnsureWindow(HWND owner) {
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
    window_class.lpszClassName = kCandidateWindowClass;
    if (RegisterClassExW(&window_class) == 0 && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        return false;
    }

    owner_ = owner;
    window_ = CreateWindowExW(
        WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE,
        kCandidateWindowClass, L"CommonIME candidates", WS_POPUP,
        0, 0, 0, 0, owner_, nullptr, g_module_instance, this);
    return window_ != nullptr;
}

bool CandidateWindow::EnsureDirect2D() {
    if (render_ == nullptr) {
        render_ = std::make_unique<RenderResources>();
    }
    if (render_->failed) {
        return false;
    }
    if (render_->d2d_factory == nullptr) {
        if (FAILED(D2D1CreateFactory(
                D2D1_FACTORY_TYPE_SINGLE_THREADED,
                IID_PPV_ARGS(&render_->d2d_factory)))) {
            render_->failed = true;
            return false;
        }
    }
    if (render_->dwrite_factory == nullptr) {
        if (FAILED(DWriteCreateFactory(
                DWRITE_FACTORY_TYPE_SHARED,
                __uuidof(IDWriteFactory),
                reinterpret_cast<IUnknown**>(render_->dwrite_factory.GetAddressOf())))) {
            render_->failed = true;
            return false;
        }
    }
    if (render_->dc_target == nullptr) {
        const D2D1_RENDER_TARGET_PROPERTIES properties = D2D1::RenderTargetProperties(
            D2D1_RENDER_TARGET_TYPE_DEFAULT,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
            96.0f,
            96.0f,
            D2D1_RENDER_TARGET_USAGE_NONE,
            D2D1_FEATURE_LEVEL_DEFAULT);
        if (FAILED(render_->d2d_factory->CreateDCRenderTarget(&properties, &render_->dc_target))) {
            render_->failed = true;
            return false;
        }
        render_->dc_target->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_CLEARTYPE);
        render_->brush.Reset();
    }
    if (render_->brush == nullptr) {
        if (FAILED(render_->dc_target->CreateSolidColorBrush(
                D2D1::ColorF(D2D1::ColorF::Black), &render_->brush))) {
            render_->failed = true;
            return false;
        }
    }
    if (render_->text_format == nullptr) {
        render_->RecreateFormats(dpi_, font_size_);
    }
    return render_->text_format != nullptr && render_->selected_text_format != nullptr;
}

void CandidateWindow::Paint() {
    PAINTSTRUCT paint{};
    HDC paint_dc = BeginPaint(window_, &paint);
    if (paint_dc == nullptr) return;

    RECT client{};
    GetClientRect(window_, &client);
    if (client.right <= 0 || client.bottom <= 0) {
        EndPaint(window_, &paint);
        return;
    }

    UpdateInteractiveLayout(client.right, client.bottom);

    HDC buffer_dc = CreateCompatibleDC(paint_dc);
    HBITMAP buffer_bitmap = nullptr;
    HGDIOBJ old_buffer_bitmap = nullptr;
    if (buffer_dc != nullptr) {
        BITMAPINFO bitmap_info{};
        bitmap_info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bitmap_info.bmiHeader.biWidth = client.right;
        bitmap_info.bmiHeader.biHeight = -client.bottom;
        bitmap_info.bmiHeader.biPlanes = 1;
        bitmap_info.bmiHeader.biBitCount = 32;
        bitmap_info.bmiHeader.biCompression = BI_RGB;
        void* bits = nullptr;
        buffer_bitmap = CreateDIBSection(buffer_dc, &bitmap_info, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (buffer_bitmap != nullptr) {
            old_buffer_bitmap = SelectObject(buffer_dc, buffer_bitmap);
        } else {
            DeleteDC(buffer_dc);
            buffer_dc = nullptr;
        }
    }

    HDC draw_dc = buffer_dc != nullptr ? buffer_dc : paint_dc;
    bool painted = false;
    if (buffer_dc != nullptr) {
        painted = PaintDirect2D(buffer_dc, client);
    }
    if (!painted) {
        PaintGdiFallback(draw_dc, client);
    }

    if (buffer_dc != nullptr) {
        BitBlt(paint_dc, 0, 0, client.right, client.bottom, buffer_dc, 0, 0, SRCCOPY);
        SelectObject(buffer_dc, old_buffer_bitmap);
        DeleteObject(buffer_bitmap);
        DeleteDC(buffer_dc);
    }
    EndPaint(window_, &paint);
}

bool CandidateWindow::PaintDirect2D(HDC target_dc, const RECT& client) {
    if (!EnsureDirect2D()) {
        return false;
    }
    if (FAILED(render_->dc_target->BindDC(target_dc, &client))) {
        return false;
    }

    const FluentPalette palette = BuildFluentPalette(dark_mode_, high_contrast_, accent_color_);
    ID2D1DCRenderTarget* rt = render_->dc_target.Get();
    ID2D1SolidColorBrush* brush = render_->brush.Get();
    IDWriteFactory* dw = render_->dwrite_factory.Get();

    const float pad_x = static_cast<float>(horizontal_padding_);
    const float row_inset_x = ScaleF(5.0f, dpi_);
    const float row_inset_y = ScaleF(2.0f, dpi_);
    const float row_radius = ScaleF(6.0f, dpi_);

    rt->BeginDraw();
    rt->Clear(ToD2DColor(palette.background));

    int content_top = 0;
    if (header_height_ > 0) {
        const D2D1_RECT_F header_rect = D2D1::RectF(
            0.0f, 0.0f, static_cast<float>(client.right), static_cast<float>(header_height_));
        brush->SetColor(ToD2DColor(palette.chrome_background));
        rt->FillRectangle(header_rect, brush);

        int last_tab_right = horizontal_padding_;
        for (std::size_t i = 0; i < tab_hit_boxes_.size(); ++i) {
            const TabHitBox& box = tab_hit_boxes_[i];
            const bool active = box.filter == active_filter_;
            const bool hovered = hover_.kind == HoverKind::Tab && hover_.index == i;
            if (hovered && !active) {
                D2D1_RECT_F pill = ToRectF(box.rect);
                pill.top += ScaleF(4.0f, dpi_);
                pill.bottom -= ScaleF(4.0f, dpi_);
                brush->SetColor(ToD2DColor(palette.hover_background));
                rt->FillRoundedRectangle(
                    D2D1::RoundedRect(pill, ScaleF(5.0f, dpi_), ScaleF(5.0f, dpi_)), brush);
            }
            const std::wstring label = FilterLabel(box.filter, english_ui_);
            brush->SetColor(ToD2DColor(active ? palette.accent : palette.muted_text));
            IDWriteTextFormat* tab_fmt =
                active ? render_->active_tab_format.Get() : render_->tab_format.Get();
            rt->DrawTextW(
                label.c_str(), static_cast<UINT32>(label.size()),
                tab_fmt, ToRectF(box.rect), brush, D2D1_DRAW_TEXT_OPTIONS_CLIP);
            if (active) {
                const float inset = ScaleF(8.0f, dpi_);
                const float bar_h = (std::max)(2.0f, ScaleF(2.5f, dpi_));
                const D2D1_RECT_F indicator = D2D1::RectF(
                    static_cast<float>(box.rect.left) + inset,
                    static_cast<float>(box.rect.bottom) - bar_h - ScaleF(1.0f, dpi_),
                    static_cast<float>(box.rect.right) - inset,
                    static_cast<float>(box.rect.bottom) - ScaleF(1.0f, dpi_));
                brush->SetColor(ToD2DColor(palette.accent));
                rt->FillRoundedRectangle(
                    D2D1::RoundedRect(indicator, bar_h * 0.5f, bar_h * 0.5f), brush);
            }
            last_tab_right = (std::max)(last_tab_right, static_cast<int>(box.rect.right));
        }

        const float hint_left = static_cast<float>(last_tab_right) + ScaleF(6.0f, dpi_);
        const float hint_right = static_cast<float>(client.right) - pad_x;
        if (hint_right - hint_left >= ScaleF(28.0f, dpi_)) {
            const std::wstring hint = L"Tab";
            const float hint_w = MeasureDirectWriteWidth(dw, render_->badge_format.Get(), hint) +
                                 ScaleF(12.0f, dpi_);
            const D2D1_RECT_F keycap = D2D1::RectF(
                hint_right - hint_w,
                ScaleF(7.0f, dpi_),
                hint_right,
                static_cast<float>(header_height_) - ScaleF(7.0f, dpi_));
            brush->SetColor(ToD2DColor(palette.separator));
            rt->DrawRoundedRectangle(
                D2D1::RoundedRect(keycap, ScaleF(4.0f, dpi_), ScaleF(4.0f, dpi_)),
                brush, (std::max)(1.0f, ScaleF(1.0f, dpi_)));
            brush->SetColor(ToD2DColor(palette.subtle_text));
            rt->DrawTextW(
                hint.c_str(), static_cast<UINT32>(hint.size()),
                render_->badge_format.Get(), keycap, brush, D2D1_DRAW_TEXT_OPTIONS_CLIP);
        }

        const float sep_y = static_cast<float>(header_height_) - 0.5f;
        brush->SetColor(ToD2DColor(palette.separator));
        rt->DrawLine(
            D2D1::Point2F(0.0f, sep_y),
            D2D1::Point2F(static_cast<float>(client.right), sep_y),
            brush, 1.0f);
        content_top = header_height_;
    }

    const std::size_t start = PageStart(selected_index_);
    const std::size_t end = (std::min)(candidates_.size(), start + kPageSize);
    for (std::size_t index = start; index < end; ++index) {
        const std::size_t row_offset = index - start;
        const float row_top = static_cast<float>(
            content_top + static_cast<int>(row_offset) * row_height_);
        const float row_bottom = row_top + static_cast<float>(row_height_);

        if (index > start &&
            IsSuggestionCandidate(candidates_[index]) &&
            !IsSuggestionCandidate(candidates_[index - 1])) {
            brush->SetColor(ToD2DColor(palette.separator));
            const float line_y = row_top + 0.5f;
            rt->DrawLine(
                D2D1::Point2F(pad_x, line_y),
                D2D1::Point2F(static_cast<float>(client.right) - pad_x, line_y),
                brush, 1.0f);
        }

        const bool selected = !preview_mode_ && index == selected_index_;
        const bool preview_lead = preview_mode_ && index == start;
        const bool hovered = hover_.kind == HoverKind::Row && hover_.index == row_offset;

        const D2D1_RECT_F pill = D2D1::RectF(
            row_inset_x,
            row_top + row_inset_y,
            static_cast<float>(client.right) - row_inset_x,
            row_bottom - row_inset_y);

        if (selected) {
            brush->SetColor(ToD2DColor(palette.selected_background));
            rt->FillRoundedRectangle(D2D1::RoundedRect(pill, row_radius, row_radius), brush);
            if (!high_contrast_) {
                const float bar_w = (std::max)(3.0f, ScaleF(3.0f, dpi_));
                const float bar_h = (std::min)(ScaleF(16.0f, dpi_), (pill.bottom - pill.top) - ScaleF(8.0f, dpi_));
                const float bar_top = (pill.top + pill.bottom - bar_h) * 0.5f;
                const D2D1_RECT_F bar = D2D1::RectF(
                    pill.left + ScaleF(1.0f, dpi_),
                    bar_top,
                    pill.left + ScaleF(1.0f, dpi_) + bar_w,
                    bar_top + bar_h);
                brush->SetColor(ToD2DColor(palette.accent));
                rt->FillRoundedRectangle(D2D1::RoundedRect(bar, bar_w * 0.5f, bar_w * 0.5f), brush);
            }
        } else if (hovered) {
            brush->SetColor(ToD2DColor(palette.hover_background));
            rt->FillRoundedRectangle(D2D1::RoundedRect(pill, row_radius, row_radius), brush);
        } else if (preview_lead) {
            brush->SetColor(ToD2DColor(palette.preview_background));
            rt->FillRoundedRectangle(D2D1::RoundedRect(pill, row_radius, row_radius), brush);
            if (high_contrast_) {
                brush->SetColor(ToD2DColor(palette.preview_bar));
                rt->DrawRoundedRectangle(D2D1::RoundedRect(pill, row_radius, row_radius), brush, 1.0f);
            } else {
                const float bar_w = (std::max)(2.0f, ScaleF(2.0f, dpi_));
                const float bar_h = (std::min)(ScaleF(14.0f, dpi_), (pill.bottom - pill.top) - ScaleF(10.0f, dpi_));
                const float bar_top = (pill.top + pill.bottom - bar_h) * 0.5f;
                const D2D1_RECT_F bar = D2D1::RectF(
                    pill.left + ScaleF(1.0f, dpi_),
                    bar_top,
                    pill.left + ScaleF(1.0f, dpi_) + bar_w,
                    bar_top + bar_h);
                brush->SetColor(ToD2DColor(palette.preview_bar));
                rt->FillRoundedRectangle(D2D1::RoundedRect(bar, bar_w * 0.5f, bar_w * 0.5f), brush);
            }
        }

        float text_left = pad_x + ScaleF(2.0f, dpi_);
        float text_right = static_cast<float>(client.right) - pad_x;

        if (show_number_shortcuts_) {
            const std::wstring number = std::to_wstring(row_offset + 1);
            const float num_w = ScaleF(20.0f, dpi_);
            const D2D1_RECT_F num_rect = D2D1::RectF(text_left, row_top, text_left + num_w, row_bottom);
            const COLORREF num_color = selected
                                           ? (high_contrast_ ? palette.selected_text : palette.accent)
                                           : palette.subtle_text;
            brush->SetColor(ToD2DColor(num_color));
            rt->DrawTextW(
                number.c_str(), static_cast<UINT32>(number.size()),
                render_->number_format.Get(), num_rect, brush, D2D1_DRAW_TEXT_OPTIONS_CLIP);
            text_left += num_w + ScaleF(6.0f, dpi_);
        }

        const BadgeInfo badge = CandidateBadgeInfo(candidates_[index], english_ui_);
        if (badge.label[0] != L'\0') {
            const std::wstring badge_text = badge.label;
            const float badge_text_w = MeasureDirectWriteWidth(
                dw, render_->badge_format.Get(), badge_text);
            const float badge_w = badge_text_w + ScaleF(12.0f, dpi_);
            const float badge_h = ScaleF(18.0f, dpi_);
            const float badge_top = (row_top + row_bottom - badge_h) * 0.5f;
            const D2D1_RECT_F badge_rect = D2D1::RectF(
                text_right - badge_w,
                badge_top,
                text_right,
                badge_top + badge_h);
            const BadgeColors badge_colors = ResolveBadgeColors(
                badge.tone, palette, dark_mode_, high_contrast_, selected);
            const float badge_radius = ScaleF(4.0f, dpi_);
            brush->SetColor(ToD2DColor(badge_colors.background));
            rt->FillRoundedRectangle(
                D2D1::RoundedRect(badge_rect, badge_radius, badge_radius), brush);
            brush->SetColor(ToD2DColor(badge_colors.text));
            rt->DrawTextW(
                badge_text.c_str(), static_cast<UINT32>(badge_text.size()),
                render_->badge_format.Get(), badge_rect, brush, D2D1_DRAW_TEXT_OPTIONS_CLIP);
            text_right = badge_rect.left - ScaleF(8.0f, dpi_);
        }

        const std::wstring& primary = candidates_[index].text;
        const std::wstring annotation = CandidateAnnotation(candidates_[index]);
        IDWriteTextFormat* primary_fmt =
            selected ? render_->selected_text_format.Get() : render_->text_format.Get();
        const COLORREF primary_color = selected ? palette.selected_text : palette.text;

        if (!annotation.empty() && text_right > text_left) {
            const float primary_w = MeasureDirectWriteWidth(dw, primary_fmt, primary);
            const float gap = ScaleF(8.0f, dpi_);
            const float annotation_min_w = ScaleF(36.0f, dpi_);
            const float available = text_right - text_left;
            const float primary_box_w = (std::min)(
                primary_w + ScaleF(2.0f, dpi_),
                (std::max)(ScaleF(40.0f, dpi_), available - annotation_min_w - gap));
            const D2D1_RECT_F primary_rect = D2D1::RectF(
                text_left, row_top, (std::min)(text_right, text_left + primary_box_w), row_bottom);
            brush->SetColor(ToD2DColor(primary_color));
            rt->DrawTextW(
                primary.c_str(), static_cast<UINT32>(primary.size()),
                primary_fmt, primary_rect, brush, D2D1_DRAW_TEXT_OPTIONS_CLIP);

            const float ann_left = primary_rect.right + gap;
            if (text_right - ann_left >= ScaleF(16.0f, dpi_)) {
                const D2D1_RECT_F ann_rect = D2D1::RectF(ann_left, row_top, text_right, row_bottom);
                const COLORREF ann_color =
                    selected && high_contrast_ ? palette.selected_text : palette.muted_text;
                brush->SetColor(ToD2DColor(ann_color));
                rt->DrawTextW(
                    annotation.c_str(), static_cast<UINT32>(annotation.size()),
                    render_->annotation_format.Get(), ann_rect, brush, D2D1_DRAW_TEXT_OPTIONS_CLIP);
            }
        } else if (text_right > text_left) {
            const D2D1_RECT_F primary_rect = D2D1::RectF(text_left, row_top, text_right, row_bottom);
            brush->SetColor(ToD2DColor(primary_color));
            rt->DrawTextW(
                primary.c_str(), static_cast<UINT32>(primary.size()),
                primary_fmt, primary_rect, brush, D2D1_DRAW_TEXT_OPTIONS_CLIP);
        }
    }

    if (footer_height_ > 0) {
        const float footer_top = static_cast<float>(client.bottom - footer_height_);
        const D2D1_RECT_F footer_rect = D2D1::RectF(
            0.0f, footer_top, static_cast<float>(client.right), static_cast<float>(client.bottom));
        brush->SetColor(ToD2DColor(palette.chrome_background));
        rt->FillRectangle(footer_rect, brush);

        brush->SetColor(ToD2DColor(palette.separator));
        rt->DrawLine(
            D2D1::Point2F(0.0f, footer_top + 0.5f),
            D2D1::Point2F(static_cast<float>(client.right), footer_top + 0.5f),
            brush, 1.0f);

        const std::size_t page_count = PageCount(candidates_.size());
        float left_max = static_cast<float>(client.right) - pad_x;
        if (page_count > 1) {
            left_max = static_cast<float>(prev_page_rect_.left) - ScaleF(8.0f, dpi_);
            const float btn_radius = ScaleF(4.0f, dpi_);
            if (hover_.kind == HoverKind::PrevPage) {
                brush->SetColor(ToD2DColor(palette.hover_background));
                rt->FillRoundedRectangle(
                    D2D1::RoundedRect(ToRectF(prev_page_rect_), btn_radius, btn_radius), brush);
            }
            if (hover_.kind == HoverKind::NextPage) {
                brush->SetColor(ToD2DColor(palette.hover_background));
                rt->FillRoundedRectangle(
                    D2D1::RoundedRect(ToRectF(next_page_rect_), btn_radius, btn_radius), brush);
            }
            brush->SetColor(ToD2DColor(
                hover_.kind == HoverKind::PrevPage ? palette.text : palette.muted_text));
            rt->DrawTextW(
                L"‹", 1, render_->pager_format.Get(),
                ToRectF(prev_page_rect_), brush, D2D1_DRAW_TEXT_OPTIONS_CLIP);

            const std::size_t page = selected_index_ / kPageSize + 1;
            const std::wstring page_text =
                std::to_wstring(page) + L" / " + std::to_wstring(page_count);
            const D2D1_RECT_F page_rect = D2D1::RectF(
                static_cast<float>(prev_page_rect_.right),
                footer_top,
                static_cast<float>(next_page_rect_.left),
                static_cast<float>(client.bottom));
            brush->SetColor(ToD2DColor(palette.muted_text));
            rt->DrawTextW(
                page_text.c_str(), static_cast<UINT32>(page_text.size()),
                render_->pager_format.Get(), page_rect, brush, D2D1_DRAW_TEXT_OPTIONS_CLIP);

            brush->SetColor(ToD2DColor(
                hover_.kind == HoverKind::NextPage ? palette.text : palette.muted_text));
            rt->DrawTextW(
                L"›", 1, render_->pager_format.Get(),
                ToRectF(next_page_rect_), brush, D2D1_DRAW_TEXT_OPTIONS_CLIP);
        }

        const std::wstring left_label = FooterLeftLabel(
            preview_mode_, show_number_shortcuts_, candidates_.size(),
            active_segment_index_, segment_count_, english_ui_);
        if (!left_label.empty() && left_max > pad_x) {
            const D2D1_RECT_F left_rect = D2D1::RectF(
                pad_x, footer_top, left_max, static_cast<float>(client.bottom));
            brush->SetColor(ToD2DColor(palette.muted_text));
            rt->DrawTextW(
                left_label.c_str(), static_cast<UINT32>(left_label.size()),
                render_->footer_format.Get(), left_rect, brush, D2D1_DRAW_TEXT_OPTIONS_CLIP);
        }
    }

    if (!dwm_border_supported_ || high_contrast_) {
        brush->SetColor(ToD2DColor(palette.border));
        rt->DrawRectangle(
            D2D1::RectF(
                0.5f, 0.5f,
                static_cast<float>(client.right) - 0.5f,
                static_cast<float>(client.bottom) - 0.5f),
            brush, 1.0f);
    }

    const HRESULT end_result = rt->EndDraw();
    if (end_result == D2DERR_RECREATE_TARGET) {
        render_->dc_target.Reset();
        render_->brush.Reset();
        return false;
    }
    return SUCCEEDED(end_result);
}

void CandidateWindow::PaintGdiFallback(HDC device_context, const RECT& client) {
    const FluentPalette palette = BuildFluentPalette(dark_mode_, high_contrast_, accent_color_);
    FillSolid(device_context, client, palette.background);
    const HGDIOBJ old_font = SelectObject(
        device_context, font_ != nullptr ? font_ : GetStockObject(DEFAULT_GUI_FONT));
    SetBkMode(device_context, TRANSPARENT);

    int content_top = 0;
    if (header_height_ > 0) {
        RECT header{0, 0, client.right, header_height_};
        FillSolid(device_context, header, palette.chrome_background);
        for (std::size_t i = 0; i < tab_hit_boxes_.size(); ++i) {
            const TabHitBox& box = tab_hit_boxes_[i];
            const bool active = box.filter == active_filter_;
            const std::wstring label = FilterLabel(box.filter, english_ui_);
            SetTextColor(device_context, active ? palette.accent : palette.muted_text);
            RECT tab = box.rect;
            DrawTextW(
                device_context, label.c_str(), static_cast<int>(label.size()), &tab,
                DT_CENTER | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
            if (active) {
                RECT underline{tab.left + Scale(6, dpi_), tab.bottom - Scale(2, dpi_),
                               tab.right - Scale(6, dpi_), tab.bottom};
                FillSolid(device_context, underline, palette.accent);
            }
        }
        content_top = header_height_;
    }

    const std::size_t start = PageStart(selected_index_);
    const std::size_t end = (std::min)(candidates_.size(), start + kPageSize);
    for (std::size_t index = start; index < end; ++index) {
        const std::size_t row_offset = index - start;
        RECT row{
            0,
            content_top + static_cast<LONG>(row_offset * static_cast<std::size_t>(row_height_)),
            client.right,
            content_top + static_cast<LONG>((row_offset + 1) * static_cast<std::size_t>(row_height_))};
        const bool selected = !preview_mode_ && index == selected_index_;
        const bool preview_lead = preview_mode_ && index == start;
        const bool hovered = hover_.kind == HoverKind::Row && hover_.index == row_offset;

        RECT highlight = row;
        InflateRect(&highlight, -Scale(5, dpi_), -Scale(2, dpi_));
        if (selected) {
            FillSolid(device_context, highlight, palette.selected_background);
            if (!high_contrast_) {
                RECT bar{highlight.left, highlight.top + Scale(5, dpi_),
                         highlight.left + (std::max)(3, Scale(3, dpi_)), highlight.bottom - Scale(5, dpi_)};
                FillSolid(device_context, bar, palette.accent);
            }
        } else if (hovered) {
            FillSolid(device_context, highlight, palette.hover_background);
        } else if (preview_lead) {
            FillSolid(device_context, highlight, palette.preview_background);
            if (high_contrast_) {
                FrameSolid(device_context, highlight, palette.preview_bar);
            } else {
                RECT bar{highlight.left, highlight.top + Scale(6, dpi_),
                         highlight.left + (std::max)(2, Scale(2, dpi_)), highlight.bottom - Scale(6, dpi_)};
                FillSolid(device_context, bar, palette.preview_bar);
            }
        }

        RECT text_rectangle = row;
        text_rectangle.left += horizontal_padding_ + Scale(2, dpi_);
        text_rectangle.right -= horizontal_padding_;
        if (show_number_shortcuts_) {
            const std::wstring number = std::to_wstring(row_offset + 1);
            RECT number_rectangle = text_rectangle;
            number_rectangle.right = number_rectangle.left + Scale(20, dpi_);
            SetTextColor(
                device_context,
                selected ? (high_contrast_ ? palette.selected_text : palette.accent) : palette.subtle_text);
            DrawTextW(
                device_context, number.c_str(), static_cast<int>(number.size()), &number_rectangle,
                DT_CENTER | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
            text_rectangle.left = number_rectangle.right + Scale(6, dpi_);
        }

        const BadgeInfo badge = CandidateBadgeInfo(candidates_[index], english_ui_);
        if (badge.label[0] != L'\0') {
            const HGDIOBJ old_small_font = SelectObject(
                device_context, small_font_ != nullptr ? small_font_ : old_font);
            const std::wstring badge_text = badge.label;
            SIZE extent{};
            GetTextExtentPoint32W(
                device_context, badge_text.c_str(), static_cast<int>(badge_text.size()), &extent);
            RECT badge_rectangle{
                text_rectangle.right - extent.cx - Scale(12, dpi_), row.top + Scale(7, dpi_),
                text_rectangle.right, row.bottom - Scale(7, dpi_)};
            const BadgeColors badge_colors = ResolveBadgeColors(
                badge.tone, palette, dark_mode_, high_contrast_, selected);
            FillSolid(device_context, badge_rectangle, badge_colors.background);
            SetTextColor(device_context, badge_colors.text);
            DrawTextW(
                device_context, badge_text.c_str(), static_cast<int>(badge_text.size()), &badge_rectangle,
                DT_CENTER | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
            SelectObject(device_context, old_small_font);
            text_rectangle.right = badge_rectangle.left - Scale(8, dpi_);
        }

        if (selected && bold_font_ != nullptr) {
            SelectObject(device_context, bold_font_);
        }
        SetTextColor(device_context, selected ? palette.selected_text : palette.text);
        const std::wstring annotation = CandidateAnnotation(candidates_[index]);
        const std::wstring label = annotation.empty()
                                       ? candidates_[index].text
                                       : candidates_[index].text + L"  " + annotation;
        DrawTextW(
            device_context, label.c_str(), static_cast<int>(label.size()), &text_rectangle,
            DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
        if (selected && font_ != nullptr) {
            SelectObject(device_context, font_);
        }
    }

    if (footer_height_ > 0) {
        RECT footer{0, client.bottom - footer_height_, client.right, client.bottom};
        FillSolid(device_context, footer, palette.chrome_background);
        const std::wstring left_label = FooterLeftLabel(
            preview_mode_, show_number_shortcuts_, candidates_.size(),
            active_segment_index_, segment_count_, english_ui_);
        if (!left_label.empty()) {
            RECT left = footer;
            left.left += horizontal_padding_;
            left.right -= horizontal_padding_;
            SetTextColor(device_context, palette.muted_text);
            DrawTextW(
                device_context, left_label.c_str(), static_cast<int>(left_label.size()), &left,
                DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
        }
        const std::size_t page_count = PageCount(candidates_.size());
        if (page_count > 1) {
            const std::size_t page = selected_index_ / kPageSize + 1;
            const std::wstring pager =
                L"‹  " + std::to_wstring(page) + L" / " + std::to_wstring(page_count) + L"  ›";
            RECT right = footer;
            right.right -= horizontal_padding_;
            SetTextColor(device_context, palette.muted_text);
            DrawTextW(
                device_context, pager.c_str(), static_cast<int>(pager.size()), &right,
                DT_RIGHT | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
        }
    }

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
    SelectObject(device_context, old_font);
}

bool CandidateWindow::HasFooter() const noexcept {
    return preview_mode_ || segment_count_ > 1 || candidates_.size() > kPageSize;
}

void CandidateWindow::UpdateInteractiveLayout(int client_width, int client_height) {
    tab_hit_boxes_.clear();
    prev_page_rect_ = {};
    next_page_rect_ = {};

    if (header_height_ > 0 && available_filters_.size() > 1) {
        HDC dc = GetDC(window_);
        const HGDIOBJ old_font = dc != nullptr
                                     ? SelectObject(dc, small_font_ != nullptr ? small_font_ : GetStockObject(DEFAULT_GUI_FONT))
                                     : nullptr;
        int x = horizontal_padding_ - Scale(4, dpi_);
        for (commonime::CandidateFilter filter : available_filters_) {
            const std::wstring label = FilterLabel(filter, english_ui_);
            int label_width = Scale(36, dpi_);
            if (EnsureDirect2D() && render_->active_tab_format != nullptr) {
                label_width = static_cast<int>(std::ceil(MeasureDirectWriteWidth(
                    render_->dwrite_factory.Get(), render_->active_tab_format.Get(), label)));
            } else if (dc != nullptr) {
                SIZE extent{};
                if (GetTextExtentPoint32W(dc, label.c_str(), static_cast<int>(label.size()), &extent)) {
                    label_width = extent.cx;
                }
            }
            const int tab_width = label_width + Scale(18, dpi_);
            tab_hit_boxes_.push_back({filter, RECT{x, 0, x + tab_width, header_height_}});
            x += tab_width + Scale(2, dpi_);
        }
        if (dc != nullptr) {
            SelectObject(dc, old_font);
            ReleaseDC(window_, dc);
        }
    }

    if (footer_height_ > 0 && PageCount(candidates_.size()) > 1) {
        const int footer_top = client_height - footer_height_;
        const int button_w = Scale(22, dpi_);
        const int button_pad_y = Scale(4, dpi_);
        const std::size_t page_count = PageCount(candidates_.size());
        const std::wstring sample =
            std::to_wstring(page_count) + L" / " + std::to_wstring(page_count);
        int text_w = Scale(38, dpi_);
        if (EnsureDirect2D() && render_->pager_format != nullptr) {
            text_w = (std::max)(
                text_w,
                static_cast<int>(std::ceil(MeasureDirectWriteWidth(
                    render_->dwrite_factory.Get(), render_->pager_format.Get(), sample))) +
                    Scale(10, dpi_));
        }
        const int right_edge = client_width - horizontal_padding_ + Scale(4, dpi_);
        next_page_rect_ = RECT{
            right_edge - button_w,
            footer_top + button_pad_y,
            right_edge,
            client_height - button_pad_y};
        prev_page_rect_ = RECT{
            next_page_rect_.left - text_w - button_w,
            footer_top + button_pad_y,
            next_page_rect_.left - text_w,
            client_height - button_pad_y};
    }
}

void CandidateWindow::ResizeAndPosition(RECT text_rectangle) {
    HDC device_context = GetDC(window_);
    const HGDIOBJ old_font = SelectObject(
        device_context, font_ != nullptr ? font_ : GetStockObject(DEFAULT_GUI_FONT));
    TEXTMETRICW text_metrics{};
    GetTextMetricsW(device_context, &text_metrics);
    row_height_ = (std::max)(
        Scale(34, dpi_), static_cast<int>(text_metrics.tmHeight + Scale(14, dpi_)));
    horizontal_padding_ = Scale(12, dpi_);
    header_height_ = available_filters_.size() > 1 ? Scale(32, dpi_) : 0;
    footer_height_ = HasFooter() ? Scale(28, dpi_) : 0;

    const bool has_d2d = EnsureDirect2D();
    const std::size_t start = PageStart(selected_index_);
    const std::size_t end = (std::min)(candidates_.size(), start + kPageSize);
    int content_width = Scale(204, dpi_);
    for (std::size_t index = start; index < end; ++index) {
        int row_width = Scale(4, dpi_);
        if (has_d2d) {
            row_width += static_cast<int>(std::ceil(MeasureDirectWriteWidth(
                render_->dwrite_factory.Get(),
                render_->selected_text_format.Get(),
                candidates_[index].text)));
            const std::wstring annotation = CandidateAnnotation(candidates_[index]);
            if (!annotation.empty()) {
                row_width += Scale(8, dpi_) + static_cast<int>(std::ceil(MeasureDirectWriteWidth(
                                                  render_->dwrite_factory.Get(),
                                                  render_->annotation_format.Get(),
                                                  annotation)));
            }
            const BadgeInfo badge = CandidateBadgeInfo(candidates_[index], english_ui_);
            if (badge.label[0] != L'\0') {
                row_width += Scale(20, dpi_) + static_cast<int>(std::ceil(MeasureDirectWriteWidth(
                                                   render_->dwrite_factory.Get(),
                                                   render_->badge_format.Get(),
                                                   badge.label)));
            }
        } else {
            SIZE extent{};
            const std::wstring annotation = CandidateAnnotation(candidates_[index]);
            const std::wstring label = annotation.empty()
                                           ? candidates_[index].text
                                           : candidates_[index].text + L"  " + annotation;
            GetTextExtentPoint32W(
                device_context, label.c_str(), static_cast<int>(label.size()), &extent);
            row_width += extent.cx;
            if (CandidateBadgeInfo(candidates_[index], english_ui_).label[0] != L'\0') {
                row_width += Scale(56, dpi_);
            }
        }
        if (show_number_shortcuts_) row_width += Scale(28, dpi_);
        content_width = (std::max)(content_width, row_width);
    }

    if (footer_height_ > 0) {
        int footer_width = 0;
        const std::wstring left_label = FooterLeftLabel(
            preview_mode_, show_number_shortcuts_, candidates_.size(),
            active_segment_index_, segment_count_, english_ui_);
        if (!left_label.empty()) {
            if (has_d2d) {
                footer_width += static_cast<int>(std::ceil(MeasureDirectWriteWidth(
                    render_->dwrite_factory.Get(), render_->footer_format.Get(), left_label)));
            } else {
                SIZE extent{};
                GetTextExtentPoint32W(
                    device_context, left_label.c_str(), static_cast<int>(left_label.size()), &extent);
                footer_width += extent.cx;
            }
        }
        if (PageCount(candidates_.size()) > 1) {
            if (footer_width > 0) footer_width += Scale(16, dpi_);
            footer_width += Scale(92, dpi_);
        }
        content_width = (std::max)(content_width, footer_width);
    }

    if (header_height_ > 0) {
        int header_width = Scale(46, dpi_);
        for (commonime::CandidateFilter filter : available_filters_) {
            const std::wstring label = FilterLabel(filter, english_ui_);
            int label_w = Scale(36, dpi_);
            if (has_d2d) {
                label_w = static_cast<int>(std::ceil(MeasureDirectWriteWidth(
                    render_->dwrite_factory.Get(), render_->active_tab_format.Get(), label)));
            } else {
                SIZE extent{};
                GetTextExtentPoint32W(
                    device_context, label.c_str(), static_cast<int>(label.size()), &extent);
                label_w = extent.cx;
            }
            header_width += label_w + Scale(20, dpi_);
        }
        content_width = (std::max)(content_width, header_width);
    }

    SelectObject(device_context, old_font);
    ReleaseDC(window_, device_context);

    const int visible_rows = static_cast<int>(end - start);
    const int desired_width = content_width + horizontal_padding_ * 2;
    const int width = StabilizeCandidateWindowWidth(
        desired_width,
        sticky_width_,
        Scale(228, dpi_),
        Scale(680, dpi_),
        Scale(140, dpi_));
    sticky_width_ = width;
    const int height = header_height_ + visible_rows * row_height_ + footer_height_;

    UpdateInteractiveLayout(width, height);

    HMONITOR monitor = MonitorFromRect(&text_rectangle, MONITOR_DEFAULTTONEAREST);
    MONITORINFO monitor_info{};
    monitor_info.cbSize = sizeof(monitor_info);
    GetMonitorInfoW(monitor, &monitor_info);
    const CandidateWindowPlacement placement = CalculateCandidateWindowPlacement(
        text_rectangle,
        SIZE{width, height},
        monitor_info.rcWork,
        Scale(6, dpi_),
        last_placed_above_);
    last_placed_above_ = placement.placed_above;
    SetWindowPos(
        window_, HWND_TOPMOST, placement.origin.x, placement.origin.y, width, height,
        SWP_NOACTIVATE | SWP_SHOWWINDOW);
}

void CandidateWindow::RefreshVisualSettings() {
    const UINT new_dpi = owner_ != nullptr ? GetDpiForWindow(owner_) : GetDpiForWindow(window_);
    if (new_dpi != 0 && new_dpi != dpi_) {
        dpi_ = new_dpi;
        sticky_width_ = 0;
        RecreateFonts();
    } else if (font_ == nullptr || bold_font_ == nullptr || small_font_ == nullptr) {
        RecreateFonts();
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

void CandidateWindow::ApplyWindowBorderAttribute() {
    if (window_ == nullptr) {
        return;
    }
    const FluentPalette palette = BuildFluentPalette(dark_mode_, high_contrast_, accent_color_);
    const COLORREF border_color = palette.border;
    dwm_border_supported_ = SUCCEEDED(
        DwmSetWindowAttribute(window_, kWindowBorderColor, &border_color, sizeof(border_color)));
}

void CandidateWindow::RecreateFonts() {
    if (font_ != nullptr) {
        DeleteObject(font_);
        font_ = nullptr;
    }
    if (bold_font_ != nullptr) {
        DeleteObject(bold_font_);
        bold_font_ = nullptr;
    }
    if (small_font_ != nullptr) {
        DeleteObject(small_font_);
        small_font_ = nullptr;
    }
    font_ = CreateFontW(
        -Scale(font_size_, dpi_), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
        OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
        DEFAULT_PITCH | FF_DONTCARE, L"Yu Gothic UI");
    bold_font_ = CreateFontW(
        -Scale(font_size_, dpi_), 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
        OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
        DEFAULT_PITCH | FF_DONTCARE, L"Yu Gothic UI");
    small_font_ = CreateFontW(
        -Scale(11, dpi_), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
        OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
        DEFAULT_PITCH | FF_DONTCARE, L"Yu Gothic UI");
    if (render_ != nullptr && render_->dwrite_factory != nullptr) {
        render_->RecreateFormats(dpi_, font_size_);
    }
}

CandidateWindow::HoverTarget CandidateWindow::HitTest(POINT point) const noexcept {
    if (window_ == nullptr || candidates_.empty()) {
        return {};
    }
    RECT client{};
    GetClientRect(window_, &client);
    if (!PtInRect(&client, point)) {
        return {};
    }
    if (header_height_ > 0 && point.y < header_height_) {
        for (std::size_t i = 0; i < tab_hit_boxes_.size(); ++i) {
            if (PtInRect(&tab_hit_boxes_[i].rect, point)) {
                return {HoverKind::Tab, i};
            }
        }
        return {};
    }
    if (footer_height_ > 0 && point.y >= client.bottom - footer_height_) {
        if (PtInRect(&prev_page_rect_, point)) {
            return {HoverKind::PrevPage, 0};
        }
        if (PtInRect(&next_page_rect_, point)) {
            return {HoverKind::NextPage, 0};
        }
        return {};
    }
    if (row_height_ <= 0 || point.y < header_height_) {
        return {};
    }
    const std::size_t row = static_cast<std::size_t>((point.y - header_height_) / row_height_);
    const std::size_t index = PageStart(selected_index_) + row;
    if (row < kPageSize && index < candidates_.size()) {
        return {HoverKind::Row, row};
    }
    return {};
}

void CandidateWindow::UpdateHover(POINT point) {
    const HoverTarget next = HitTest(point);
    if (next == hover_) {
        return;
    }
    hover_ = next;
    if (window_ != nullptr) {
        InvalidateRect(window_, nullptr, FALSE);
    }
}

void CandidateWindow::ClearHover() {
    if (hover_.kind == HoverKind::None) {
        return;
    }
    hover_ = {};
    if (window_ != nullptr) {
        InvalidateRect(window_, nullptr, FALSE);
    }
}

}  // namespace commonime::tsf
