#pragma once

#include <Windows.h>

#include <algorithm>
#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "KanaKanjiConverter.h"

namespace commonime::tsf {

struct CandidateWindowPlacement final {
    POINT origin{};
    bool placed_above = false;
};

[[nodiscard]] constexpr CandidateWindowPlacement CalculateCandidateWindowPlacement(
    RECT text_rectangle,
    SIZE window_size,
    RECT work_area,
    LONG gap,
    std::optional<bool> prefer_above = std::nullopt) noexcept {
    // Placement above must use the composition top, not the below anchor,
    // so the candidate window cannot cover the text currently being edited.
    LONG x = text_rectangle.left;
    if (x + window_size.cx > work_area.right) x = work_area.right - window_size.cx;
    if (x < work_area.left) x = work_area.left;

    const LONG below = text_rectangle.bottom + gap;
    const LONG above = text_rectangle.top - window_size.cy - gap;
    const bool fits_below = below + window_size.cy <= work_area.bottom;
    const bool fits_above = above >= work_area.top;

    LONG y = below;
    bool placed_above = false;
    if (prefer_above.has_value() && *prefer_above && fits_above) {
        y = above;
        placed_above = true;
    } else if (prefer_above.has_value() && !*prefer_above && fits_below) {
        y = below;
        placed_above = false;
    } else if (fits_below) {
        y = below;
        placed_above = false;
    } else if (fits_above) {
        y = above;
        placed_above = true;
    } else {
        const LONG space_below = work_area.bottom - below;
        const LONG space_above = text_rectangle.top - gap - work_area.top;
        if (space_above >= space_below) {
            y = work_area.top;
            placed_above = true;
        } else {
            y = work_area.bottom - window_size.cy;
            placed_above = false;
        }
    }
    if (y < work_area.top) y = work_area.top;
    return CandidateWindowPlacement{POINT{x, y}, placed_above};
}

[[nodiscard]] constexpr POINT CalculateCandidateWindowOrigin(
    RECT text_rectangle,
    SIZE window_size,
    RECT work_area,
    LONG gap) noexcept {
    return CalculateCandidateWindowPlacement(text_rectangle, window_size, work_area, gap).origin;
}

[[nodiscard]] constexpr int StabilizeCandidateWindowWidth(
    int desired_width,
    int previous_width,
    int min_width,
    int max_width,
    int shrink_threshold) noexcept {
    const int clamped_desired = (std::clamp)(desired_width, min_width, max_width);
    if (previous_width <= 0 || clamped_desired >= previous_width) {
        return clamped_desired;
    }
    const int clamped_previous = (std::clamp)(previous_width, min_width, max_width);
    if (clamped_previous - clamped_desired <= shrink_threshold) {
        return clamped_previous;
    }
    return clamped_desired;
}

class CandidateWindow final {
public:
    CandidateWindow();
    ~CandidateWindow();

    CandidateWindow(const CandidateWindow&) = delete;
    CandidateWindow& operator=(const CandidateWindow&) = delete;

    void Show(
        HWND owner,
        RECT text_rectangle,
        const std::vector<commonime::ConversionCandidate>& candidates,
        std::size_t selected_index,
        std::size_t active_segment_index,
        std::size_t segment_count,
        bool show_number_shortcuts,
        commonime::CandidateFilter active_filter = commonime::CandidateFilter::All,
        std::vector<commonime::CandidateFilter> available_filters = {},
        bool preview_mode = false);
    void Hide();
    void SetFontSize(int size);
    void SetEnglishUi(bool english_ui) noexcept { english_ui_ = english_ui; }

    using SelectionCallback = void (*)(void*, std::size_t, const std::wstring&);
    using FilterCallback = void (*)(void*, commonime::CandidateFilter);
    using NavigateCallback = void (*)(void*, int delta, bool by_page);

    void SetSelectionCallback(SelectionCallback callback, void* context) noexcept {
        selection_callback_ = callback;
        selection_context_ = context;
    }
    void SetFilterCallback(FilterCallback callback, void* context) noexcept {
        filter_callback_ = callback;
        filter_context_ = context;
    }
    void SetNavigateCallback(NavigateCallback callback, void* context) noexcept {
        navigate_callback_ = callback;
        navigate_context_ = context;
    }

    static constexpr std::size_t kPageSize = 8;

private:
    struct RenderResources;

    enum class HoverKind {
        None,
        Row,
        Tab,
        PrevPage,
        NextPage,
    };

    struct HoverTarget final {
        HoverKind kind = HoverKind::None;
        std::size_t index = 0;
        bool operator==(const HoverTarget&) const = default;
    };

    struct TabHitBox final {
        commonime::CandidateFilter filter = commonime::CandidateFilter::All;
        RECT rect{};
    };

    static LRESULT CALLBACK WindowProcedure(HWND window, UINT message, WPARAM wparam, LPARAM lparam);
    LRESULT HandleMessage(HWND window, UINT message, WPARAM wparam, LPARAM lparam);
    bool EnsureWindow(HWND owner);
    bool EnsureDirect2D();
    void Paint();
    bool PaintDirect2D(HDC target_dc, const RECT& client);
    void PaintGdiFallback(HDC device_context, const RECT& client);
    void ResizeAndPosition(RECT text_rectangle);
    void UpdateInteractiveLayout(int client_width, int client_height);
    void RefreshVisualSettings();
    void ApplyWindowBorderAttribute();
    void RecreateFonts();
    [[nodiscard]] HoverTarget HitTest(POINT point) const noexcept;
    void UpdateHover(POINT point);
    void ClearHover();
    [[nodiscard]] bool HasFooter() const noexcept;

    HWND window_ = nullptr;
    SelectionCallback selection_callback_ = nullptr;
    void* selection_context_ = nullptr;
    FilterCallback filter_callback_ = nullptr;
    void* filter_context_ = nullptr;
    NavigateCallback navigate_callback_ = nullptr;
    void* navigate_context_ = nullptr;
    HWND owner_ = nullptr;
    std::vector<commonime::ConversionCandidate> candidates_;
    std::vector<commonime::CandidateFilter> available_filters_;
    std::vector<TabHitBox> tab_hit_boxes_;
    RECT prev_page_rect_{};
    RECT next_page_rect_{};
    std::size_t selected_index_ = 0;
    std::size_t active_segment_index_ = 0;
    std::size_t segment_count_ = 0;
    commonime::CandidateFilter active_filter_ = commonime::CandidateFilter::All;
    RECT text_rectangle_{};
    UINT dpi_ = 96;
    HFONT font_ = nullptr;
    HFONT bold_font_ = nullptr;
    HFONT small_font_ = nullptr;
    std::unique_ptr<RenderResources> render_;
    HoverTarget hover_{};
    std::optional<bool> last_placed_above_;
    int sticky_width_ = 0;
    int wheel_delta_accumulator_ = 0;
    COLORREF accent_color_ = RGB(0, 103, 192);
    bool visible_ = false;
    bool tracking_mouse_ = false;
    bool show_number_shortcuts_ = false;
    bool preview_mode_ = false;
    bool dark_mode_ = false;
    bool high_contrast_ = false;
    bool english_ui_ = false;
    bool visual_settings_initialized_ = false;
    bool dwm_border_supported_ = false;
    int row_height_ = 34;
    int font_size_ = 15;
    int header_height_ = 0;
    int footer_height_ = 0;
    int horizontal_padding_ = 12;
};

}  // namespace commonime::tsf
