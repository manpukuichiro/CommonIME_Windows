#include "CandidateWindow.h"
#include "Module.h"
#include <cassert>
#include <fstream>
#include <iostream>
#include <string>

namespace commonime::tsf {
HINSTANCE g_module_instance = GetModuleHandleW(nullptr);
std::atomic<long> g_object_count{0}, g_server_lock_count{0};
}
struct Selection { int calls = 0; std::size_t index = 0; std::wstring text; };
struct FilterEvent { int calls = 0; commonime::CandidateFilter filter = commonime::CandidateFilter::All; };
struct NavEvent { int calls = 0; int delta = 0; bool by_page = false; };
void Selected(void* context, std::size_t index, const std::wstring& text) {
    auto& selection = *static_cast<Selection*>(context);
    ++selection.calls; selection.index = index; selection.text = text;
}
void FilterSelected(void* context, commonime::CandidateFilter filter) {
    auto& event = *static_cast<FilterEvent*>(context);
    ++event.calls; event.filter = filter;
}
void Navigated(void* context, int delta, bool by_page) {
    auto& event = *static_cast<NavEvent*>(context);
    ++event.calls; event.delta = delta; event.by_page = by_page;
}
void Snapshot(HWND window) {
    RECT rect{}; GetClientRect(window, &rect);
    HDC dc = GetDC(window), memory = CreateCompatibleDC(dc);
    HBITMAP bitmap = CreateCompatibleBitmap(dc, rect.right, rect.bottom);
    const auto old = SelectObject(memory, bitmap);
    assert(PrintWindow(window, memory, PW_CLIENTONLY));
    SelectObject(memory, old);
    BITMAPINFO info{};
    info.bmiHeader = {sizeof(BITMAPINFOHEADER), rect.right, -rect.bottom, 1, 32, BI_RGB};
    std::vector<char> bytes(static_cast<std::size_t>(rect.right) * rect.bottom * 4);
    assert(GetDIBits(memory, bitmap, 0, rect.bottom, bytes.data(), &info, DIB_RGB_COLORS));
    BITMAPFILEHEADER file{}; file.bfType = 0x4d42;
    file.bfOffBits = sizeof(file) + sizeof(info.bmiHeader);
    file.bfSize = file.bfOffBits + static_cast<DWORD>(bytes.size());
    std::ofstream out("build/direct-selection-window.bmp", std::ios::binary);
    out.write(reinterpret_cast<char*>(&file), sizeof(file));
    out.write(reinterpret_cast<char*>(&info.bmiHeader), sizeof(info.bmiHeader));
    out.write(bytes.data(), bytes.size());
    DeleteObject(bitmap); DeleteDC(memory); ReleaseDC(window, dc);
}
int main() {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    using namespace commonime;
    tsf::CandidateWindow window;
    Selection selection;
    FilterEvent filter_event;
    NavEvent nav_event;
    window.SetSelectionCallback(Selected, &selection);
    window.SetFilterCallback(FilterSelected, &filter_event);
    window.SetNavigateCallback(Navigated, &nav_event);
    std::vector<ConversionCandidate> candidates;
    for (const auto text : {L"校正", L"構成", L"更生", L"公正", L"厚生", L"後世", L"恒星", L"攻勢", L"こうせい", L"コウセイ"})
        candidates.push_back({text, 0});
    candidates[0].ui_flags = kCandidateUiLearned;
    candidates[1].ui_flags = kCandidateUiPrediction;
    candidates[2].ui_flags = kCandidateUiCorrection;
    candidates[2].corrected_reading = L"こうせい";
    HWND foreground = GetForegroundWindow();
    window.Show(nullptr, {100, 100, 120, 130}, candidates, 0, 0, 1, true);
    HWND handle = nullptr;
    EnumThreadWindows(GetCurrentThreadId(), [](HWND hwnd, LPARAM arg) -> BOOL {
        wchar_t name[128]{}; GetClassNameW(hwnd, name, 128);
        if (std::wstring_view(name) == L"CommonIME.CandidateWindow") {
            *reinterpret_cast<HWND*>(arg) = hwnd; return FALSE;
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&handle));
    assert(handle != nullptr && GetForegroundWindow() == foreground);
    assert(SendMessageW(handle, WM_MOUSEACTIVATE, 0, 0) == MA_NOACTIVATE);
    assert(SendMessageW(handle, WM_NCHITTEST, 0, 0) == HTCLIENT);
    RECT rect{}; GetClientRect(handle, &rect);
    const UINT dpi = GetDpiForWindow(handle);
    const int footer = MulDiv(28, dpi, 96);
    const int row = (rect.bottom - footer) / 8;
    SendMessageW(handle, WM_MOUSEMOVE, 0, MAKELPARAM(16, row * 2 + row / 2));
    SendMessageW(handle, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(10, row * 3 + row / 2));
    assert(selection.calls == 1 && selection.index == 3 && selection.text == L"公正");
    Snapshot(handle);
    // Wheel navigation (down = next candidate, Shift+up = prev page)
    SendMessageW(handle, WM_MOUSEWHEEL, MAKEWPARAM(0, -WHEEL_DELTA), 0);
    assert(nav_event.calls == 1 && nav_event.delta == 1 && !nav_event.by_page);
    SendMessageW(handle, WM_MOUSEWHEEL, MAKEWPARAM(MK_SHIFT, WHEEL_DELTA), 0);
    assert(nav_event.calls == 2 && nav_event.delta == -1 && nav_event.by_page);
    // Footer next-page click (right-most pager button)
    SendMessageW(handle, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(rect.right - MulDiv(14, dpi, 96), rect.bottom - footer / 2));
    assert(nav_event.calls == 3 && nav_event.delta == 1 && nav_event.by_page);
    window.Show(nullptr, {100, 100, 120, 130}, candidates, 8, 1, 2, true,
        CandidateFilter::All, {CandidateFilter::All, CandidateFilter::Kana});
    const int header = MulDiv(32, dpi, 96);
    // Click second tab ("かな") in header
    SendMessageW(handle, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(MulDiv(82, dpi, 96), header / 2));
    assert(selection.calls == 1 && filter_event.calls == 1 && filter_event.filter == CandidateFilter::Kana);
    SendMessageW(handle, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(10, header + row + row / 2));
    assert(selection.calls == 2 && selection.index == 9 && selection.text == L"コウセイ");
    GetClientRect(handle, &rect);
    SendMessageW(handle, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(10, rect.bottom - 1));
    assert(selection.calls == 2); // footer non-pager area
    std::vector<ConversionCandidate> wide_candidates{
        {L"東京都渋谷区代々木", 0}, {L"東京", 0}};
    window.Show(nullptr, {100, 100, 120, 130}, wide_candidates, 0, 0, 1, true);
    GetClientRect(handle, &rect);
    const int wide_width = rect.right;
    std::vector<ConversionCandidate> narrower_candidates{
        {L"東京駅", 0}, {L"東京", 0}};
    window.Show(nullptr, {100, 100, 120, 130}, narrower_candidates, 0, 0, 1, true);
    GetClientRect(handle, &rect);
    assert(rect.right == wide_width); // width hysteresis prevents minor shrink jitter
    window.Show(nullptr, {100, 100, 120, 130}, candidates, 0, 0, 1, false,
        CandidateFilter::All, {}, true);
    SendMessageW(handle, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(10, row / 2));
    assert(selection.calls == 3 && selection.index == 0); // preview without Space
    assert(GetForegroundWindow() == foreground);
    window.Hide();
    SendMessageW(handle, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(10, row / 2));
    assert(selection.calls == 3);
    std::cout << "Candidate window Fluent UI, hover, wheel, tabs, pager, hysteresis, preview and no-activation checks passed.\n";
}
