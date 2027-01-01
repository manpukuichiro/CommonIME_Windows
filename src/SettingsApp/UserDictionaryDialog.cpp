#include "UserDictionaryDialog.h"

#include <commctrl.h>
#include <commdlg.h>
#include <dwmapi.h>

#include <filesystem>
#include <string>
#include <vector>

#include "../ConversionCore/UserDictionary.h"

namespace commonime::settings {

namespace {

constexpr wchar_t kUserDictWindowClass[] = L"CommonIME.UserDictionaryDialog";
constexpr DWORD kUseImmersiveDarkMode = 20;

constexpr int kIdList = 2001;
constexpr int kIdReading = 2002;
constexpr int kIdSurface = 2003;
constexpr int kIdPos = 2004;
constexpr int kIdAdd = 2005;
constexpr int kIdRemove = 2006;
constexpr int kIdImport = 2007;
constexpr int kIdExport = 2008;
constexpr int kIdClose = 2009;
constexpr int kIdStatus = 2010;

[[nodiscard]] int Scale(int value, UINT dpi) noexcept {
    return MulDiv(value, static_cast<int>(dpi), 96);
}

struct DialogState final {
    HWND hwnd = nullptr;
    HWND list = nullptr;
    HWND reading = nullptr;
    HWND surface = nullptr;
    HWND pos = nullptr;
    HWND status = nullptr;
    HFONT font = nullptr;
    UINT dpi = 96;
    bool dark_mode = false;
    bool modified = false;
    bool done = false;
    commonime::UserDictionary dictionary;
    std::vector<commonime::UserDictionaryEntry> entries;
};

std::wstring GetControlText(HWND hwnd) {
    const int length = GetWindowTextLengthW(hwnd);
    if (length <= 0) {
        return {};
    }
    std::wstring text(static_cast<std::size_t>(length) + 1, L'\0');
    const int copied = GetWindowTextW(hwnd, text.data(), length + 1);
    text.resize(copied > 0 ? static_cast<std::size_t>(copied) : 0);
    return text;
}

void PopulateList(DialogState& state) {
    state.dictionary.Refresh();
    state.entries = state.dictionary.Entries();
    ListView_DeleteAllItems(state.list);
    for (std::size_t i = 0; i < state.entries.size(); ++i) {
        LVITEMW item{};
        item.mask = LVIF_TEXT;
        item.iItem = static_cast<int>(i);
        item.pszText = const_cast<wchar_t*>(state.entries[i].reading.c_str());
        const int row = ListView_InsertItem(state.list, &item);
        if (row >= 0) {
            ListView_SetItemText(
                state.list, row, 1, const_cast<wchar_t*>(state.entries[i].surface.c_str()));
            ListView_SetItemText(
                state.list, row, 2, const_cast<wchar_t*>(state.entries[i].pos.c_str()));
        }
    }
}

std::filesystem::path ChooseTsvFile(HWND owner, bool save) {
    wchar_t filename[32768] = L"CommonIME-user-dictionary.tsv";
    OPENFILENAMEW dialog{sizeof(dialog)};
    dialog.hwndOwner = owner;
    dialog.lpstrFilter = save
        ? L"TSV 辞書ファイル (*.tsv;*.txt)\0*.tsv;*.txt\0すべてのファイル (*.*)\0*.*\0\0"
        : L"辞書ファイル (*.tsv;*.txt;*.json)\0*.tsv;*.txt;*.json\0すべてのファイル (*.*)\0*.*\0\0";
    dialog.lpstrFile = filename;
    dialog.nMaxFile = static_cast<DWORD>(std::size(filename));
    dialog.lpstrDefExt = L"tsv";
    dialog.Flags = OFN_EXPLORER | OFN_NOCHANGEDIR | OFN_PATHMUSTEXIST |
                   (save ? OFN_OVERWRITEPROMPT : OFN_FILEMUSTEXIST);
    if (save ? GetSaveFileNameW(&dialog) : GetOpenFileNameW(&dialog)) {
        return filename;
    }
    return {};
}

LRESULT CALLBACK DialogProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
    auto* state = reinterpret_cast<DialogState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (message) {
    case WM_NCCREATE: {
        const auto* create = reinterpret_cast<const CREATESTRUCTW*>(lparam);
        state = static_cast<DialogState*>(create->lpCreateParams);
        state->hwnd = hwnd;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(state));
        return TRUE;
    }
    case WM_CREATE: {
        const HINSTANCE instance = reinterpret_cast<LPCREATESTRUCTW>(lparam)->hInstance;
        const UINT dpi = state->dpi;
        const BOOL dark = state->dark_mode ? TRUE : FALSE;
        (void)DwmSetWindowAttribute(hwnd, kUseImmersiveDarkMode, &dark, sizeof(dark));

        state->font = CreateFontW(
            -Scale(13, dpi), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
            CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Yu Gothic UI");

        const auto make_ctrl = [&](const wchar_t* cls, const wchar_t* text, DWORD style,
                                   DWORD ex_style, int x, int y, int w, int h, int id) {
            HWND ctrl = CreateWindowExW(
                ex_style, cls, text, WS_CHILD | WS_VISIBLE | style,
                Scale(x, dpi), Scale(y, dpi), Scale(w, dpi), Scale(h, dpi),
                hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), instance, nullptr);
            if (ctrl != nullptr && state->font != nullptr) {
                SendMessageW(ctrl, WM_SETFONT, reinterpret_cast<WPARAM>(state->font), TRUE);
            }
            return ctrl;
        };

        make_ctrl(L"STATIC", L"読み", 0, 0, 16, 14, 150, 18, 0);
        make_ctrl(L"STATIC", L"表記", 0, 0, 176, 14, 190, 18, 0);
        make_ctrl(L"STATIC", L"品詞", 0, 0, 376, 14, 100, 18, 0);

        state->reading = make_ctrl(
            L"EDIT", L"", WS_TABSTOP | ES_AUTOHSCROLL, WS_EX_CLIENTEDGE,
            16, 34, 150, 26, kIdReading);
        state->surface = make_ctrl(
            L"EDIT", L"", WS_TABSTOP | ES_AUTOHSCROLL, WS_EX_CLIENTEDGE,
            176, 34, 190, 26, kIdSurface);
        state->pos = make_ctrl(
            L"COMBOBOX", L"", WS_TABSTOP | CBS_DROPDOWNLIST | WS_VSCROLL, 0,
            376, 34, 100, 120, kIdPos);
        SendMessageW(state->pos, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"名詞"));
        SendMessageW(state->pos, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"固有名詞"));
        SendMessageW(state->pos, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"短縮よみ"));
        SendMessageW(state->pos, CB_SETCURSEL, 0, 0);

        make_ctrl(L"BUTTON", L"追加", WS_TABSTOP | BS_DEFPUSHBUTTON, 0, 486, 34, 78, 26, kIdAdd);

        state->list = make_ctrl(
            WC_LISTVIEWW, L"", WS_TABSTOP | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS,
            WS_EX_CLIENTEDGE, 16, 72, 548, 250, kIdList);
        ListView_SetExtendedListViewStyle(
            state->list, LVS_EX_FULLROWSELECT | LVS_EX_GRIDLINES);

        const auto add_col = [&](int index, const wchar_t* title, int width) {
            LVCOLUMNW col{};
            col.mask = LVCF_TEXT | LVCF_WIDTH;
            col.pszText = const_cast<wchar_t*>(title);
            col.cx = Scale(width, dpi);
            ListView_InsertColumn(state->list, index, &col);
        };
        add_col(0, L"読み", 160);
        add_col(1, L"表記", 260);
        add_col(2, L"品詞", 104);

        make_ctrl(L"BUTTON", L"選択を削除", WS_TABSTOP | BS_PUSHBUTTON, 0, 16, 332, 100, 28, kIdRemove);
        make_ctrl(L"BUTTON", L"インポート…", WS_TABSTOP | BS_PUSHBUTTON, 0, 124, 332, 100, 28, kIdImport);
        make_ctrl(L"BUTTON", L"エクスポート…", WS_TABSTOP | BS_PUSHBUTTON, 0, 232, 332, 108, 28, kIdExport);
        make_ctrl(L"BUTTON", L"閉じる", WS_TABSTOP | BS_PUSHBUTTON, 0, 484, 332, 80, 28, kIdClose);

        state->status = make_ctrl(L"STATIC", L"", 0, 0, 16, 368, 548, 20, kIdStatus);

        PopulateList(*state);
        SetWindowTextW(
            state->status,
            (L"登録数: " + std::to_wstring(state->entries.size()) + L" 件").c_str());
        SetFocus(state->reading);
        return 0;
    }
    case WM_COMMAND: {
        if (state == nullptr) {
            return 0;
        }
        const int id = LOWORD(wparam);
        if (id == kIdClose || id == IDCANCEL) {
            state->done = true;
            DestroyWindow(hwnd);
            return 0;
        }
        if (id == kIdAdd || id == IDOK) {
            std::wstring reading = GetControlText(state->reading);
            std::wstring surface = GetControlText(state->surface);
            const LRESULT pos_idx = SendMessageW(state->pos, CB_GETCURSEL, 0, 0);
            const std::wstring pos =
                pos_idx == 1 ? L"固有名詞" : (pos_idx == 2 ? L"短縮よみ" : L"名詞");
            if (reading.empty() || surface.empty()) {
                SetWindowTextW(state->status, L"読みと表記の両方を入力してください。");
                return 0;
            }
            if (state->dictionary.AddEntry({reading, surface, pos})) {
                state->modified = true;
                SetWindowTextW(state->reading, L"");
                SetWindowTextW(state->surface, L"");
                PopulateList(*state);
                SetWindowTextW(
                    state->status,
                    (L"追加しました（登録数: " + std::to_wstring(state->entries.size()) + L" 件）").c_str());
                SetFocus(state->reading);
            } else {
                SetWindowTextW(state->status, L"登録できませんでした（タブや改行は使えません）。");
            }
            return 0;
        }
        if (id == kIdRemove) {
            const int selected = ListView_GetNextItem(state->list, -1, LVNI_SELECTED);
            if (selected < 0 || static_cast<std::size_t>(selected) >= state->entries.size()) {
                SetWindowTextW(state->status, L"削除する行を選択してください。");
                return 0;
            }
            const auto target = state->entries[static_cast<std::size_t>(selected)];
            if (state->dictionary.RemoveEntry(target.reading, target.surface)) {
                state->modified = true;
                PopulateList(*state);
                SetWindowTextW(
                    state->status,
                    (L"削除しました（登録数: " + std::to_wstring(state->entries.size()) + L" 件）").c_str());
            }
            return 0;
        }
        if (id == kIdImport) {
            const auto path = ChooseTsvFile(hwnd, false);
            if (!path.empty()) {
                std::size_t added = 0;
                if (state->dictionary.ImportTsv(path, &added)) {
                    state->modified = true;
                    PopulateList(*state);
                    SetWindowTextW(
                        state->status,
                        (L"インポートしました（新規 " + std::to_wstring(added) + L" 件 / 合計 " +
                         std::to_wstring(state->entries.size()) + L" 件）")
                            .c_str());
                } else {
                    SetWindowTextW(state->status, L"インポートできませんでした。");
                }
            }
            return 0;
        }
        if (id == kIdExport) {
            const auto path = ChooseTsvFile(hwnd, true);
            if (!path.empty()) {
                if (state->dictionary.ExportTsv(path)) {
                    SetWindowTextW(state->status, L"TSV ファイルへエクスポートしました。");
                } else {
                    SetWindowTextW(state->status, L"エクスポートできませんでした。");
                }
            }
            return 0;
        }
        return 0;
    }
    case WM_CLOSE:
        if (state != nullptr) {
            state->done = true;
        }
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        if (state != nullptr) {
            if (state->font != nullptr) {
                DeleteObject(state->font);
                state->font = nullptr;
            }
            state->done = true;
        }
        return 0;
    default:
        return DefWindowProcW(hwnd, message, wparam, lparam);
    }
}

}  // namespace

