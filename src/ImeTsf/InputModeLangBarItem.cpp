#include "InputModeLangBarItem.h"

#include <OleAuto.h>
#include <d2d1.h>
#include <dwrite.h>
#include <strsafe.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <iterator>
#include <string>

#include "Guids.h"
#include "Module.h"
#include "TextService.h"
#include "../ConversionCore/UserSettings.h"

namespace commonime::tsf {
namespace {

using Microsoft::WRL::ComPtr;

constexpr UINT kMenuJapaneseInput = 1;
constexpr UINT kMenuDirectInput = 2;
constexpr UINT kMenuOpenSettings = 3;

[[nodiscard]] bool SystemUsesLightTaskbar() noexcept {
    DWORD light_theme = 0;
    DWORD size = sizeof(light_theme);
    const LSTATUS status = RegGetValueW(
        HKEY_CURRENT_USER,
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
        L"SystemUsesLightTheme",
        RRF_RT_REG_DWORD,
        nullptr,
        &light_theme,
        &size);
    return status == ERROR_SUCCESS && light_theme != 0;
}

[[nodiscard]] bool HighContrastTaskbar() noexcept {
    HIGHCONTRASTW high_contrast{};
    high_contrast.cbSize = sizeof(high_contrast);
    return SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(high_contrast), &high_contrast, 0) &&
           (high_contrast.dwFlags & HCF_HIGHCONTRASTON) != 0;
}

[[nodiscard]] HICON CreateAntialiasedModeIcon(wchar_t character, int width, int height) {
    ComPtr<ID2D1Factory> d2d_factory;
    if (FAILED(D2D1CreateFactory(
            D2D1_FACTORY_TYPE_SINGLE_THREADED, IID_PPV_ARGS(&d2d_factory)))) {
        return nullptr;
    }
    ComPtr<IDWriteFactory> dwrite_factory;
    if (FAILED(DWriteCreateFactory(
            DWRITE_FACTORY_TYPE_SHARED,
            __uuidof(IDWriteFactory),
            reinterpret_cast<IUnknown**>(dwrite_factory.GetAddressOf())))) {
        return nullptr;
    }

    const D2D1_RENDER_TARGET_PROPERTIES properties = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_DEFAULT,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
        96.0f,
        96.0f,
        D2D1_RENDER_TARGET_USAGE_NONE,
        D2D1_FEATURE_LEVEL_DEFAULT);
    ComPtr<ID2D1DCRenderTarget> target;
    if (FAILED(d2d_factory->CreateDCRenderTarget(&properties, &target))) {
        return nullptr;
    }
    target->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);

    const float font_size = character == L'A'
                                ? static_cast<float>(height) * 0.84f
                                : static_cast<float>(height) * 0.80f;
    ComPtr<IDWriteTextFormat> format;
    if (FAILED(dwrite_factory->CreateTextFormat(
            L"Yu Gothic UI",
            nullptr,
            DWRITE_FONT_WEIGHT_SEMI_BOLD,
            DWRITE_FONT_STYLE_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL,
            font_size,
            L"ja-JP",
            &format))) {
        return nullptr;
    }
    format->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    format->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    format->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);

    COLORREF glyph_rgb = RGB(255, 255, 255);
    if (HighContrastTaskbar()) {
        glyph_rgb = GetSysColor(COLOR_WINDOWTEXT);
    } else if (SystemUsesLightTaskbar()) {
        glyph_rgb = RGB(24, 24, 24);
    }

    ComPtr<ID2D1SolidColorBrush> brush;
    if (FAILED(target->CreateSolidColorBrush(
            D2D1::ColorF(
                static_cast<float>(GetRValue(glyph_rgb)) / 255.0f,
                static_cast<float>(GetGValue(glyph_rgb)) / 255.0f,
                static_cast<float>(GetBValue(glyph_rgb)) / 255.0f,
                1.0f),
            &brush))) {
        return nullptr;
    }

    HDC screen = GetDC(nullptr);
    if (screen == nullptr) {
        return nullptr;
    }
    HDC memory_dc = CreateCompatibleDC(screen);
    ReleaseDC(nullptr, screen);
    if (memory_dc == nullptr) {
        return nullptr;
    }

    BITMAPINFO bitmap_info{};
    bitmap_info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bitmap_info.bmiHeader.biWidth = width;
    bitmap_info.bmiHeader.biHeight = -height;
    bitmap_info.bmiHeader.biPlanes = 1;
    bitmap_info.bmiHeader.biBitCount = 32;
    bitmap_info.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HBITMAP color_bitmap = CreateDIBSection(
        memory_dc, &bitmap_info, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (color_bitmap == nullptr || bits == nullptr) {
        if (color_bitmap != nullptr) DeleteObject(color_bitmap);
        DeleteDC(memory_dc);
        return nullptr;
    }
    std::memset(bits, 0, static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4u);

    const HGDIOBJ old_bitmap = SelectObject(memory_dc, color_bitmap);
    RECT bounds{0, 0, width, height};
    HRESULT draw_result = target->BindDC(memory_dc, &bounds);
    if (SUCCEEDED(draw_result)) {
        target->BeginDraw();
        target->Clear(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.0f));
        const wchar_t label[]{character, L'\0'};
        const D2D1_RECT_F layout = D2D1::RectF(
            0.0f,
            0.0f,
            static_cast<float>(width),
            static_cast<float>(height));
        target->DrawTextW(label, 1, format.Get(), layout, brush.Get());
        draw_result = target->EndDraw();
    }
    SelectObject(memory_dc, old_bitmap);
    DeleteDC(memory_dc);

    if (FAILED(draw_result)) {
        DeleteObject(color_bitmap);
        return nullptr;
    }

    // 32-bit ARGB icons carry alpha in hbmColor; hbmMask is an empty 1-bit bitmap.
    HBITMAP mask_bitmap = CreateBitmap(width, height, 1, 1, nullptr);
    if (mask_bitmap == nullptr) {
        DeleteObject(color_bitmap);
        return nullptr;
    }

    ICONINFO icon_info{};
    icon_info.fIcon = TRUE;
    icon_info.hbmMask = mask_bitmap;
    icon_info.hbmColor = color_bitmap;
    HICON icon = CreateIconIndirect(&icon_info);
    DeleteObject(mask_bitmap);
    DeleteObject(color_bitmap);
    return icon;
}

