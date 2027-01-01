#include <Windows.h>
#include <msctf.h>
#include <richedit.h>
#include <iostream>
#include <string>
#include <stdexcept>
#include <fstream>
#include <iterator>
#include "../src/ConversionCore/UserSettings.h"

static HWND window = nullptr;
static HWND editor = nullptr;
static std::string Utf8(const std::wstring& text) {
    const int size = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
        nullptr, 0, nullptr, nullptr);
    std::string result(size, '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
        result.data(), size, nullptr, nullptr);
    return result;
}
static void FocusEditor() {
    const DWORD foreground_thread = GetWindowThreadProcessId(GetForegroundWindow(), nullptr);
    const DWORD current_thread = GetCurrentThreadId();
    const bool attached = foreground_thread != current_thread &&
        AttachThreadInput(current_thread, foreground_thread, TRUE);
    SetForegroundWindow(window);
    SetActiveWindow(window);
    SetFocus(editor);
    if (attached) AttachThreadInput(current_thread, foreground_thread, FALSE);
}
static void Pump(DWORD milliseconds) {
    const auto end = GetTickCount64() + milliseconds;
    MSG message{};
    do {
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        Sleep(5);
    } while (GetTickCount64() < end);
}
static void Key(WORD key) {
    if (GetForegroundWindow() != window || GetFocus() != editor)
        throw std::runtime_error("Test editor lost focus; input stopped");
    INPUT input[2]{};
    input[0].type = input[1].type = INPUT_KEYBOARD;
    input[0].ki.wVk = input[1].ki.wVk = key;
    input[1].ki.dwFlags = KEYEVENTF_KEYUP;
    if (SendInput(2, input, sizeof(INPUT)) != 2)
        throw std::runtime_error("SendInput failed");
    Pump(70);
}
static void ShiftKey(WORD key) {
    if (GetForegroundWindow() != window || GetFocus() != editor)
        throw std::runtime_error("Test editor lost focus; input stopped");
    INPUT input[4]{};
    for (auto& item : input) item.type = INPUT_KEYBOARD;
    input[0].ki.wVk = input[3].ki.wVk = VK_SHIFT;
    input[1].ki.wVk = input[2].ki.wVk = key;
    input[2].ki.dwFlags = input[3].ki.dwFlags = KEYEVENTF_KEYUP;
    if (SendInput(4, input, sizeof(INPUT)) != 4)
        throw std::runtime_error("SendInput failed");
    Pump(70);
}
static void Type(const char* text) {
    while (*text) {
        const char character = *text++;
        switch (character) {
        case '-': Key(VK_OEM_MINUS); break;
        case ',': Key(VK_OEM_COMMA); break;
        case '.': Key(VK_OEM_PERIOD); break;
        case '/': Key(VK_OEM_2); break;
        case '[': Key(VK_OEM_4); break;
        case ']': Key(VK_OEM_6); break;
        default: Key(static_cast<WORD>(character)); break;
        }
    }
}
static std::wstring Text() {
    std::wstring text(GetWindowTextLengthW(editor) + 1, L'\0');
    text.resize(GetWindowTextW(editor, text.data(), static_cast<int>(text.size())));
    return text;
}
static void Expect(const wchar_t* label, const wchar_t* expected) {
    auto text = Text();
    std::cout << Utf8(label) << ": [" << Utf8(text) << "]\n";
    if (text != expected) throw std::runtime_error("Unexpected editor text");
}
static void ExpectContains(const wchar_t* label, std::initializer_list<std::wstring_view> parts) {
    const auto text = Text();
    std::cout << Utf8(label) << ": [" << Utf8(text) << "]\n";
    for (const auto part : parts) {
        if (text.find(part) == std::wstring::npos) throw std::runtime_error("Expected text missing");
    }
}
static HWND CandidatePopup() {
    HWND found = nullptr;
    EnumThreadWindows(GetCurrentThreadId(), [](HWND handle, LPARAM parameter) -> BOOL {
        wchar_t name[128]{};
        GetClassNameW(handle, name, 128);
        if (std::wstring_view(name) == L"CommonIME.CandidateWindow" && IsWindowVisible(handle))
            *reinterpret_cast<HWND*>(parameter) = handle;
        return TRUE;
    }, reinterpret_cast<LPARAM>(&found));
    return found;
}
static void TestSettings() {
    const auto path = commonime::UserSettings::DefaultPath();
    if (!std::filesystem::exists(path.parent_path().parent_path() / L"test-profile.marker"))
        throw std::runtime_error("Settings test requires an isolated profile");
    SetWindowTextW(editor, L"");
    Type("KANJI"); Pump(300);
    if (!CandidatePopup()) throw std::runtime_error("Default preview missing");
    commonime::UserSettings settings{false, false, false, 2, 19, 2, false};
    if (!settings.Save()) throw std::runtime_error("Cannot save test settings");
    Key(VK_SPACE); Key(VK_SPACE);
    Expect(L"active composition retains old settings", L"漢字");
    Key(VK_ESCAPE); Key(VK_ESCAPE);
    Type("KANJI"); Pump(300);
    if (CandidatePopup()) throw std::runtime_error("Disabled preview still visible");
    Key(VK_SPACE);
    if (!CandidatePopup()) throw std::runtime_error("Formal conversion window missing");
    Key(VK_SPACE);
    Expect(L"new composition uses katakana second", L"カンジ");
    const auto learningPath = path.parent_path() / L"learning.bin";
    const auto bytes = [&]() { std::ifstream file(learningPath, std::ios::binary); return std::string(std::istreambuf_iterator<char>(file), {}); };
    const auto before = bytes();
    Key(VK_RETURN);
    if (bytes() != before) throw std::runtime_error("Learning changed while disabled");
    SetWindowTextW(editor, L"");
    Type("KA"); Key(VK_OEM_COMMA); Key(VK_OEM_PERIOD);
    Expect(L"custom punctuation preedit", L"か，．");
    Key(VK_RETURN);
    Expect(L"custom punctuation commit", L"か，．");
    SetWindowTextW(editor, L"");
    Type("TOUKYO"); Key(VK_TAB);
    Expect(L"prediction disabled for Tab", L"とうきょ");
    Key(VK_ESCAPE); Key(VK_ESCAPE);
    if (!commonime::UserSettings{}.Save()) throw std::runtime_error("Cannot reset test settings");
    Type("KANJI"); Pump(300);
    if (!CandidatePopup()) throw std::runtime_error("Preview not restored at next input");
    Key(VK_SPACE); Key(VK_SPACE); Key(VK_SPACE);
    Expect(L"default katakana third restored", L"カンジ");
    Key(VK_ESCAPE); Key(VK_ESCAPE);
    std::cout << "PASS installed settings refresh, visibility, punctuation, prediction and learning\n";
}
int main(int argc, char** argv) {
    const bool replay = argc > 1 && std::string_view(argv[1]) == "replay";
    const bool settings_test = argc > 1 && std::string_view(argv[1]) == "settings";
    const bool ranking_test = argc > 1 && std::string_view(argv[1]) == "ranking";
    const bool supplemental_test = argc > 1 && std::string_view(argv[1]) == "supplemental";
    const bool daily_test = argc > 1 && std::string_view(argv[1]) == "daily";
    const bool punctuation_test = argc > 1 && std::string_view(argv[1]) == "punctuation";
    const bool assembled_test = argc > 1 && std::string_view(argv[1]) == "assembled";
    SetConsoleOutputCP(CP_UTF8);
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    LoadLibraryW(L"Msftedit.dll");
    WNDCLASSW cls{};
    cls.lpfnWndProc = DefWindowProcW;
    cls.hInstance = GetModuleHandleW(nullptr);
    cls.lpszClassName = L"CommonIMEInstalledInputTest";
    RegisterClassW(&cls);
    window = CreateWindowW(cls.lpszClassName, L"CommonIME 実入力確認（自動テスト）",
        WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT, 680, 240,
        nullptr, nullptr, cls.hInstance, nullptr);
    editor = CreateWindowExW(WS_EX_CLIENTEDGE, MSFTEDIT_CLASS, L"",
        WS_CHILD | WS_VISIBLE | ES_MULTILINE | WS_VSCROLL, 10, 10, 635, 165,
        window, nullptr, cls.hInstance, nullptr);
    ShowWindow(window, SW_SHOW);
    FocusEditor();
    Pump(500);
    ITfInputProcessorProfileMgr* profiles = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_TF_InputProcessorProfiles, nullptr,
        CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&profiles));
    TF_INPUTPROCESSORPROFILE previous{};
    bool have_previous = false;
    int result = 1;
    try {
        if ((supplemental_test || daily_test || ranking_test || punctuation_test || assembled_test) && !std::filesystem::exists(
                commonime::UserSettings::DefaultPath().parent_path().parent_path() /
                    L"test-profile.marker")) {
            throw std::runtime_error("Corpus input test requires an isolated profile");
        }
        if (FAILED(hr)) throw std::runtime_error("Cannot access TSF profiles");
        have_previous = SUCCEEDED(profiles->GetActiveProfile(GUID_TFCAT_TIP_KEYBOARD, &previous));
        const CLSID service = {0xFA78F6AB,0x26A8,0x4AC3,{0xAD,0x80,0xF9,0xED,0x2B,0x60,0xC7,0xC9}};
        const GUID profile = {0x64B4F15D,0x952C,0x4B68,{0xA6,0x71,0xE3,0xF9,0xC7,0x01,0x86,0x7B}};
        hr = profiles->ActivateProfile(TF_PROFILETYPE_INPUTPROCESSOR, 0x411,
            service, profile, nullptr, 0);
        std::cout << "ActivateProfile=0x" << std::hex << hr << std::dec << '\n';
        if (FAILED(hr)) throw std::runtime_error("Cannot activate installed CommonIME");
        Pump(500);
        FocusEditor();
        Key(VK_CONVERT);
        if (assembled_test) {
            // ひだかや is not built by the converter. Shorten the first segment to
            // ひだか (日高), choose 屋 for や, commit; the next ひだかや offers 日高屋.
            SetWindowTextW(editor, L"");
            Type("HIDAKAYA");
            Expect(L"assembled preedit", L"ひだかや");
            Key(VK_SPACE);
            if (Text() == L"日高屋") throw std::runtime_error("Isolated profile already knows 日高屋");
            Key(VK_LEFT);
            ExpectContains(L"assembled shortened segment", {L"日高"});
            ShiftKey(VK_RIGHT);
            for (int step = 0; step < 48 && Text() != L"日高屋"; ++step) Key(VK_SPACE);
            Expect(L"assembled selection", L"日高屋");
            Key(VK_RETURN);
            Expect(L"assembled committed", L"日高屋");
            for (const bool delayed : {false, true}) {
                SetWindowTextW(editor, L"");
                Type("HIDAKAYA");
                if (delayed) Pump(300);
                Key(VK_SPACE);
                Expect(delayed ? L"delayed learned assembled word" : L"immediate learned assembled word", L"日高屋");
                Key(VK_RETURN);
            }
            SetWindowTextW(editor, L"");
            Type("AKA"); Key(VK_BACK);
            Expect(L"assembled kana backspace", L"あ");
            Key(VK_ESCAPE); Key(VK_ESCAPE);
            Expect(L"assembled cancelled", L"");
        } else if (punctuation_test) {
            // Benchmark regressions (2026-10-23): the first Space must convert text
            // before punctuation, and bracketed clauses must stay visible.
            struct Case {
                const char* keys;
                const wchar_t* reading;
                std::initializer_list<std::wstring_view> parts;
            };
            for (const bool delayed : {false, true}) {
                std::cout << "punctuation delayed=" << delayed << '\n';
                for (const auto& item : {
                         Case{"KAKEIWOTASUKERUTAME,RYOUSHUNOIENIHOUKOUSHI",
                              L"かけいをたすけるため、りょうしゅのいえにほうこうし", {L"家計を助けるため、領主の家に"}},
                         Case{"KYOUHAIITENKIDESUNE.ASHITAHAAMEDESU.",
                              L"きょうはいいてんきですね。あしたはあめです。", {L"今日はいい天気ですね。明日は雨です。"}},
                         Case{"[KIMINONAHA]WOMITA", L"「きみのなは」をみた", {L"「君の名は」を見た"}},
                         Case{"HIGASHINIHONN/NISHINIHONN", L"ひがしにほん・にしにほん", {L"東日本・西日本"}},
                         Case{"KANSOU]TOKOJINTEKINAKANSOUWONOKOSHITAGA,AINSHUTAINNHA",
                              L"かんそう」とこじんてきなかんそうをのこしたが、あいんしゅたいんは",
                              {L"」と個人的な", L"アインシュタインは"}}}) {
                    SetWindowTextW(editor, L"");
                    Type(item.keys);
                    if (delayed) Pump(300);
                    Expect(L"punctuation preedit", item.reading);
                    Key(VK_SPACE);
                    ExpectContains(L"punctuation first Space", item.parts);
                    const auto converted = Text();
                    Key(VK_RETURN);
                    Expect(L"punctuation committed", converted.c_str());
                }
            }
            SetWindowTextW(editor, L"");
            Type("AKA"); Key(VK_BACK);
            Expect(L"punctuation kana backspace", L"あ");
            Key(VK_ESCAPE); Key(VK_ESCAPE);
            Expect(L"punctuation cancelled", L"");
        } else if (daily_test) {
            struct Case { const char* keys; const wchar_t* reading; const wchar_t* expected; };
            for (const auto& item : {
                     Case{"JUUBUNNNIKANETSUSHIMASHOU", L"じゅうぶんにかねつしましょう", L"十分に加熱しましょう"},
                     Case{"REITOUKONI", L"れいとうこに", L"冷凍庫に"},
                     Case{"HOREIZAIYAHOREIBAGGUWORIYOUSHIMASHOU", L"ほれいざいやほれいばっぐをりようしましょう", L"保冷剤や保冷バッグを利用しましょう"},
                     Case{"HOUTEIJIKANN", L"ほうていじかん", L"法定時間"},
                     Case{"KAGENRIRITSU", L"かげんりりつ", L"下限利率"},
                     Case{"NISSHOUJIKANN", L"にっしょうじかん", L"日照時間"},
                     Case{"KEIKAKUWOSAKUTEI", L"けいかくをさくてい", L"計画を策定"},
                     Case{"HENKANSEIDOWOAGERU", L"へんかんせいどをあげる", L"変換精度を上げる"},
                     Case{"SHINBUNNNOKIJIWOKAKU", L"しんぶんのきじをかく", L"新聞の記事を書く"}}) {
                SetWindowTextW(editor, L"");
                Type(item.keys);
                Pump(300); // Include delayed incremental candidate updates.
                Expect(L"daily preedit", item.reading);
                Key(VK_SPACE);
                Expect(L"daily first Space", item.expected);
                Key(VK_RETURN);
                Expect(L"daily committed", item.expected);
            }
            SetWindowTextW(editor, L"");
            Type("AKA"); Key(VK_BACK);
            Expect(L"daily kana backspace", L"あ");
            Key(VK_ESCAPE); Key(VK_ESCAPE);
            Expect(L"daily cancelled", L"");
        } else if (supplemental_test) {
            struct Case { const char* keys; const wchar_t* reading; const wchar_t* expected; };
            for (const auto& item : {
                     Case{"TEKIDONACHUUIKANKI", L"てきどなちゅういかんき", L"適度な注意喚起"},
                     Case{"YU-ZA-GASENTAKU", L"ゆーざーがせんたく", L"ユーザーが選択"},
                     Case{"PE-JINOBOUTOUNI", L"ぺーじのぼうとうに", L"ページの冒頭に"},
                     Case{"KONTORASUTOHI", L"こんとらすとひ", L"コントラスト比"},
                     Case{"HENKANSEIDOWOAGERU", L"へんかんせいどをあげる", L"変換精度を上げる"},
                     Case{"SHINBUNNNOKIJIWOKAKU", L"しんぶんのきじをかく", L"新聞の記事を書く"},
                     Case{"UTENKEKKOU", L"うてんけっこう", L"雨天決行"},
                     Case{"ONSHINFUTSUU", L"おんしんふつう", L"音信不通"}}) {
                SetWindowTextW(editor, L"");
                Type(item.keys);
                Pump(300); // Include delayed incremental candidate updates.
                Expect(L"supplemental preedit", item.reading);
                Key(VK_SPACE);
                Expect(L"supplemental first Space", item.expected);
                Key(VK_RETURN);
                Expect(L"supplemental committed", item.expected);
            }
            SetWindowTextW(editor, L"");
            Type("AKA"); Key(VK_BACK);
            Expect(L"supplemental kana backspace", L"あ");
            Key(VK_ESCAPE); Key(VK_ESCAPE);
            Expect(L"supplemental cancelled", L"");
        } else if (ranking_test) {
            struct Case { const char* keys; const wchar_t* reading; const wchar_t* expected; };
            for (const bool delayed : {false, true}) {
                std::cout << "ranking delayed=" << delayed << '\n';
                for (const auto& item : {
                         Case{"HENKANSEIDOWOAGERU", L"へんかんせいどをあげる", L"変換精度を上げる"},
                         Case{"SHINBUNNNOKIJIWOKAKU", L"しんぶんのきじをかく", L"新聞の記事を書く"},
                         Case{"UTENKEKKOU", L"うてんけっこう", L"雨天決行"},
                         Case{"ONSHINFUTSUU", L"おんしんふつう", L"音信不通"},
                         Case{"NANNIDO", L"なんいど", L"難易度"}}) {
                    SetWindowTextW(editor, L"");
                    Type(item.keys);
                    if (delayed) Pump(300);
                    Expect(L"ranking preedit", item.reading);
                    Key(VK_SPACE);
                    Expect(L"ranking first conversion", item.expected);
                    Key(VK_RETURN);
                    Expect(L"ranking committed", item.expected);
                }
            }
            SetWindowTextW(editor, L"");
            Type("NANNIDO"); Pump(300); Key(VK_SPACE);
            Expect(L"unchanged reading precedes correction", L"難易度");
            for (int step = 0; step < 80 && Text() != L"難易"; ++step) Key(VK_SPACE);
            Expect(L"deferred correction is selectable", L"難易");
            Key(VK_ESCAPE);
            Expect(L"correction cancellation restores reading", L"なんいど");
            Key(VK_ESCAPE);
            Expect(L"ranking cancelled", L"");
            Type("AKA"); Key(VK_BACK);
            Expect(L"ranking kana backspace", L"あ");
            Key(VK_ESCAPE); Key(VK_ESCAPE);
            Expect(L"ranking backspace test cancelled", L"");
        } else {
        Type("KYOU");
        Expect(L"uncommitted hiragana", L"きょう");
        Key(VK_SPACE);
        Key(VK_RETURN);
        Expect(L"converted and committed", replay ? L"強" : L"今日");
        if (!replay) {
            SetWindowTextW(editor, L"");
            Type("KYOU");
            Key(VK_SPACE);
            Key(VK_SPACE);
            Key(VK_RETURN);
            Expect(L"alternate selected and learned", L"強");
            SetWindowTextW(editor, L"");
            Type("KYOU");
            Key(VK_SPACE);
            Key(VK_RETURN);
            Expect(L"learned preview survives first Space", L"強");
        }
        SetWindowTextW(editor, L"");
        Type("AKA");
        Key(VK_BACK);
        Expect(L"kana backspace", L"あ");
        Key(VK_ESCAPE);
        Key(VK_ESCAPE);
        Expect(L"cancelled", L"");
        for (const bool delayed : {false, true}) {
            Type("KYOU");
            if (delayed) Pump(300);
            Key(VK_SPACE);
            Key(VK_SPACE);
            Key(VK_SPACE);
            Expect(delayed ? L"delayed literal katakana is third" : L"immediate literal katakana is third", L"キョウ");
            Key(VK_ESCAPE);
            Key(VK_ESCAPE);
            Expect(L"katakana test cancelled without learning", L"");
        }
        Type("KANJI");
        Key(VK_SPACE);
        Expect(L"common word is first", L"感じ");
        Key(VK_SPACE);
        Expect(L"common kanji is second", L"漢字");
        Key(VK_ESCAPE);
        Key(VK_ESCAPE);
        Type("TEIJUNNI");
        Expect(L"compound reading", L"ていじゅんい");
        Key(VK_SPACE);
        Key(VK_RETURN);
        Expect(L"productive compound is first and commits", L"低順位");
        SetWindowTextW(editor, L"");
        Type("TEIJUNNI");
        Key(VK_SPACE);
        Key(VK_SPACE);
        Key(VK_SPACE);
        Expect(L"compound literal katakana is third", L"テイジュンイ");
        Key(VK_SPACE);
        Expect(L"valid split precedes orphan inflection", L"体順位");
        Key(VK_ESCAPE);
        Key(VK_ESCAPE);
        Type("KYOUIRASHITE");
        Key(VK_SPACE);
        Key(VK_RETURN);
        Expect(L"natural continuation survives guard", L"今日いらして");
        if (settings_test) TestSettings();
        }
        HMODULE module = GetModuleHandleW(L"CommonIme.dll");
        wchar_t path[MAX_PATH]{};
        if (!module || !GetModuleFileNameW(module, path, MAX_PATH))
            throw std::runtime_error("Installed CommonIME module not loaded");
        std::cout << "loaded=" << Utf8(path) << '\n';
        std::cout << "PASS installed TSF keyboard-input smoke test\n";
        result = 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << '\n';
    }
    if (profiles) {
        if (have_previous) profiles->ActivateProfile(previous.dwProfileType, previous.langid,
            previous.clsid, previous.guidProfile, previous.hkl, 0);
        profiles->Release();
    }
    DestroyWindow(window);
    CoUninitialize();
    return result;
}