bool ShowUserDictionaryDialog(HWND owner, HINSTANCE instance, UINT dpi, bool dark_mode) {
    WNDCLASSEXW wc{sizeof(wc)};
    wc.lpfnWndProc = DialogProc;
    wc.hInstance = instance;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
    wc.lpszClassName = kUserDictWindowClass;
    RegisterClassExW(&wc);

    DialogState state;
    state.dpi = dpi == 0 ? 96 : dpi;
    state.dark_mode = dark_mode;

    const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_CLIPCHILDREN;
    RECT rect{0, 0, Scale(580, state.dpi), Scale(398, state.dpi)};
    AdjustWindowRectExForDpi(&rect, style, FALSE, 0, state.dpi);
    const int width = rect.right - rect.left;
    const int height = rect.bottom - rect.top;

    int x = CW_USEDEFAULT;
    int y = CW_USEDEFAULT;
    if (owner != nullptr) {
        RECT owner_rect{};
        if (GetWindowRect(owner, &owner_rect) != 0) {
            x = owner_rect.left + ((owner_rect.right - owner_rect.left) - width) / 2;
            y = owner_rect.top + ((owner_rect.bottom - owner_rect.top) - height) / 2;
        }
    }

    HWND dialog = CreateWindowExW(
        WS_EX_DLGMODALFRAME, kUserDictWindowClass, L"CommonIME ユーザー辞書",
        style, x, y, width, height, owner, nullptr, instance, &state);
    if (dialog == nullptr) {
        return false;
    }

    if (owner != nullptr) {
        EnableWindow(owner, FALSE);
    }
    ShowWindow(dialog, SW_SHOWNORMAL);
    UpdateWindow(dialog);

    MSG message{};
    while (!state.done && GetMessageW(&message, nullptr, 0, 0) > 0) {
        if (!IsDialogMessageW(dialog, &message)) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
    }

    if (owner != nullptr) {
        EnableWindow(owner, TRUE);
        SetForegroundWindow(owner);
    }
    return state.modified;
}

}  // namespace commonime::settings