[[nodiscard]] HICON CreateLegacyModeIcon(wchar_t character, int width, int height) {
    HDC screen = GetDC(nullptr);
    if (screen == nullptr) {
        return nullptr;
    }
    HBITMAP color = CreateCompatibleBitmap(screen, width, height);
    HBITMAP mask = CreateBitmap(width, height, 1, 1, nullptr);
    HDC color_dc = CreateCompatibleDC(screen);
    HDC mask_dc = CreateCompatibleDC(screen);
    ReleaseDC(nullptr, screen);
    if (color == nullptr || mask == nullptr || color_dc == nullptr || mask_dc == nullptr) {
        if (color_dc != nullptr) DeleteDC(color_dc);
        if (mask_dc != nullptr) DeleteDC(mask_dc);
        if (color != nullptr) DeleteObject(color);
        if (mask != nullptr) DeleteObject(mask);
        return nullptr;
    }

    const HGDIOBJ old_color = SelectObject(color_dc, color);
    const HGDIOBJ old_mask = SelectObject(mask_dc, mask);
    RECT rectangle{0, 0, width, height};
    FillRect(color_dc, &rectangle, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
    FillRect(mask_dc, &rectangle, static_cast<HBRUSH>(GetStockObject(WHITE_BRUSH)));
    const int font_height = character == L'A' ? height : height - 1;
    HFONT font = CreateFontW(
        -font_height,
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
        NONANTIALIASED_QUALITY,
        DEFAULT_PITCH | FF_DONTCARE,
        L"Yu Gothic UI");
    const HGDIOBJ old_font = SelectObject(
        mask_dc, font != nullptr ? static_cast<HGDIOBJ>(font) : GetStockObject(DEFAULT_GUI_FONT));
    SetBkMode(mask_dc, TRANSPARENT);
    SetTextColor(mask_dc, RGB(0, 0, 0));
    const wchar_t label[]{character, L'\0'};
    DrawTextW(mask_dc, label, 1, &rectangle, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

    SelectObject(mask_dc, old_font);
    SelectObject(mask_dc, old_mask);
    SelectObject(color_dc, old_color);
    if (font != nullptr) DeleteObject(font);
    DeleteDC(mask_dc);
    DeleteDC(color_dc);

    ICONINFO icon_info{};
    icon_info.fIcon = TRUE;
    icon_info.hbmMask = mask;
    icon_info.hbmColor = color;
    HICON icon = CreateIconIndirect(&icon_info);
    DeleteObject(mask);
    DeleteObject(color);
    return icon;
}

[[nodiscard]] HICON CreateModeIcon(wchar_t character) {
    const UINT system_dpi = GetDpiForSystem();
    const int width = (std::max)(16, GetSystemMetricsForDpi(SM_CXSMICON, system_dpi));
    const int height = (std::max)(16, GetSystemMetricsForDpi(SM_CYSMICON, system_dpi));
    if (HICON icon = CreateAntialiasedModeIcon(character, width, height); icon != nullptr) {
        return icon;
    }
    return CreateLegacyModeIcon(character, width, height);
}

}  // namespace

InputModeLangBarItem::InputModeLangBarItem(TextService* text_service)
    : text_service_(text_service) {
    info_.clsidService = kTextServiceClsid;
    // GUID_LBI_INPUTMODE is the well-known item Windows reserves for the
    // active TIP's A/あ input-mode indicator.
    info_.guidItem = GUID_LBI_INPUTMODE;
    info_.dwStyle = TF_LBI_STYLE_BTN_BUTTON | TF_LBI_STYLE_SHOWNINTRAY |
                    TF_LBI_STYLE_TEXTCOLORICON;
    info_.ulSort = 0;
    StringCchCopyW(info_.szDescription, std::size(info_.szDescription), L"CommonIME input mode");
}

InputModeLangBarItem::~InputModeLangBarItem() {
    if (sink_ != nullptr) {
        sink_->Release();
        sink_ = nullptr;
    }
}

STDMETHODIMP InputModeLangBarItem::QueryInterface(REFIID interface_id, void** object) {
    if (object == nullptr) return E_POINTER;
    *object = nullptr;
    if (interface_id == IID_IUnknown || interface_id == IID_ITfLangBarItem ||
        interface_id == IID_ITfLangBarItemButton) {
        *object = static_cast<ITfLangBarItemButton*>(this);
    } else if (interface_id == IID_ITfSource) {
        *object = static_cast<ITfSource*>(this);
    } else {
        return E_NOINTERFACE;
    }
    AddRef();
    return S_OK;
}

STDMETHODIMP_(ULONG) InputModeLangBarItem::AddRef() {
    return ++reference_count_;
}

STDMETHODIMP_(ULONG) InputModeLangBarItem::Release() {
    const ULONG count = --reference_count_;
    if (count == 0) delete this;
    return count;
}

STDMETHODIMP InputModeLangBarItem::GetInfo(TF_LANGBARITEMINFO* info) {
    if (info == nullptr) return E_POINTER;
    *info = info_;
    return S_OK;
}

STDMETHODIMP InputModeLangBarItem::GetStatus(DWORD* status) {
    if (status == nullptr) return E_POINTER;
    *status = 0;
    return S_OK;
}

STDMETHODIMP InputModeLangBarItem::Show(BOOL show) {
    UNREFERENCED_PARAMETER(show);
    return S_OK;
}

STDMETHODIMP InputModeLangBarItem::GetTooltipString(BSTR* tooltip) {
    if (tooltip == nullptr) return E_POINTER;
    const bool en = commonime::UserSettings::Load().UseEnglishUi();
    *tooltip = SysAllocString(
        en ? (japanese_input_ ? L"CommonIME Japanese Input" : L"CommonIME Direct Input")
           : (japanese_input_ ? L"CommonIME 日本語入力" : L"CommonIME 直接入力"));
    return *tooltip != nullptr ? S_OK : E_OUTOFMEMORY;
}

STDMETHODIMP InputModeLangBarItem::OnClick(
    TfLBIClick click, POINT point, const RECT* area) {
    UNREFERENCED_PARAMETER(area);
    if (click == TF_LBI_CLK_LEFT && text_service_ != nullptr) {
        text_service_->ToggleInputFromLanguageBar();
    } else if (click == TF_LBI_CLK_RIGHT) {
        HMENU menu = CreatePopupMenu();
        if (menu == nullptr) {
            return E_OUTOFMEMORY;
        }
        const bool en = commonime::UserSettings::Load().UseEnglishUi();
        AppendMenuW(
            menu,
            MF_STRING | (japanese_input_ ? MF_CHECKED : MF_UNCHECKED),
            kMenuJapaneseInput,
            en ? L"Japanese Input (あ)" : L"日本語入力（あ）");
        AppendMenuW(
            menu,
            MF_STRING | (!japanese_input_ ? MF_CHECKED : MF_UNCHECKED),
            kMenuDirectInput,
            en ? L"Direct Input (A)" : L"直接入力（A）");
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(
            menu, MF_STRING, kMenuOpenSettings,
            en ? L"CommonIME Settings…" : L"日本語共通ライブ入力 の設定…");
        const UINT selected = TrackPopupMenu(
            menu,
            TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON,
            point.x,
            point.y,
            0,
            GetForegroundWindow(),
            nullptr);
        DestroyMenu(menu);
        if (selected != 0) return OnMenuSelect(selected);
    }
    return S_OK;
}

STDMETHODIMP InputModeLangBarItem::InitMenu(ITfMenu* menu) {
    if (!menu) return E_INVALIDARG;
    const bool en = commonime::UserSettings::Load().UseEnglishUi();
    const wchar_t* jp_label = en ? L"Japanese Input (あ)" : L"日本語入力（あ）";
    const wchar_t* direct_label = en ? L"Direct Input (A)" : L"直接入力（A）";
    const wchar_t* settings_label = en ? L"CommonIME Settings…" : L"日本語共通ライブ入力 の設定…";
    (void)menu->AddMenuItem(
        kMenuJapaneseInput,
        japanese_input_ ? TF_LBMENUF_RADIOCHECKED : 0,
        nullptr,
        nullptr,
        jp_label,
        static_cast<ULONG>(wcslen(jp_label)),
        nullptr);
    (void)menu->AddMenuItem(
        kMenuDirectInput,
        !japanese_input_ ? TF_LBMENUF_RADIOCHECKED : 0,
        nullptr,
        nullptr,
        direct_label,
        static_cast<ULONG>(wcslen(direct_label)),
        nullptr);
    (void)menu->AddMenuItem(0, TF_LBMENUF_SEPARATOR, nullptr, nullptr, nullptr, 0, nullptr);
    return menu->AddMenuItem(
        kMenuOpenSettings,
        0,
        nullptr,
        nullptr,
        settings_label,
        static_cast<ULONG>(wcslen(settings_label)),
        nullptr);
}

STDMETHODIMP InputModeLangBarItem::OnMenuSelect(UINT identifier) {
    if (identifier == kMenuJapaneseInput) {
        if (text_service_ != nullptr) {
            text_service_->SetInputOpenFromLanguageBar(true);
        }
        return S_OK;
    }
    if (identifier == kMenuDirectInput) {
        if (text_service_ != nullptr) {
            text_service_->SetInputOpenFromLanguageBar(false);
        }
        return S_OK;
    }
    if (identifier != kMenuOpenSettings) return E_INVALIDARG;
    try {
        wchar_t module_path[32768]{};
        if (!GetModuleFileNameW(g_module_instance, module_path, static_cast<DWORD>(std::size(module_path)))) return E_FAIL;
        const auto executable = std::filesystem::path(module_path).parent_path() / L"CommonImeSettings.exe";
        std::wstring command = L"\"" + executable.wstring() + L"\"";
        STARTUPINFOW startup{sizeof(startup)};
        PROCESS_INFORMATION process{};
        if (!CreateProcessW(executable.c_str(), command.data(), nullptr, nullptr, FALSE, 0, nullptr,
                            executable.parent_path().c_str(), &startup, &process)) {
            const bool en = commonime::UserSettings::Load().UseEnglishUi();
            MessageBoxW(
                nullptr,
                en ? L"Could not open CommonIME Settings. Please reinstall CommonIME."
                   : L"設定画面を開けませんでした。日本語共通ライブ入力を再インストールしてください。",
                en ? L"CommonIME" : L"日本語共通ライブ入力",
                MB_OK | MB_ICONERROR);
            return E_FAIL;
        }
        CloseHandle(process.hThread);
        CloseHandle(process.hProcess);
        return S_OK;
    } catch (...) { return E_FAIL; }
}

STDMETHODIMP InputModeLangBarItem::GetIcon(HICON* icon) {
    if (icon == nullptr) return E_POINTER;
    *icon = CreateModeIcon(japanese_input_ ? L'あ' : L'A');
    return *icon != nullptr ? S_OK : E_FAIL;
}

STDMETHODIMP InputModeLangBarItem::GetText(BSTR* text) {
    if (text == nullptr) return E_POINTER;
    *text = SysAllocString(japanese_input_ ? L"あ" : L"A");
    return *text != nullptr ? S_OK : E_OUTOFMEMORY;
}

STDMETHODIMP InputModeLangBarItem::AdviseSink(
    REFIID interface_id, IUnknown* sink, DWORD* cookie) {
    if (cookie == nullptr || sink == nullptr) return E_POINTER;
    if (interface_id != IID_ITfLangBarItemSink) return CONNECT_E_CANNOTCONNECT;
    if (sink_ != nullptr) return CONNECT_E_ADVISELIMIT;
    const HRESULT result = sink->QueryInterface(IID_PPV_ARGS(&sink_));
    if (FAILED(result)) return result;
    *cookie = kSinkCookie;
    return S_OK;
}

STDMETHODIMP InputModeLangBarItem::UnadviseSink(DWORD cookie) {
    if (cookie != kSinkCookie || sink_ == nullptr) return CONNECT_E_NOCONNECTION;
    sink_->Release();
    sink_ = nullptr;
    return S_OK;
}

HRESULT InputModeLangBarItem::AddToLanguageBar(ITfThreadMgr* thread_manager) {
    if (added_) return S_OK;
    if (thread_manager == nullptr) return E_INVALIDARG;
    ITfLangBarItemMgr* manager = nullptr;
    const HRESULT query_result = thread_manager->QueryInterface(IID_PPV_ARGS(&manager));
    if (FAILED(query_result)) return query_result;
    const HRESULT result = manager->AddItem(this);
    manager->Release();
    if (SUCCEEDED(result)) added_ = true;
    return result;
}

void InputModeLangBarItem::RemoveFromLanguageBar(ITfThreadMgr* thread_manager) {
    text_service_ = nullptr;
    if (added_ && thread_manager != nullptr) {
        ITfLangBarItemMgr* manager = nullptr;
        if (SUCCEEDED(thread_manager->QueryInterface(IID_PPV_ARGS(&manager)))) {
            manager->RemoveItem(this);
            manager->Release();
        }
    }
    added_ = false;
}

void InputModeLangBarItem::Update(bool japanese_input) {
    if (japanese_input_ == japanese_input) return;
    japanese_input_ = japanese_input;
    if (sink_ != nullptr) {
        sink_->OnUpdate(TF_LBI_ICON | TF_LBI_TEXT | TF_LBI_TOOLTIP | TF_LBI_STATUS);
    }
}

}  // namespace commonime::tsf
