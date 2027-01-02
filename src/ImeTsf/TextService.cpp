#include "TextService.h"

#include <Windows.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <iterator>
#include <limits>
#include <new>
#include <span>
#include <utility>

#include "Guids.h"
#include "Module.h"
#include "Resource.h"

namespace commonime::tsf {
namespace {

constexpr LONG kMaximumPrecedingLineContext = 128;
constexpr WPARAM kAlternativeConvertVirtualKey = 0xFF;
constexpr WPARAM kAlternativeNonConvertVirtualKey = VK_OEM_PA1;

[[nodiscard]] bool IsPressed(int virtual_key) noexcept {
    return (GetKeyState(virtual_key) & 0x8000) != 0;
}

[[nodiscard]] bool IsInputModeKey(WPARAM key) noexcept {
    return key == VK_KANJI || key == VK_OEM_AUTO || key == VK_OEM_ENLW ||
           (key == VK_OEM_3 && IsPressed(VK_MENU)) ||
           key == VK_IME_ON || key == VK_IME_OFF ||
           key == VK_CONVERT || key == VK_NONCONVERT ||
           key == kAlternativeConvertVirtualKey || key == kAlternativeNonConvertVirtualKey;
}

[[nodiscard]] bool IsModifierKey(WPARAM key) noexcept {
    switch (key) {
    case VK_SHIFT:
    case VK_LSHIFT:
    case VK_RSHIFT:
    case VK_CONTROL:
    case VK_LCONTROL:
    case VK_RCONTROL:
    case VK_MENU:
    case VK_LMENU:
    case VK_RMENU:
    case VK_LWIN:
    case VK_RWIN:
        return true;
    default:
        return false;
    }
}

#ifdef _DEBUG
void AppendKeyDiagnostic(const char* event, WPARAM key, HRESULT result) noexcept {
    wchar_t local_app_data[32768]{};
    const DWORD local_app_data_length = GetEnvironmentVariableW(
        L"LOCALAPPDATA", local_app_data, static_cast<DWORD>(std::size(local_app_data)));
    if (local_app_data_length == 0 || local_app_data_length >= std::size(local_app_data)) {
        return;
    }

    std::wstring directory(local_app_data, local_app_data_length);
    directory += L"\\CommonIME";
    CreateDirectoryW(directory.c_str(), nullptr);
    const std::wstring path = directory + L"\\key-diagnostics.log";
    const HANDLE file = CreateFileW(
        path.c_str(),
        FILE_APPEND_DATA,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_ALWAYS,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return;
    }

    SYSTEMTIME now{};
    GetLocalTime(&now);
    char line[256]{};
    const int line_length = sprintf_s(
        line,
        "%04u-%02u-%02u %02u:%02u:%02u.%03u pid=%lu tid=%lu event=%s key=0x%04llX result=0x%08lX\r\n",
        now.wYear,
        now.wMonth,
        now.wDay,
        now.wHour,
        now.wMinute,
        now.wSecond,
        now.wMilliseconds,
        GetCurrentProcessId(),
        GetCurrentThreadId(),
        event,
        static_cast<unsigned long long>(key),
        static_cast<unsigned long>(result));
    if (line_length > 0) {
        DWORD bytes_written = 0;
        WriteFile(file, line, static_cast<DWORD>(line_length), &bytes_written, nullptr);
    }
    CloseHandle(file);
}
#else
void AppendKeyDiagnostic(const char*, WPARAM, HRESULT) noexcept {}
#endif

[[nodiscard]] bool IsCharacterKey(WPARAM key) noexcept {
    if ((key >= L'A' && key <= L'Z') || (key >= L'0' && key <= L'9')) {
        return true;
    }
    switch (key) {
    case VK_OEM_1:
    case VK_OEM_PLUS:
    case VK_OEM_COMMA:
    case VK_OEM_MINUS:
    case VK_OEM_PERIOD:
    case VK_OEM_2:
    case VK_OEM_3:
    case VK_OEM_4:
    case VK_OEM_5:
    case VK_OEM_6:
    case VK_OEM_7:
    case VK_OEM_8:
    case VK_OEM_102:
        return true;
    default:
        return false;
    }
}

[[nodiscard]] wchar_t FallbackCharacterForKey(WPARAM key, bool shift) noexcept {
    if (key >= L'A' && key <= L'Z') {
        return shift ? static_cast<wchar_t>(key)
                     : static_cast<wchar_t>(key - L'A' + L'a');
    }
    if (key >= L'0' && key <= L'9' && !shift) {
        return static_cast<wchar_t>(key);
    }
    switch (key) {
    case VK_OEM_7:
        return shift ? L'"' : L'\'';
    case VK_OEM_MINUS:
        return shift ? L'=' : L'-';
    case VK_OEM_COMMA:
        return shift ? L'<' : L',';
    case VK_OEM_PERIOD:
        return shift ? L'>' : L'.';
    case VK_OEM_2:
        return shift ? L'?' : L'/';
    case VK_OEM_4:
        return shift ? L'{' : L'[';
    case VK_OEM_6:
        return shift ? L'}' : L']';
    default:
        return L'\0';
    }
}

[[nodiscard]] wchar_t CharacterForKey(WPARAM key, bool shift) noexcept {
    if (!IsCharacterKey(key)) {
        return L'\0';
    }

    BYTE keyboard_state[256]{};
    if (GetKeyboardState(keyboard_state)) {
        keyboard_state[VK_SHIFT] = shift ? 0x80 : 0;
        keyboard_state[VK_LSHIFT] = shift ? 0x80 : 0;
        keyboard_state[VK_RSHIFT] = shift ? 0x80 : 0;
        keyboard_state[VK_CONTROL] = 0;
        keyboard_state[VK_LCONTROL] = 0;
        keyboard_state[VK_RCONTROL] = 0;
        keyboard_state[VK_MENU] = 0;
        keyboard_state[VK_LMENU] = 0;
        keyboard_state[VK_RMENU] = 0;
        const HKL keyboard_layout = GetKeyboardLayout(0);
        const UINT scan_code = MapVirtualKeyExW(
            static_cast<UINT>(key), MAPVK_VK_TO_VSC, keyboard_layout);
        wchar_t translated[4]{};
        const int count = ToUnicodeEx(
            static_cast<UINT>(key),
            scan_code,
            keyboard_state,
            translated,
            static_cast<int>(std::size(translated)),
            0,
            keyboard_layout);
        if (count == 1 && translated[0] >= L' ' && translated[0] != 0x7f) {
            return translated[0];
        }
    }
    return FallbackCharacterForKey(key, shift);
}

[[nodiscard]] std::span<const std::byte> EmbeddedResource(WORD identifier) noexcept {
    if (g_module_instance == nullptr) {
        return {};
    }
    HRSRC resource = FindResourceW(
        g_module_instance, MAKEINTRESOURCEW(identifier), RT_RCDATA);
    if (resource == nullptr) {
        return {};
    }
    const DWORD size = SizeofResource(g_module_instance, resource);
    HGLOBAL loaded = LoadResource(g_module_instance, resource);
    if (loaded == nullptr || size == 0) {
        return {};
    }
    const auto* data = static_cast<const std::byte*>(LockResource(loaded));
    return data == nullptr ? std::span<const std::byte>{}
                           : std::span<const std::byte>{data, static_cast<std::size_t>(size)};
}

enum class DisplayAttributeKind {
    Input,
    Converted,
    Target,
};

[[nodiscard]] TF_DISPLAYATTRIBUTE DefaultDisplayAttribute(DisplayAttributeKind kind) noexcept {
    TF_DISPLAYATTRIBUTE attribute{};
    attribute.crText.type = TF_CT_NONE;
    attribute.crBk.type = TF_CT_NONE;
    switch (kind) {
    case DisplayAttributeKind::Target:
        attribute.lsStyle = TF_LS_SOLID;
        attribute.fBoldLine = TRUE;
        attribute.crLine.type = TF_CT_SYSCOLOR;
        attribute.crLine.nIndex = COLOR_HIGHLIGHT;
        attribute.bAttr = TF_ATTR_TARGET_CONVERTED;
        break;
    case DisplayAttributeKind::Converted:
        attribute.lsStyle = TF_LS_SOLID;
        attribute.fBoldLine = FALSE;
        attribute.crLine.type = TF_CT_SYSCOLOR;
        attribute.crLine.nIndex = COLOR_WINDOWTEXT;
        attribute.bAttr = TF_ATTR_CONVERTED;
        break;
    case DisplayAttributeKind::Input:
    default:
        attribute.lsStyle = TF_LS_DOT;
        attribute.fBoldLine = FALSE;
        attribute.crLine.type = TF_CT_SYSCOLOR;
        attribute.crLine.nIndex = COLOR_WINDOWTEXT;
        attribute.bAttr = TF_ATTR_INPUT;
        break;
    }
    return attribute;
}

class DisplayAttributeInfo final : public ITfDisplayAttributeInfo {
public:
    DisplayAttributeInfo(GUID guid, const wchar_t* description, DisplayAttributeKind kind)
        : guid_(guid), description_(description), default_attribute_(DefaultDisplayAttribute(kind)),
          attribute_(default_attribute_) {}

    STDMETHODIMP QueryInterface(REFIID interface_id, void** object) override {
        if (object == nullptr) return E_POINTER;
        *object = nullptr;
        if (interface_id != IID_IUnknown && interface_id != IID_ITfDisplayAttributeInfo) {
            return E_NOINTERFACE;
        }
        *object = static_cast<ITfDisplayAttributeInfo*>(this);
        AddRef();
        return S_OK;
    }
    STDMETHODIMP_(ULONG) AddRef() override {
        return static_cast<ULONG>(InterlockedIncrement(&reference_count_));
    }
    STDMETHODIMP_(ULONG) Release() override {
        const LONG count = InterlockedDecrement(&reference_count_);
        if (count == 0) delete this;
        return static_cast<ULONG>(count);
    }
    STDMETHODIMP GetGUID(GUID* guid) override {
        if (guid == nullptr) return E_POINTER;
        *guid = guid_;
        return S_OK;
    }
    STDMETHODIMP GetDescription(BSTR* description) override {
        if (description == nullptr) return E_POINTER;
        *description = SysAllocString(description_);
        return *description != nullptr ? S_OK : E_OUTOFMEMORY;
    }
    STDMETHODIMP GetAttributeInfo(TF_DISPLAYATTRIBUTE* attribute) override {
        if (attribute == nullptr) return E_POINTER;
        *attribute = attribute_;
        return S_OK;
    }
    STDMETHODIMP SetAttributeInfo(const TF_DISPLAYATTRIBUTE* attribute) override {
        if (attribute == nullptr) return E_POINTER;
        attribute_ = *attribute;
        return S_OK;
    }
    STDMETHODIMP Reset() override {
        attribute_ = default_attribute_;
        return S_OK;
    }

private:
    ~DisplayAttributeInfo() = default;
    LONG reference_count_ = 1;
    GUID guid_{};
    const wchar_t* description_ = nullptr;
    TF_DISPLAYATTRIBUTE default_attribute_{};
    TF_DISPLAYATTRIBUTE attribute_{};
};

[[nodiscard]] HRESULT CreateDisplayAttributeInfo(
    REFGUID guid, ITfDisplayAttributeInfo** info) {
    if (info == nullptr) return E_POINTER;
    *info = nullptr;
    DisplayAttributeKind kind = DisplayAttributeKind::Input;
    const wchar_t* description = nullptr;
    if (IsEqualGUID(guid, kTargetDisplayAttributeGuid)) {
        kind = DisplayAttributeKind::Target;
        description = L"CommonIME active segment";
    } else if (IsEqualGUID(guid, kConvertedDisplayAttributeGuid)) {
        kind = DisplayAttributeKind::Converted;
        description = L"CommonIME converted segment";
    } else if (IsEqualGUID(guid, kInputDisplayAttributeGuid)) {
        kind = DisplayAttributeKind::Input;
        description = L"CommonIME composition";
    } else {
        return E_INVALIDARG;
    }
    auto* created = new (std::nothrow) DisplayAttributeInfo(guid, description, kind);
    if (created == nullptr) return E_OUTOFMEMORY;
    *info = created;
    return S_OK;
}

class DisplayAttributeEnumerator final : public IEnumTfDisplayAttributeInfo {
public:
    explicit DisplayAttributeEnumerator(ULONG index = 0) : index_(index) {}

    STDMETHODIMP QueryInterface(REFIID interface_id, void** object) override {
        if (object == nullptr) return E_POINTER;
        *object = nullptr;
        if (interface_id != IID_IUnknown && interface_id != IID_IEnumTfDisplayAttributeInfo) {
            return E_NOINTERFACE;
        }
        *object = static_cast<IEnumTfDisplayAttributeInfo*>(this);
        AddRef();
        return S_OK;
    }
    STDMETHODIMP_(ULONG) AddRef() override {
        return static_cast<ULONG>(InterlockedIncrement(&reference_count_));
    }
    STDMETHODIMP_(ULONG) Release() override {
        const LONG count = InterlockedDecrement(&reference_count_);
        if (count == 0) delete this;
        return static_cast<ULONG>(count);
    }
    STDMETHODIMP Clone(IEnumTfDisplayAttributeInfo** enumerator) override {
        if (enumerator == nullptr) return E_POINTER;
        *enumerator = new (std::nothrow) DisplayAttributeEnumerator(index_);
        return *enumerator != nullptr ? S_OK : E_OUTOFMEMORY;
    }
    STDMETHODIMP Next(
        ULONG count, ITfDisplayAttributeInfo** info, ULONG* fetched) override {
        if (info == nullptr || (count != 1 && fetched == nullptr)) return E_POINTER;
        ULONG output_count = 0;
        constexpr GUID attributes[]{
            kInputDisplayAttributeGuid,
            kConvertedDisplayAttributeGuid,
            kTargetDisplayAttributeGuid};
        while (output_count < count && index_ < std::size(attributes)) {
            if (SUCCEEDED(CreateDisplayAttributeInfo(attributes[index_], &info[output_count]))) {
                ++output_count;
            }
            ++index_;
        }
        if (fetched != nullptr) *fetched = output_count;
        return output_count == count ? S_OK : S_FALSE;
    }
    STDMETHODIMP Reset() override {
        index_ = 0;
        return S_OK;
    }
    STDMETHODIMP Skip(ULONG count) override {
        constexpr ULONG kAttributeCount = 3;
        const ULONG remaining = kAttributeCount - (std::min)(index_, kAttributeCount);
        index_ += (std::min)(count, remaining);
        return count <= remaining ? S_OK : S_FALSE;
    }

private:
    ~DisplayAttributeEnumerator() = default;
    LONG reference_count_ = 1;
    ULONG index_ = 0;
};

}  // namespace

class ModeIndicatorEditSession final : public ITfEditSession {
public:
    ModeIndicatorEditSession(TextService* service, ITfContext* context, bool open)
        : service_(service), context_(context), open_(open) {
        service_->AddRef();
        context_->AddRef();
    }

    STDMETHODIMP QueryInterface(REFIID interface_id, void** object) override {
        if (object == nullptr) return E_POINTER;
        *object = nullptr;
        if (interface_id != IID_IUnknown && interface_id != IID_ITfEditSession) {
            return E_NOINTERFACE;
        }
        *object = static_cast<ITfEditSession*>(this);
        AddRef();
        return S_OK;
    }

    STDMETHODIMP_(ULONG) AddRef() override {
        return static_cast<ULONG>(InterlockedIncrement(&reference_count_));
    }

    STDMETHODIMP_(ULONG) Release() override {
        const LONG count = InterlockedDecrement(&reference_count_);
        if (count == 0) delete this;
        return static_cast<ULONG>(count);
    }

    STDMETHODIMP DoEditSession(TfEditCookie edit_cookie) override {
        return service_->ShowModeIndicatorAtSelection(edit_cookie, context_, open_);
    }

private:
    ~ModeIndicatorEditSession() {
        context_->Release();
        service_->Release();
    }

    LONG reference_count_ = 1;
    TextService* service_ = nullptr;
    ITfContext* context_ = nullptr;
    bool open_ = true;
};

class CandidateLayoutEditSession final : public ITfEditSession {
public:
    CandidateLayoutEditSession(TextService* service, ITfContext* context)
        : service_(service), context_(context) {
        service_->AddRef();
        context_->AddRef();
    }

    STDMETHODIMP QueryInterface(REFIID interface_id, void** object) override {
        if (object == nullptr) return E_POINTER;
        *object = nullptr;
        if (interface_id != IID_IUnknown && interface_id != IID_ITfEditSession) {
            return E_NOINTERFACE;
        }
        *object = static_cast<ITfEditSession*>(this);
        AddRef();
        return S_OK;
    }

    STDMETHODIMP_(ULONG) AddRef() override {
        return static_cast<ULONG>(InterlockedIncrement(&reference_count_));
    }

    STDMETHODIMP_(ULONG) Release() override {
        const LONG count = InterlockedDecrement(&reference_count_);
        if (count == 0) delete this;
        return static_cast<ULONG>(count);
    }

    STDMETHODIMP DoEditSession(TfEditCookie edit_cookie) override {
        return service_->RetryCandidateWindow(edit_cookie, context_);
    }

private:
    ~CandidateLayoutEditSession() {
        context_->Release();
        service_->Release();
    }

    LONG reference_count_ = 1;
    TextService* service_ = nullptr;
    ITfContext* context_ = nullptr;
};

TextService::TextService()
    : suggestion_timer_(g_module_instance, OnSuggestionTimer, this),
      live_timer_(g_module_instance, OnLiveTimer, this),
      live_hint_timer_(g_module_instance, OnLiveHintTimer, this),
      next_word_timer_(g_module_instance, OnNextWordTimeout, this) {
    ++g_object_count;
    candidate_window_.SetSelectionCallback(OnCandidateClicked, this);
    candidate_window_.SetFilterCallback(OnFilterClicked, this);
    candidate_window_.SetNavigateCallback(OnCandidateNavigated, this);
    converter_.Reset(EmbeddedResource(IDR_UNIDIC_DICTIONARY));
    converter_.ResetLanguageModel(EmbeddedResource(IDR_LANGUAGE_MODEL));
    converter_.ResetReranker(EmbeddedResource(IDR_RERANKER_MODEL));
    converter_.ResetNeuralReranker(EmbeddedResource(IDR_NEURAL_RERANKER_MODEL));
    converter_.ResetTransformerReranker(EmbeddedResource(IDR_TRANSFORMER_RERANKER_MODEL));
    converter_.ResetTopicEmbeddings(EmbeddedResource(IDR_TOPIC_EMBEDDINGS));
    converter_.SetUserDictionary(&user_dictionary_);
}

TextService::~TextService() {
    if (thread_manager_ != nullptr) {
        Deactivate();
    }
    --g_object_count;
}

HRESULT TextService::CreateInstance(IUnknown* outer, REFIID interface_id, void** object) {
    if (object == nullptr) {
        return E_POINTER;
    }
    *object = nullptr;
    if (outer != nullptr) {
        return CLASS_E_NOAGGREGATION;
    }

    auto* service = new (std::nothrow) TextService();
    if (service == nullptr) {
        return E_OUTOFMEMORY;
    }
    const HRESULT result = service->QueryInterface(interface_id, object);
    service->Release();
    return result;
}

STDMETHODIMP TextService::QueryInterface(REFIID interface_id, void** object) {
    if (object == nullptr) {
        return E_POINTER;
    }
    *object = nullptr;

    if (interface_id == IID_IUnknown || interface_id == IID_ITfTextInputProcessor ||
        interface_id == IID_ITfTextInputProcessorEx) {
        *object = static_cast<ITfTextInputProcessorEx*>(this);
    } else if (interface_id == IID_ITfKeyEventSink) {
        *object = static_cast<ITfKeyEventSink*>(this);
    } else if (interface_id == IID_ITfCompositionSink) {
        *object = static_cast<ITfCompositionSink*>(this);
    } else if (interface_id == IID_ITfTextLayoutSink) {
        *object = static_cast<ITfTextLayoutSink*>(this);
    } else if (interface_id == IID_ITfDisplayAttributeProvider) {
        *object = static_cast<ITfDisplayAttributeProvider*>(this);
    } else {
        return E_NOINTERFACE;
    }

    AddRef();
    return S_OK;
}

STDMETHODIMP_(ULONG) TextService::AddRef() {
    return ++reference_count_;
}

STDMETHODIMP_(ULONG) TextService::Release() {
    const ULONG count = --reference_count_;
    if (count == 0) {
        delete this;
    }
    return count;
}

STDMETHODIMP TextService::EnumDisplayAttributeInfo(
    IEnumTfDisplayAttributeInfo** enumerator) {
    if (enumerator == nullptr) return E_POINTER;
    *enumerator = new (std::nothrow) DisplayAttributeEnumerator();
    return *enumerator != nullptr ? S_OK : E_OUTOFMEMORY;
}

STDMETHODIMP TextService::GetDisplayAttributeInfo(
    REFGUID guid, ITfDisplayAttributeInfo** info) {
    return CreateDisplayAttributeInfo(guid, info);
}

STDMETHODIMP TextService::Activate(ITfThreadMgr* thread_manager, TfClientId client_id) {
    return ActivateEx(thread_manager, client_id, 0);
}

STDMETHODIMP TextService::ActivateEx(ITfThreadMgr* thread_manager, TfClientId client_id, DWORD flags) {
    UNREFERENCED_PARAMETER(flags);
    if (thread_manager == nullptr || thread_manager_ != nullptr) {
        return E_INVALIDARG;
    }

    ITfKeystrokeMgr* keystroke_manager = nullptr;
    HRESULT result = thread_manager->QueryInterface(IID_PPV_ARGS(&keystroke_manager));
    if (FAILED(result)) {
        return result;
    }

    result = keystroke_manager->AdviseKeyEventSink(client_id, this, TRUE);
    if (FAILED(result)) {
        keystroke_manager->Release();
        return result;
    }

    thread_manager_ = thread_manager;
    foreground_ = true;
    thread_manager_->AddRef();
    client_id_ = client_id;
    InitializeDisplayAttributeAtoms();
    RegisterPreservedKeys(keystroke_manager);
    keystroke_manager->Release();
    input_mode_item_ = new (std::nothrow) InputModeLangBarItem(this);
    if (input_mode_item_ != nullptr &&
        FAILED(input_mode_item_->AddToLanguageBar(thread_manager_))) {
        input_mode_item_->Release();
        input_mode_item_ = nullptr;
    }
    // Selecting CommonIME starts in Japanese input mode.  The preserved toggle
    // key remains available after the compartment is closed.
    SetKeyboardOpen(true);
    ShowModeIndicator(nullptr, true);
    return S_OK;
}

STDMETHODIMP TextService::Deactivate() {
    suggestion_timer_.Close();
    live_timer_.Close();
    live_hint_timer_.Close();
    next_word_timer_.Close();
    if (thread_manager_ == nullptr) {
        return S_OK;
    }

    if (composition_ != nullptr && composition_context_ != nullptr) {
        RequestEdit(composition_context_, EditAction::Commit, FinalText());
    }

    ITfKeystrokeMgr* keystroke_manager = nullptr;
    if (SUCCEEDED(thread_manager_->QueryInterface(IID_PPV_ARGS(&keystroke_manager)))) {
        UnregisterPreservedKeys(keystroke_manager);
        keystroke_manager->UnadviseKeyEventSink(client_id_);
        keystroke_manager->Release();
    }

    candidate_window_.Hide();
    mode_indicator_window_.Hide();
    if (input_mode_item_ != nullptr) {
        input_mode_item_->RemoveFromLanguageBar(thread_manager_);
        input_mode_item_->Release();
        input_mode_item_ = nullptr;
    }
    ClearCompositionReferences();
    ResetInput();
    ClearCommittedLineContext();
    thread_manager_->Release();
    thread_manager_ = nullptr;
    client_id_ = TF_CLIENTID_NULL;
    return S_OK;
}

STDMETHODIMP TextService::OnSetFocus(BOOL foreground) {
    foreground_ = foreground != FALSE;
    if (!foreground) {
        suggestion_timer_.Cancel();
        live_timer_.Cancel();
        CancelLiveHint();
        ClearNextWordCandidates();
        candidate_window_.Hide();
        mode_indicator_window_.Hide();
    } else if (live_mode_ && composition_ != nullptr && !live_editing_ &&
               !display_override_.has_value() && conversion_.IsActive() &&
               conversion_.Reading() == composer_.CurrentText()) {
        ScheduleLiveHint(LiveHintDelayMs());
    } else if (!live_mode_ && composition_ != nullptr && !IsConverting() && !incremental_suggestions_ready_) {
        suggestion_timer_.Schedule();
    }
    return S_OK;
}

STDMETHODIMP TextService::OnTestKeyDown(ITfContext* context, WPARAM key, LPARAM flags, BOOL* eaten) {
    UNREFERENCED_PARAMETER(context);
    UNREFERENCED_PARAMETER(flags);
    if (eaten == nullptr) {
        return E_POINTER;
    }
    if (!IsInputModeKey(key) && !IsModifierKey(key) && mode_indicator_window_.IsVisible()) {
        mode_indicator_window_.Hide();
    }
    const ClassifiedKey classified = ClassifyKey(key);
    *eaten = classified.command != KeyCommand::None;
    // TSF does not call OnKeyDown when OnTestKeyDown leaves *eaten = FALSE,
    // so dismiss passive next-word suggestions and stale line context here.
    if (!*eaten && !IsModifierKey(key)) {
        ClearNextWordCandidates();
        switch (key) {
        case VK_RETURN:
        case VK_BACK:
        case VK_DELETE:
        case VK_LEFT:
        case VK_RIGHT:
        case VK_UP:
        case VK_DOWN:
        case VK_HOME:
        case VK_END:
        case VK_PRIOR:
        case VK_NEXT:
        case VK_TAB:
        case VK_ESCAPE:
            ClearCommittedLineContext();
            break;
        default:
            break;
        }
    }
    if (IsInputModeKey(key)) {
        AppendKeyDiagnostic("test-key-down", key, *eaten ? S_OK : S_FALSE);
    }
    return S_OK;
}

STDMETHODIMP TextService::OnTestKeyUp(ITfContext* context, WPARAM key, LPARAM flags, BOOL* eaten) {
    UNREFERENCED_PARAMETER(context);
    UNREFERENCED_PARAMETER(key);
    UNREFERENCED_PARAMETER(flags);
    if (eaten == nullptr) {
        return E_POINTER;
    }
    *eaten = FALSE;
    return S_OK;
}

STDMETHODIMP TextService::OnKeyDown(ITfContext* context, WPARAM key, LPARAM flags, BOOL* eaten) {
    UNREFERENCED_PARAMETER(flags);
    if (context == nullptr || eaten == nullptr) {
        return E_POINTER;
    }

    const ClassifiedKey classified = ClassifyKey(key);
    *eaten = classified.command != KeyCommand::None;
    if (IsInputModeKey(key)) {
        AppendKeyDiagnostic("key-down", key, *eaten ? S_OK : S_FALSE);
    }
    if (!*eaten) {
        ClearNextWordCandidates();
        switch (key) {
        case VK_RETURN:
        case VK_BACK:
        case VK_DELETE:
        case VK_LEFT:
        case VK_RIGHT:
        case VK_UP:
        case VK_DOWN:
        case VK_HOME:
        case VK_END:
        case VK_PRIOR:
        case VK_NEXT:
        case VK_TAB:
            ClearCommittedLineContext();
            break;
        default:
            break;
        }
        return S_OK;
    }
    if (classified.command != KeyCommand::ToggleInput &&
        classified.command != KeyCommand::InputOn &&
        classified.command != KeyCommand::InputOff &&
        mode_indicator_window_.IsVisible()) {
        mode_indicator_window_.Hide();
    }

    if (classified.command != KeyCommand::SelectNumberedCandidate || IsComposing()) {
        ClearNextWordCandidates();
    }

    switch (classified.command) {
    case KeyCommand::Character: {
        // Typing while converting commits the conversion in normal mode.
        // In live conversion mode, keep modified segments locked and resume
        // live input seamlessly instead of committing.
        std::wstring committed_text;
        if (live_mode_ && live_editing_) {
            live_editing_ = false;
            CancelLiveHint();
            candidate_window_.Hide();
            display_override_.reset();
            explicit_katakana_ = false;
        } else if (IsConverting() && !IsPredicting()) {
            committed_text = FinalText();
            candidate_window_.Hide();
            composer_.Clear();
            ClearCandidates();
            display_override_.reset();
        }
        if (composer_.Empty()) {
            settings_ = commonime::UserSettings::Load();
            converter_.SetSettings(settings_);
            composer_.SetSettings(settings_);
            learning_.SetLearningEnabled(settings_.learn);
            candidate_window_.SetFontSize(settings_.font_size);
            candidate_window_.SetEnglishUi(settings_.UseEnglishUi());
            live_mode_ = settings_.live_conversion;
            live_editing_ = false;
            live_hint_visible_ = false;
            live_converted_reading_.clear();
        }
        if (!live_mode_) {
            conversion_.Clear();
        }
        display_override_.reset();
        explicit_katakana_ = false;
        composer_.Push(classified.character);
        if (!committed_text.empty()) {
            // The edit session refreshes the preceding context and candidates.
            incremental_candidates_.clear();
            RequestCommitAndContinue(context, std::move(committed_text), DisplayText());
            break;
        }
        if (live_mode_) {
            CancelLiveHint();
            incremental_candidates_.clear();
            if (composition_ != nullptr) {
                UpdateLiveConversion(false);
            }
            RequestEdit(context, EditAction::Update, DisplayText());
            break;
        }
        // The first edit session captures the preceding text context and then
        // refreshes candidates.  Converting here as well would do the same
        // dictionary search twice for the first character of every composition.
        if (composition_ != nullptr) {
            RefreshIncrementalCandidates();
        } else {
            incremental_candidates_.clear();
        }
        RequestEdit(context, EditAction::Update, DisplayText());
        break;
    }
    case KeyCommand::FullwidthSpace:
        RequestEdit(context, EditAction::Commit, L"　");
        break;
    case KeyCommand::Backspace:
        if (live_mode_) {
            live_timer_.Cancel();
            CancelLiveHint();
            live_editing_ = false;
            display_override_.reset();
            explicit_katakana_ = false;
            candidate_window_.Hide();
            composer_.Pop();
            if (composer_.Empty()) {
                RequestEdit(context, EditAction::Cancel, {});
            } else {
                UpdateLiveConversion(false);
                RequestEdit(context, EditAction::Update, DisplayText());
            }
            break;
        }
        if (IsConverting()) {
            ClearCandidates();
            display_override_ = composer_.FinalizedHiragana();
            RefreshIncrementalCandidates();
            RequestEdit(context, EditAction::Update, *display_override_);
            break;
        }
        ClearCandidates();
        display_override_.reset();
        composer_.Pop();
        if (composer_.Empty()) {
            RequestEdit(context, EditAction::Cancel, {});
        } else {
            RefreshIncrementalCandidates();
            RequestEdit(context, EditAction::Update, DisplayText());
        }
        break;
    case KeyCommand::Commit:
        live_timer_.Cancel();
        CancelLiveHint();
        if (live_mode_) {
            if (!display_override_.has_value()) {
                UpdateLiveConversion(true);
                conversion_.LearnSelectedCandidates();
            } else if (explicit_katakana_) {
                const auto reading = composer_.FinalizedHiragana();
                if (!reading.empty() && *display_override_ != reading &&
                    *display_override_ == commonime::RomajiComposer::ToKatakana(reading)) {
                    const commonime::LearnedCandidate selected[]{{reading, *display_override_, {}}};
                    learning_.Learn(selected);
                }
            } else if (IsConverting()) {
                conversion_.LearnSelectedCandidates();
            }
            explicit_katakana_ = false;
            RequestEdit(context, EditAction::Commit, FinalText());
            break;
        }
        if (IsConverting()) {
            conversion_.LearnSelectedCandidates();
        } else if (explicit_katakana_ && display_override_) {
            const auto reading = composer_.FinalizedHiragana();
            if (!reading.empty() && *display_override_ != reading &&
                *display_override_ == commonime::RomajiComposer::ToKatakana(reading)) {
                const commonime::LearnedCandidate selected[]{{reading, *display_override_, {}}};
                learning_.Learn(selected);
            }
        }
        explicit_katakana_ = false;
        RequestEdit(context, EditAction::Commit, FinalText());
        break;
    case KeyCommand::Cancel:
        live_timer_.Cancel();
        CancelLiveHint();
        if (live_mode_ && live_editing_) {
            live_editing_ = false;
            display_override_.reset();
            candidate_window_.Hide();
            RequestEdit(context, EditAction::Update, DisplayText());
            break;
        }
        if (IsConverting()) {
            ClearCandidates();
            display_override_ = composer_.FinalizedHiragana();
            RefreshIncrementalCandidates();
            RequestEdit(context, EditAction::Update, *display_override_);
        } else {
            RequestEdit(context, EditAction::Cancel, {});
        }
        break;
    case KeyCommand::Predict:
        StartPrediction();
        if (IsPredicting()) {
            RequestEdit(context, EditAction::Update, DisplayText());
        }
        break;
    case KeyCommand::Convert:
        if (live_mode_ && !live_editing_) {
            const bool already_converted =
                conversion_.IsActive() && conversion_.Reading() == composer_.FinalizedHiragana();
            if (EnsureLiveEditingSession()) {
                if (already_converted && conversion_.VisibleActiveCandidates().size() > 1) {
                    conversion_.SelectCandidate(1);
                }
                UpdateConversionDisplay();
                RequestEdit(context, EditAction::Update, DisplayText());
            }
            break;
        }
        if (IsPredicting()) {
            ClearCandidates();
            display_override_.reset();
        }
        SelectCandidate(1);
        RequestEdit(context, EditAction::Update, DisplayText());
        break;
    case KeyCommand::SelectNumberedCandidate:
        if (!IsComposing() && !next_word_candidates_.empty()) {
            const std::size_t index = classified.candidate_number - 1;
            if (index < next_word_candidates_.size()) {
                std::wstring chosen = next_word_candidates_[index].text;
                ClearNextWordCandidates();
                RequestEdit(context, EditAction::Commit, std::move(chosen));
            }
            break;
        }
        if (SelectNumberedCandidate(classified.candidate_number)) {
            if (live_mode_) {
                live_editing_ = false;
                CancelLiveHint();
                display_override_.reset();
                candidate_window_.Hide();
                RequestEdit(context, EditAction::Update, DisplayText());
            } else {
                conversion_.LearnSelectedCandidates();
                RequestEdit(context, EditAction::Commit, FinalText());
            }
        }
        break;
    case KeyCommand::PreviousCandidate:
        if (live_mode_ && !live_editing_) {
            const bool already_converted =
                conversion_.IsActive() && conversion_.Reading() == composer_.FinalizedHiragana();
            if (EnsureLiveEditingSession()) {
                if (already_converted && conversion_.VisibleActiveCandidates().size() > 1) {
                    conversion_.SelectCandidate(-1);
                }
                UpdateConversionDisplay();
                RequestEdit(context, EditAction::Update, DisplayText());
            }
            break;
        }
        SelectCandidate(-1);
        RequestEdit(context, EditAction::Update, DisplayText());
        break;
    case KeyCommand::NextCandidatePage:
        SelectCandidatePage(1);
        RequestEdit(context, EditAction::Update, DisplayText());
        break;
    case KeyCommand::PreviousCandidatePage:
        SelectCandidatePage(-1);
        RequestEdit(context, EditAction::Update, DisplayText());
        break;
    case KeyCommand::ShortenSegment:
        if (live_mode_ && (!live_editing_ || !live_segmented_) && !EnsureLiveSegmentedSession()) {
            break;
        }
        AdjustSegmentBoundary(-1);
        RequestEdit(context, EditAction::Update, DisplayText());
        break;
    case KeyCommand::LengthenSegment:
        if (live_mode_ && (!live_editing_ || !live_segmented_) && !EnsureLiveSegmentedSession()) {
            break;
        }
        AdjustSegmentBoundary(1);
        RequestEdit(context, EditAction::Update, DisplayText());
        break;
    case KeyCommand::PreviousSegment:
        if (live_mode_ && (!live_editing_ || !live_segmented_) && !EnsureLiveSegmentedSession()) {
            break;
        }
        MoveActiveSegment(-1);
        RequestEdit(context, EditAction::Update, DisplayText());
        break;
    case KeyCommand::NextSegment:
        if (live_mode_ && (!live_editing_ || !live_segmented_) && !EnsureLiveSegmentedSession()) {
            break;
        }
        MoveActiveSegment(1);
        RequestEdit(context, EditAction::Update, DisplayText());
        break;
    case KeyCommand::PreviousCandidateCategory:
        CycleCandidateCategory(-1);
        RequestEdit(context, EditAction::Update, DisplayText());
        break;
    case KeyCommand::NextCandidateCategory:
        CycleCandidateCategory(1);
        RequestEdit(context, EditAction::Update, DisplayText());
        break;
    case KeyCommand::ToggleInput:
        SetInputOpen(context, !IsKeyboardOpen());
        break;
    case KeyCommand::InputOn:
        SetInputOpen(context, true);
        break;
    case KeyCommand::InputOff:
        SetInputOpen(context, false);
        break;
    case KeyCommand::Hiragana:
        ClearCandidates();
        display_override_ = composer_.FinalizedHiragana();
        RequestEdit(context, EditAction::Update, *display_override_);
        break;
    case KeyCommand::Katakana:
        ClearCandidates();
        display_override_ = commonime::RomajiComposer::ToKatakana(composer_.FinalizedHiragana());
        explicit_katakana_ = true;
        RequestEdit(context, EditAction::Update, *display_override_);
        break;
    case KeyCommand::HalfwidthKatakana:
        ClearCandidates();
        display_override_ = commonime::RomajiComposer::ToHalfwidthKatakana(composer_.FinalizedHiragana());
        RequestEdit(context, EditAction::Update, *display_override_);
        break;
    case KeyCommand::FullwidthLatin:
        ClearCandidates();
        display_override_ = commonime::RomajiComposer::ToFullwidthLatin(composer_.RawInput());
        RequestEdit(context, EditAction::Update, *display_override_);
        break;
    case KeyCommand::HalfwidthLatin:
        ClearCandidates();
        display_override_ = composer_.RawInput();
        RequestEdit(context, EditAction::Update, *display_override_);
        break;
    case KeyCommand::None:
        break;
    }
    return S_OK;
}

STDMETHODIMP TextService::OnKeyUp(ITfContext* context, WPARAM key, LPARAM flags, BOOL* eaten) {
    return OnTestKeyUp(context, key, flags, eaten);
}

STDMETHODIMP TextService::OnPreservedKey(ITfContext* context, REFGUID guid, BOOL* eaten) {
    if (eaten == nullptr) {
        return E_POINTER;
    }
    if (guid == kInputOnConvertKeyGuid || guid == kInputOnAlternativeConvertKeyGuid) {
        const WPARAM key = guid == kInputOnConvertKeyGuid ? VK_CONVERT : kAlternativeConvertVirtualKey;
        AppendKeyDiagnostic("preserved-input-on", key, S_OK);
        SetInputOpen(context, true);
        *eaten = TRUE;
    } else if (guid == kInputOffNonConvertKeyGuid ||
               guid == kInputOffAlternativeNonConvertKeyGuid) {
        const WPARAM key =
            guid == kInputOffNonConvertKeyGuid ? VK_NONCONVERT : kAlternativeNonConvertVirtualKey;
        AppendKeyDiagnostic("preserved-input-off", key, S_OK);
        SetInputOpen(context, false);
        *eaten = TRUE;
    } else if (guid == kToggleInputJisKeyGuid || guid == kToggleInputUsKeyGuid ||
               guid == kToggleInputOemAutoKeyGuid || guid == kToggleInputOemEnlwKeyGuid) {
        AppendKeyDiagnostic("preserved-toggle", 0, S_OK);
        SetInputOpen(context, !IsKeyboardOpen());
        *eaten = TRUE;
    } else {
        *eaten = FALSE;
    }
    return S_OK;
}

STDMETHODIMP TextService::OnCompositionTerminated(TfEditCookie edit_cookie, ITfComposition* composition) {
    if (composition_ == composition) {
        candidate_window_.Hide();
        ITfRange* range = nullptr;
        if (composition_context_ != nullptr &&
            SUCCEEDED(composition->GetRange(&range)) && range != nullptr) {
            (void)ClearCompositionDisplayAttributes(
                edit_cookie, composition_context_, range);
            range->Release();
        }
        ClearCompositionReferences();
        ResetInput();
    }
    return S_OK;
}

STDMETHODIMP TextService::OnLayoutChange(
    ITfContext* context, TfLayoutCode code, ITfContextView* view) {
    UNREFERENCED_PARAMETER(view);
    if (context == nullptr || context != layout_sink_context_) {
        return S_OK;
    }
    if (code == TF_LC_DESTROY) {
        suggestion_timer_.Cancel();
        live_timer_.Cancel();
        CancelLiveHint();
        candidate_layout_pending_ = false;
        candidate_window_.Hide();
        return S_OK;
    }
    return RequestCandidateWindowUpdate(context);
}

HRESULT TextService::RequestCandidateWindowUpdate(ITfContext* context) {
    const bool has_candidates = IsConverting() || IsLiveHintActive() || !incremental_candidates_.empty();
    if (context == nullptr || context != composition_context_ || !has_candidates || composition_ == nullptr ||
        client_id_ == TF_CLIENTID_NULL) {
        return S_OK;
    }
    candidate_layout_pending_ = true;
    if (candidate_layout_retry_queued_) return S_OK;

    auto* edit_session = new (std::nothrow) CandidateLayoutEditSession(this, context);
    if (edit_session == nullptr) {
        return E_OUTOFMEMORY;
    }
    candidate_layout_pending_ = true;
    candidate_layout_retry_queued_ = true;
    HRESULT session_result = E_FAIL;
    const HRESULT request_result = context->RequestEditSession(
        client_id_, edit_session, TF_ES_ASYNC | TF_ES_READ, &session_result);
    edit_session->Release();
    if (FAILED(request_result)) {
        candidate_layout_retry_queued_ = false;
    }
    return S_OK;
}

HRESULT TextService::ApplyEdit(
    TfEditCookie edit_cookie, ITfContext* context, EditAction action, const std::wstring& text) {
    if (action == EditAction::Cancel) {
        candidate_window_.Hide();
        const HRESULT result = EndComposition(edit_cookie, true);
        ResetInput();
        return result;
    }

    const bool capture_context = composition_ == nullptr && action == EditAction::Update;
    if (capture_context) {
        preceding_line_context_ = ReadPrecedingLineContext(edit_cookie, context);
        if (preceding_line_context_.empty() && context == last_committed_context_ &&
            !last_committed_line_context_.empty()) {
            preceding_line_context_ = last_committed_line_context_;
        } else if (!preceding_line_context_.empty()) {
            last_committed_context_ = context;
            last_committed_line_context_ = preceding_line_context_;
        }
        learning_.Refresh();
        if (user_dictionary_.Refresh()) {
            converter_.ClearCaches();
        }
    }

    HRESULT result = EnsureComposition(edit_cookie, context);
    if (FAILED(result)) {
        return result;
    }
    result = SetCompositionText(edit_cookie, context, text);
    if (FAILED(result)) {
        return result;
    }

    if (capture_context) {
        if (live_mode_) {
            UpdateLiveConversion(false);
            const std::wstring updated_text = DisplayText();
            if (updated_text != text) {
                result = SetCompositionText(edit_cookie, context, updated_text);
                if (FAILED(result)) {
                    return result;
                }
            }
        } else {
            RefreshIncrementalCandidates();
        }
    }

    if (action == EditAction::Commit) {
        RecordCommittedLineContext(context, text);
        candidate_window_.Hide();
        result = EndComposition(edit_cookie, false);
        ResetInput();
        ShowNextWordCandidates(edit_cookie, context);
    } else {
        UpdateCandidateWindow(edit_cookie, context);
    }
    return result;
}

TextService::ClassifiedKey TextService::ClassifyKey(WPARAM key) const {
    const bool control = IsPressed(VK_CONTROL);
    const bool shift = IsPressed(VK_SHIFT);
    const bool alt = IsPressed(VK_MENU);
    const bool windows_key = IsPressed(VK_LWIN) || IsPressed(VK_RWIN);

    // ATOK style: 半角/全角 toggles input; Alt+VK_OEM_3 supports US keyboards.
    // Bare VK_OEM_3 is a printable key (such as @ on Japanese keyboards).
    if (key == VK_KANJI || key == VK_OEM_AUTO || key == VK_OEM_ENLW ||
        (key == VK_OEM_3 && alt)) {
        return {KeyCommand::ToggleInput, L'\0'};
    }
    if (key == VK_IME_ON) {
        return {KeyCommand::InputOn, L'\0'};
    }
    if (key == VK_IME_OFF) {
        return {KeyCommand::InputOff, L'\0'};
    }
    if (key == VK_CONVERT || key == kAlternativeConvertVirtualKey) {
        return {KeyCommand::InputOn, L'\0'};
    }
    if (key == VK_NONCONVERT || key == kAlternativeNonConvertVirtualKey) {
        return {KeyCommand::InputOff, L'\0'};
    }
    if (!IsKeyboardOpen()) {
        return {};
    }
    if (alt || windows_key) {
        return {};
    }

    if (control) {
        if (!IsComposing()) {
            return {};
        }
        switch (key) {
        case L'M':
            return {KeyCommand::Commit, L'\0'};
        case VK_OEM_4:
            return {KeyCommand::Cancel, L'\0'};
        case L'U':
            return {KeyCommand::Hiragana, L'\0'};
        case L'I':
            return {KeyCommand::Katakana, L'\0'};
        case L'O':
            return {KeyCommand::HalfwidthKatakana, L'\0'};
        case L'P':
            return {KeyCommand::FullwidthLatin, L'\0'};
        case L'K':
            return (IsConverting() || (live_mode_ && IsComposing()))
                       ? ClassifiedKey{KeyCommand::ShortenSegment, L'\0'}
                       : ClassifiedKey{};
        case L'L':
            return (IsConverting() || (live_mode_ && IsComposing()))
                       ? ClassifiedKey{KeyCommand::LengthenSegment, L'\0'}
                       : ClassifiedKey{};
        default:
            return {};
        }
    }

    if (!IsComposing() && !next_word_candidates_.empty() && !shift &&
        key >= L'1' && key <= static_cast<WPARAM>(L'0' + next_word_candidates_.size())) {
        return {
            KeyCommand::SelectNumberedCandidate,
            L'\0',
            static_cast<std::size_t>(key - L'0')};
    }

    if (key == VK_SPACE && !shift && !IsComposing()) {
        return {KeyCommand::FullwidthSpace, L'\0'};
    }

    if (IsConverting() && !shift && key >= L'1' && key <= L'8') {
        return {
            KeyCommand::SelectNumberedCandidate,
            L'\0',
            static_cast<std::size_t>(key - L'0')};
    }

    if (IsLiveHintActive() && !shift && key >= L'1' &&
        key <= static_cast<WPARAM>(L'0' + kLiveHintMaxCandidates)) {
        const std::size_t number = static_cast<std::size_t>(key - L'0');
        if (number <= conversion_.VisibleActiveCandidates().size()) {
            return {KeyCommand::SelectNumberedCandidate, L'\0', number};
        }
    }

    const wchar_t character = CharacterForKey(key, shift);
    if (character != L'\0') {
        return {KeyCommand::Character, character};
    }
    if (!IsComposing()) {
        return {};
    }

    switch (key) {
    case VK_BACK:
        return {KeyCommand::Backspace, L'\0'};
    case VK_RETURN:
        return {KeyCommand::Commit, L'\0'};
    case VK_ESCAPE:
        return {KeyCommand::Cancel, L'\0'};
    case VK_TAB:
        if (!IsConverting() || IsPredicting()) {
            return {KeyCommand::Predict, L'\0'};
        }
        return {
            shift ? KeyCommand::PreviousCandidateCategory
                  : KeyCommand::NextCandidateCategory,
            L'\0'};
    case VK_SPACE:
        return {shift ? KeyCommand::PreviousCandidate : KeyCommand::Convert, L'\0'};
    case VK_DOWN:
        if (IsPredicting()) {
            return {KeyCommand::Convert, L'\0'};
        }
        if (shift && IsConverting()) {
            return {KeyCommand::NextCandidatePage, L'\0'};
        }
        return {IsConverting() ? KeyCommand::NextSegment : KeyCommand::Convert, L'\0'};
    case VK_UP:
        if (IsPredicting()) {
            return {KeyCommand::PreviousCandidate, L'\0'};
        }
        if (shift && IsConverting()) {
            return {KeyCommand::PreviousCandidatePage, L'\0'};
        }
        return {KeyCommand::PreviousCandidate, L'\0'};
    case VK_NEXT:
        return IsConverting() ? ClassifiedKey{KeyCommand::NextCandidatePage, L'\0'}
                              : ClassifiedKey{};
    case VK_PRIOR:
        return IsConverting() ? ClassifiedKey{KeyCommand::PreviousCandidatePage, L'\0'}
                              : ClassifiedKey{};
    case VK_LEFT:
        if (IsPredicting()) {
            return {};
        }
        return (IsConverting() || (live_mode_ && IsComposing()))
                   ? ClassifiedKey{shift ? KeyCommand::PreviousSegment : KeyCommand::ShortenSegment,
                                   L'\0'}
                   : ClassifiedKey{};
    case VK_RIGHT:
        if (IsPredicting()) {
            return {};
        }
        return (IsConverting() || (live_mode_ && IsComposing()))
                   ? ClassifiedKey{shift ? KeyCommand::NextSegment : KeyCommand::LengthenSegment,
                                   L'\0'}
                   : ClassifiedKey{};
    case VK_F6:
        return {KeyCommand::Hiragana, L'\0'};
    case VK_F7:
        return {KeyCommand::Katakana, L'\0'};
    case VK_F8:
        return {KeyCommand::HalfwidthKatakana, L'\0'};
    case VK_F9:
        return {KeyCommand::FullwidthLatin, L'\0'};
    case VK_F10:
        return {KeyCommand::HalfwidthLatin, L'\0'};
    default:
        return {};
    }
}

bool TextService::IsComposing() const noexcept {
    return composition_ != nullptr || !composer_.Empty();
}

std::wstring TextService::DisplayText() const {
    if (display_override_.has_value()) {
        return *display_override_;
    }
    if (live_mode_) {
        return BuildLiveDisplayText();
    }
    return composer_.CurrentText();
}

std::wstring TextService::FinalText() const {
    if (display_override_.has_value()) {
        return *display_override_;
    }
    if (live_mode_) {
        const std::wstring finalized = composer_.FinalizedHiragana();
        if (conversion_.IsActive()) {
            const std::wstring_view converted_reading = conversion_.Reading();
            if (!converted_reading.empty() &&
                finalized.size() >= converted_reading.size() &&
                std::wstring_view(finalized).substr(0, converted_reading.size()) == converted_reading) {
                std::wstring result = conversion_.DisplayText();
                result.append(std::wstring_view(finalized).substr(converted_reading.size()));
                return result;
            }
        }
        return finalized;
    }
    return composer_.FinalizedHiragana();
}

bool TextService::IsConverting() const noexcept {
    if (live_mode_) {
        return live_editing_ && conversion_.IsActive();
    }
    return conversion_.IsActive();
}

bool TextService::IsPredicting() const noexcept {
    return conversion_.IsPrediction();
}

bool TextService::IsKeyboardOpen() const {
    if (thread_manager_ == nullptr) {
        return keyboard_open_fallback_;
    }
    ITfCompartmentMgr* compartment_manager = nullptr;
    if (FAILED(thread_manager_->QueryInterface(IID_PPV_ARGS(&compartment_manager)))) {
        return keyboard_open_fallback_;
    }
    ITfCompartment* compartment = nullptr;
    const HRESULT compartment_result = compartment_manager->GetCompartment(
        GUID_COMPARTMENT_KEYBOARD_OPENCLOSE, &compartment);
    compartment_manager->Release();
    if (FAILED(compartment_result) || compartment == nullptr) {
        return keyboard_open_fallback_;
    }
    VARIANT value{};
    const HRESULT value_result = compartment->GetValue(&value);
    compartment->Release();
    return SUCCEEDED(value_result) && value.vt == VT_I4
               ? value.lVal != 0
               : keyboard_open_fallback_;
}

void TextService::SelectCandidate(int direction) {
    explicit_katakana_ = false;
    if (!conversion_.IsActive()) {
        suggestion_timer_.Cancel();
        const std::wstring reading = composer_.FinalizedHiragana();
        std::wstring preview_candidate;
        std::vector<commonime::ConversionCandidate> preview_candidates;
        if (reading == incremental_reading_ && composer_.CorrectionInput() == incremental_romaji_ &&
            !incremental_candidates_.empty()) {
            preview_candidate = incremental_candidates_.front().text;
            if (incremental_suggestions_ready_) preview_candidates = incremental_candidates_;
        }
        incremental_candidates_.clear();
        if (!conversion_.BeginFromPreview(
                reading,
                converter_,
                &learning_,
                preceding_line_context_,
                std::move(preview_candidate), std::move(preview_candidates), composer_.CorrectionInput())) {
            conversion_.Begin(
                composer_.FinalizedHiragana(),
                converter_,
                &learning_,
                preceding_line_context_);
        }
    } else {
        conversion_.SelectCandidate(direction);
    }
    UpdateConversionDisplay();
}

void TextService::OnCandidateClicked(void* context, std::size_t index, const std::wstring& text) {
    auto* service = static_cast<TextService*>(context);
    service->AddRef();
    if (service->composition_context_ != nullptr && service->foreground_) {
        auto* session = new (std::nothrow) EditSession(service, service->composition_context_,
            EditAction::SelectCandidate, text, index, service->composer_.CurrentText());
        if (session != nullptr) {
            HRESULT result = E_FAIL;
            // Mouse messages are outside TSF key callbacks; allow an async edit lock.
            service->composition_context_->RequestEditSession(service->client_id_, session,
                TF_ES_ASYNCDONTCARE | TF_ES_READWRITE, &result);
            session->Release();
        }
    }
    service->Release();
}

HRESULT TextService::ApplyCandidateSelection(TfEditCookie edit_cookie, ITfContext* context,
    std::size_t index, const std::wstring& text, const std::wstring& expected_reading) {
    if (!foreground_ || !IsKeyboardOpen() || context != composition_context_ ||
        composition_ == nullptr || composer_.CurrentText() != expected_reading) return S_FALSE;
    if (!conversion_.IsActive()) {
        if (index >= incremental_candidates_.size() || incremental_candidates_[index].text != text ||
            incremental_reading_ != composer_.CurrentText()) return S_FALSE;
        suggestion_timer_.Cancel();
        const auto page = incremental_candidates_;
        if (!conversion_.BeginFromPreview(composer_.FinalizedHiragana(), converter_, &learning_,
            preceding_line_context_, page.front().text, page, composer_.CorrectionInput())) return S_FALSE;
    }
    const auto visible = conversion_.VisibleActiveCandidates();
    if (index >= visible.size() || visible[index].text != text ||
        !conversion_.SelectVisibleCandidate(index)) return S_FALSE;
    UpdateConversionDisplay();
    if (live_mode_) {
        live_editing_ = false;
        CancelLiveHint();
        display_override_.reset();
        candidate_window_.Hide();
        return ApplyEdit(edit_cookie, context, EditAction::Update, DisplayText());
    }
    const auto selected_text = FinalText();
    // Match explicit number-key selection, including correction learning exclusions.
    conversion_.LearnSelectedCandidates();
    return ApplyEdit(edit_cookie, context, EditAction::Commit, selected_text);
}

void TextService::OnFilterClicked(void* context, commonime::CandidateFilter filter) {
    auto* service = static_cast<TextService*>(context);
    service->AddRef();
    if (service->composition_context_ != nullptr && service->foreground_) {
        auto* session = new (std::nothrow) EditSession(
            service,
            service->composition_context_,
            EditAction::SelectFilter,
            {},
            static_cast<std::size_t>(filter));
        if (session != nullptr) {
            HRESULT result = E_FAIL;
            service->composition_context_->RequestEditSession(
                service->client_id_, session, TF_ES_ASYNCDONTCARE | TF_ES_READWRITE, &result);
            session->Release();
        }
    }
    service->Release();
}

HRESULT TextService::ApplyFilterSelection(
    TfEditCookie edit_cookie, ITfContext* context, commonime::CandidateFilter filter) {
    if (!foreground_ || !IsKeyboardOpen() || context != composition_context_ ||
        composition_ == nullptr || !conversion_.IsActive()) {
        return S_FALSE;
    }
    if (!conversion_.SetCandidateFilter(filter)) {
        return S_FALSE;
    }
    UpdateConversionDisplay();
    return ApplyEdit(edit_cookie, context, EditAction::Update, DisplayText());
}

void TextService::OnCandidateNavigated(void* context, int delta, bool by_page) {
    if (delta == 0) {
        return;
    }
    auto* service = static_cast<TextService*>(context);
    service->AddRef();
    if (service->composition_context_ != nullptr && service->foreground_) {
        auto* session = new (std::nothrow) EditSession(
            service,
            service->composition_context_,
            EditAction::NavigateCandidates,
            {},
            0,
            {},
            {},
            delta,
            by_page);
        if (session != nullptr) {
            HRESULT result = E_FAIL;
            service->composition_context_->RequestEditSession(
                service->client_id_, session, TF_ES_ASYNCDONTCARE | TF_ES_READWRITE, &result);
            session->Release();
        }
    }
    service->Release();
}

HRESULT TextService::ApplyCandidateNavigation(
    TfEditCookie edit_cookie, ITfContext* context, int delta, bool by_page) {
    if (!foreground_ || !IsKeyboardOpen() || context != composition_context_ ||
        composition_ == nullptr || delta == 0) {
        return S_FALSE;
    }
    if (IsLiveHintActive()) {
        if (!EnsureLiveEditingSession()) {
            return S_FALSE;
        }
    }
    if (!conversion_.IsActive()) {
        if (delta < 0) {
            return S_FALSE;
        }
        SelectCandidate(1);
    } else if (by_page) {
        SelectCandidatePage(delta > 0 ? 1 : -1);
    } else {
        SelectCandidate(delta > 0 ? 1 : -1);
    }
    if (!conversion_.IsActive()) {
        return S_FALSE;
    }
    return ApplyEdit(edit_cookie, context, EditAction::Update, DisplayText());
}

bool TextService::SelectNumberedCandidate(std::size_t number) {
    if (!conversion_.IsActive() || number == 0 || number > CandidateWindow::kPageSize) {
        return false;
    }
    const std::size_t selected = conversion_.VisibleSelectedCandidateIndex();
    const std::size_t page_start =
        IsLiveHintActive()
            ? 0
            : selected / CandidateWindow::kPageSize * CandidateWindow::kPageSize;
    if (!conversion_.SelectVisibleCandidate(page_start + number - 1)) {
        return false;
    }
    UpdateConversionDisplay();
    return true;
}

void TextService::StartPrediction() {
    if (!settings_.prediction) return;
    suggestion_timer_.Cancel();
    incremental_candidates_.clear();
    if (conversion_.IsPrediction()) {
        conversion_.SelectCandidate(1);
    } else {
        conversion_.Clear();
        conversion_.BeginPrediction(
            composer_.FinalizedHiragana(), converter_, &learning_, composer_.CorrectionInput());
    }
    UpdateConversionDisplay();
}

void TextService::SelectCandidatePage(int direction) {
    conversion_.SelectCandidatePage(direction, CandidateWindow::kPageSize);
    UpdateConversionDisplay();
}

void TextService::AdjustSegmentBoundary(int direction) {
    conversion_.AdjustActiveBoundary(direction);
    UpdateConversionDisplay();
}

void TextService::MoveActiveSegment(int direction) {
    conversion_.MoveActiveSegment(direction);
    UpdateConversionDisplay();
}

void TextService::CycleCandidateCategory(int direction) {
    conversion_.CycleCandidateFilter(direction);
    UpdateConversionDisplay();
}

void TextService::UpdateConversionDisplay() {
    if (!conversion_.IsActive()) {
        return;
    }
    display_override_ = conversion_.DisplayText();
}

void TextService::SetInputOpen(ITfContext* context, bool open) {
    if (!open && IsComposing() && context != nullptr) {
        RequestEdit(context, EditAction::Commit, FinalText());
    }
    ShowModeIndicator(context, open);
    SetKeyboardOpen(open);
}

void TextService::ShowModeIndicator(ITfContext* context, bool open) {
    ITfContext* target_context = context;
    if (target_context != nullptr) {
        target_context->AddRef();
    } else if (thread_manager_ != nullptr) {
        ITfDocumentMgr* document_manager = nullptr;
        if (SUCCEEDED(thread_manager_->GetFocus(&document_manager)) &&
            document_manager != nullptr) {
            document_manager->GetTop(&target_context);
            document_manager->Release();
        }
    }

    if (target_context != nullptr && client_id_ != TF_CLIENTID_NULL) {
        auto* edit_session = new (std::nothrow)
            ModeIndicatorEditSession(this, target_context, open);
        if (edit_session != nullptr) {
            HRESULT session_result = E_FAIL;
            const HRESULT request_result = target_context->RequestEditSession(
                client_id_, edit_session, TF_ES_SYNC | TF_ES_READ, &session_result);
            edit_session->Release();
            target_context->Release();
            if (SUCCEEDED(request_result) && SUCCEEDED(session_result)) {
                return;
            }
        } else {
            target_context->Release();
        }
    }
    ShowModeIndicatorFallback(open);
}

HRESULT TextService::ShowModeIndicatorAtSelection(
    TfEditCookie edit_cookie, ITfContext* context, bool open) {
    if (context == nullptr) {
        ShowModeIndicatorFallback(open);
        return S_OK;
    }

    TF_SELECTION selection{};
    ULONG fetched = 0;
    HRESULT result = context->GetSelection(
        edit_cookie, TF_DEFAULT_SELECTION, 1, &selection, &fetched);
    if (FAILED(result) || fetched != 1 || selection.range == nullptr) {
        ShowModeIndicatorFallback(open);
        return S_OK;
    }
    selection.range->Collapse(edit_cookie, TF_ANCHOR_END);

    ITfContextView* view = nullptr;
    result = context->GetActiveView(&view);
    if (FAILED(result) || view == nullptr) {
        selection.range->Release();
        ShowModeIndicatorFallback(open);
        return S_OK;
    }
    RECT text_rectangle{};
    BOOL clipped = FALSE;
    result = view->GetTextExt(
        edit_cookie, selection.range, &text_rectangle, &clipped);
    UNREFERENCED_PARAMETER(clipped);
    HWND owner = nullptr;
    view->GetWnd(&owner);
    view->Release();
    selection.range->Release();
    if (FAILED(result)) {
        ShowModeIndicatorFallback(open);
        return S_OK;
    }
    if (owner == nullptr) {
        owner = GetFocus();
    }
    HWND root_owner = owner != nullptr ? GetAncestor(owner, GA_ROOT) : nullptr;
    if (root_owner != nullptr) {
        owner = root_owner;
    }
    mode_indicator_window_.Show(
        owner, POINT{text_rectangle.left, text_rectangle.bottom}, open);
    return S_OK;
}

void TextService::ShowModeIndicatorFallback(bool open) {
    GUITHREADINFO thread_info{};
    thread_info.cbSize = sizeof(thread_info);
    const bool has_thread_info = GetGUIThreadInfo(0, &thread_info) != FALSE;
    HWND focus_window = has_thread_info && thread_info.hwndFocus != nullptr
                            ? thread_info.hwndFocus
                            : GetForegroundWindow();
    HWND owner = focus_window != nullptr ? GetAncestor(focus_window, GA_ROOT) : nullptr;
    if (owner == nullptr) {
        owner = focus_window;
    }

    POINT anchor{};
    bool has_anchor = false;
    if (has_thread_info && thread_info.hwndCaret != nullptr) {
        anchor = {thread_info.rcCaret.left, thread_info.rcCaret.bottom};
        has_anchor = ClientToScreen(thread_info.hwndCaret, &anchor) != FALSE;
    }
    if (!has_anchor && focus_window != nullptr && GetCaretPos(&anchor)) {
        has_anchor = ClientToScreen(focus_window, &anchor) != FALSE;
    }
    if (!has_anchor) {
        has_anchor = GetCursorPos(&anchor) != FALSE;
    }
    if (!has_anchor) {
        anchor = {0, 0};
    }
    mode_indicator_window_.Show(owner, anchor, open);
}

void TextService::ToggleInputFromLanguageBar() {
    SetInputOpen(composition_context_, !IsKeyboardOpen());
}

void TextService::SetInputOpenFromLanguageBar(bool open) {
    SetInputOpen(composition_context_, open);
}

void TextService::RegisterPreservedKeys(ITfKeystrokeMgr* keystroke_manager) {
    if (keystroke_manager == nullptr || client_id_ == TF_CLIENTID_NULL) {
        return;
    }

    constexpr wchar_t description[] = L"CommonIME 日本語入力オン/オフ";
    const TF_PRESERVEDKEY jis_key{VK_KANJI, 0};
    HRESULT preserve_result = keystroke_manager->PreserveKey(
        client_id_,
        kToggleInputJisKeyGuid,
        &jis_key,
        description,
        static_cast<ULONG>(std::size(description) - 1));
    jis_toggle_key_registered_ = SUCCEEDED(preserve_result);
    AppendKeyDiagnostic("register-jis-toggle", VK_KANJI, preserve_result);

    const TF_PRESERVEDKEY us_key{VK_OEM_3, TF_MOD_ALT};
    preserve_result = keystroke_manager->PreserveKey(
        client_id_,
        kToggleInputUsKeyGuid,
        &us_key,
        description,
        static_cast<ULONG>(std::size(description) - 1));
    us_toggle_key_registered_ = SUCCEEDED(preserve_result);
    AppendKeyDiagnostic("register-us-toggle", VK_OEM_3, preserve_result);

    const TF_PRESERVEDKEY oem_auto_key{VK_OEM_AUTO, 0};
    preserve_result = keystroke_manager->PreserveKey(
        client_id_,
        kToggleInputOemAutoKeyGuid,
        &oem_auto_key,
        description,
        static_cast<ULONG>(std::size(description) - 1));
    oem_auto_toggle_key_registered_ = SUCCEEDED(preserve_result);
    AppendKeyDiagnostic("register-oem-auto-toggle", VK_OEM_AUTO, preserve_result);

    const TF_PRESERVEDKEY oem_enlw_key{VK_OEM_ENLW, 0};
    preserve_result = keystroke_manager->PreserveKey(
        client_id_,
        kToggleInputOemEnlwKeyGuid,
        &oem_enlw_key,
        description,
        static_cast<ULONG>(std::size(description) - 1));
    oem_enlw_toggle_key_registered_ = SUCCEEDED(preserve_result);
    AppendKeyDiagnostic("register-oem-enlw-toggle", VK_OEM_ENLW, preserve_result);

    constexpr wchar_t input_on_description[] = L"CommonIME 日本語入力オン";
    const TF_PRESERVEDKEY convert_key{VK_CONVERT, 0};
    preserve_result = keystroke_manager->PreserveKey(
        client_id_,
        kInputOnConvertKeyGuid,
        &convert_key,
        input_on_description,
        static_cast<ULONG>(std::size(input_on_description) - 1));
    convert_input_on_key_registered_ = SUCCEEDED(preserve_result);
    AppendKeyDiagnostic("register-input-on", VK_CONVERT, preserve_result);

    const TF_PRESERVEDKEY alternative_convert_key{kAlternativeConvertVirtualKey, 0};
    preserve_result = keystroke_manager->PreserveKey(
        client_id_,
        kInputOnAlternativeConvertKeyGuid,
        &alternative_convert_key,
        input_on_description,
        static_cast<ULONG>(std::size(input_on_description) - 1));
    alternative_convert_input_on_key_registered_ = SUCCEEDED(preserve_result);
    AppendKeyDiagnostic(
        "register-alternative-input-on", kAlternativeConvertVirtualKey, preserve_result);

    constexpr wchar_t input_off_description[] = L"CommonIME 日本語入力オフ";
    const TF_PRESERVEDKEY nonconvert_key{VK_NONCONVERT, 0};
    preserve_result = keystroke_manager->PreserveKey(
        client_id_,
        kInputOffNonConvertKeyGuid,
        &nonconvert_key,
        input_off_description,
        static_cast<ULONG>(std::size(input_off_description) - 1));
    nonconvert_input_off_key_registered_ = SUCCEEDED(preserve_result);
    AppendKeyDiagnostic("register-input-off", VK_NONCONVERT, preserve_result);

    const TF_PRESERVEDKEY alternative_nonconvert_key{kAlternativeNonConvertVirtualKey, 0};
    preserve_result = keystroke_manager->PreserveKey(
        client_id_,
        kInputOffAlternativeNonConvertKeyGuid,
        &alternative_nonconvert_key,
        input_off_description,
        static_cast<ULONG>(std::size(input_off_description) - 1));
    alternative_nonconvert_input_off_key_registered_ = SUCCEEDED(preserve_result);
    AppendKeyDiagnostic(
        "register-alternative-input-off", kAlternativeNonConvertVirtualKey, preserve_result);
}

void TextService::UnregisterPreservedKeys(ITfKeystrokeMgr* keystroke_manager) {
    if (keystroke_manager == nullptr) {
        return;
    }
    if (jis_toggle_key_registered_) {
        const TF_PRESERVEDKEY key{VK_KANJI, 0};
        keystroke_manager->UnpreserveKey(kToggleInputJisKeyGuid, &key);
        jis_toggle_key_registered_ = false;
    }
    if (us_toggle_key_registered_) {
        const TF_PRESERVEDKEY key{VK_OEM_3, TF_MOD_ALT};
        keystroke_manager->UnpreserveKey(kToggleInputUsKeyGuid, &key);
        us_toggle_key_registered_ = false;
    }
    if (oem_auto_toggle_key_registered_) {
        const TF_PRESERVEDKEY key{VK_OEM_AUTO, 0};
        keystroke_manager->UnpreserveKey(kToggleInputOemAutoKeyGuid, &key);
        oem_auto_toggle_key_registered_ = false;
    }
    if (oem_enlw_toggle_key_registered_) {
        const TF_PRESERVEDKEY key{VK_OEM_ENLW, 0};
        keystroke_manager->UnpreserveKey(kToggleInputOemEnlwKeyGuid, &key);
        oem_enlw_toggle_key_registered_ = false;
    }
    if (convert_input_on_key_registered_) {
        const TF_PRESERVEDKEY key{VK_CONVERT, 0};
        keystroke_manager->UnpreserveKey(kInputOnConvertKeyGuid, &key);
        convert_input_on_key_registered_ = false;
    }
    if (alternative_convert_input_on_key_registered_) {
        const TF_PRESERVEDKEY key{kAlternativeConvertVirtualKey, 0};
        keystroke_manager->UnpreserveKey(kInputOnAlternativeConvertKeyGuid, &key);
        alternative_convert_input_on_key_registered_ = false;
    }
    if (nonconvert_input_off_key_registered_) {
        const TF_PRESERVEDKEY key{VK_NONCONVERT, 0};
        keystroke_manager->UnpreserveKey(kInputOffNonConvertKeyGuid, &key);
        nonconvert_input_off_key_registered_ = false;
    }
    if (alternative_nonconvert_input_off_key_registered_) {
        const TF_PRESERVEDKEY key{kAlternativeNonConvertVirtualKey, 0};
        keystroke_manager->UnpreserveKey(kInputOffAlternativeNonConvertKeyGuid, &key);
        alternative_nonconvert_input_off_key_registered_ = false;
    }
}

std::wstring TextService::ReadPrecedingLineContext(
    TfEditCookie edit_cookie, ITfContext* context) const {
    if (context == nullptr) {
        return {};
    }

    TF_SELECTION selection{};
    ULONG fetched = 0;
    if (FAILED(context->GetSelection(
            edit_cookie, TF_DEFAULT_SELECTION, 1, &selection, &fetched)) ||
        fetched != 1 || selection.range == nullptr) {
        return {};
    }

    const std::wstring text = ReadLineContextBefore(edit_cookie, selection.range);
    selection.range->Release();
    return text;
}

std::wstring TextService::ReadLineContextBefore(TfEditCookie edit_cookie, ITfRange* anchor) const {
    if (anchor == nullptr) {
        return {};
    }
    ITfRange* range = nullptr;
    if (FAILED(anchor->Clone(&range)) || range == nullptr) {
        return {};
    }
    HRESULT result = range->Collapse(edit_cookie, TF_ANCHOR_START);
    LONG shifted = 0;
    if (SUCCEEDED(result)) {
        result = range->ShiftStart(
            edit_cookie, -kMaximumPrecedingLineContext, &shifted, nullptr);
    }
    std::array<wchar_t, static_cast<std::size_t>(kMaximumPrecedingLineContext)> buffer{};
    ULONG copied = 0;
    if (SUCCEEDED(result)) {
        result = range->GetText(
            edit_cookie, 0, buffer.data(), static_cast<ULONG>(buffer.size()), &copied);
    }
    range->Release();
    if (FAILED(result) || copied == 0) {
        return {};
    }

    std::wstring text(buffer.data(), copied);
    const std::size_t line_break = text.find_last_of(L"\r\n\u2028\u2029");
    if (line_break != std::wstring::npos) {
        text.erase(0, line_break + 1);
    }
    return text;
}

void TextService::RecordCommittedLineContext(ITfContext* context, std::wstring_view text) {
    if (context == nullptr || text.empty()) {
        return;
    }
    if (context != last_committed_context_) {
        last_committed_line_context_.clear();
        last_committed_context_ = context;
    }
    const std::size_t line_break = text.find_last_of(L"\r\n\u2028\u2029");
    if (line_break != std::wstring_view::npos) {
        last_committed_line_context_.assign(text.substr(line_break + 1));
    } else {
        last_committed_line_context_.append(text);
    }
    const std::size_t max_len = static_cast<std::size_t>(kMaximumPrecedingLineContext);
    if (last_committed_line_context_.size() > max_len) {
        last_committed_line_context_.erase(0, last_committed_line_context_.size() - max_len);
    }
}

void TextService::ClearCommittedLineContext() noexcept {
    last_committed_line_context_.clear();
    last_committed_context_ = nullptr;
}

bool TextService::RequestCommitAndContinue(
    ITfContext* context, std::wstring committed_text, std::wstring display_text) {
    if (context == nullptr || client_id_ == TF_CLIENTID_NULL) {
        return false;
    }
    auto* edit_session = new (std::nothrow) EditSession(
        this, context, EditAction::CommitAndContinue, std::move(display_text), 0, {}, std::move(committed_text));
    if (edit_session == nullptr) {
        return false;
    }
    HRESULT session_result = E_FAIL;
    const HRESULT request_result = context->RequestEditSession(
        client_id_, edit_session, TF_ES_SYNC | TF_ES_READWRITE, &session_result);
    edit_session->Release();
    return SUCCEEDED(request_result) && SUCCEEDED(session_result);
}

HRESULT TextService::ApplyCommitAndContinue(TfEditCookie edit_cookie, ITfContext* context,
    const std::wstring& committed_text, const std::wstring& display_text) {
    HRESULT result = EnsureComposition(edit_cookie, context);
    if (FAILED(result)) {
        return result;
    }
    // Write committed + new text into the composition, then exclude the committed
    // part. The host receives the committed part as result text and the rest stays
    // a composition, so the next Enter is still handled by the IME.
    result = SetCompositionText(edit_cookie, context, committed_text + display_text);
    if (FAILED(result)) {
        return result;
    }
    ITfRange* composition_range = nullptr;
    result = composition_->GetRange(&composition_range);
    if (FAILED(result) || composition_range == nullptr) {
        return FAILED(result) ? result : E_FAIL;
    }
    const LONG committed_length = static_cast<LONG>(committed_text.size());
    LONG shifted = 0;
    ITfRange* committed_range = nullptr;
    if (SUCCEEDED(composition_range->Clone(&committed_range)) && committed_range != nullptr) {
        if (SUCCEEDED(committed_range->Collapse(edit_cookie, TF_ANCHOR_START)) &&
            SUCCEEDED(committed_range->ShiftEnd(edit_cookie, committed_length, &shifted, nullptr))) {
            (void)ClearCompositionDisplayAttributes(edit_cookie, context, committed_range);
        }
        committed_range->Release();
    }
    ITfRange* continued_range = nullptr;
    result = composition_range->Clone(&continued_range);
    if (SUCCEEDED(result) && continued_range != nullptr) {
        result = continued_range->ShiftStart(edit_cookie, committed_length, &shifted, nullptr);
        if (SUCCEEDED(result)) {
            result = composition_->ShiftStart(edit_cookie, continued_range);
        }
        if (SUCCEEDED(result)) {
            // The committed text now precedes the composition and becomes its context.
            RecordCommittedLineContext(context, committed_text);
            preceding_line_context_ = ReadLineContextBefore(edit_cookie, continued_range);
            if (preceding_line_context_.empty() && context == last_committed_context_ &&
                !last_committed_line_context_.empty()) {
                preceding_line_context_ = last_committed_line_context_;
            }
            learning_.Refresh();
            RefreshIncrementalCandidates();
            UpdateCandidateWindow(edit_cookie, context);
        }
        continued_range->Release();
    }
    composition_range->Release();
    return result;
}

bool TextService::RequestEdit(ITfContext* context, EditAction action, std::wstring text) {
    if (context == nullptr || client_id_ == TF_CLIENTID_NULL) {
        return false;
    }

    auto* edit_session = new (std::nothrow) EditSession(this, context, action, std::move(text));
    if (edit_session == nullptr) {
        return false;
    }

    HRESULT session_result = E_FAIL;
    const HRESULT request_result = context->RequestEditSession(
        client_id_, edit_session, TF_ES_SYNC | TF_ES_READWRITE, &session_result);
    edit_session->Release();
    return SUCCEEDED(request_result) && SUCCEEDED(session_result);
}

HRESULT TextService::EnsureComposition(TfEditCookie edit_cookie, ITfContext* context) {
    if (composition_ != nullptr) {
        return composition_context_ == context ? S_OK : TF_E_DISCONNECTED;
    }

    ITfInsertAtSelection* insert_at_selection = nullptr;
    HRESULT result = context->QueryInterface(IID_PPV_ARGS(&insert_at_selection));
    if (FAILED(result)) {
        return result;
    }

    ITfRange* insertion_range = nullptr;
    result = insert_at_selection->InsertTextAtSelection(
        edit_cookie, TF_IAS_QUERYONLY, nullptr, 0, &insertion_range);
    insert_at_selection->Release();
    if (FAILED(result) || insertion_range == nullptr) {
        return FAILED(result) ? result : E_FAIL;
    }

    ITfContextComposition* context_composition = nullptr;
    result = context->QueryInterface(IID_PPV_ARGS(&context_composition));
    if (SUCCEEDED(result)) {
        result = context_composition->StartComposition(
            edit_cookie, insertion_range, this, &composition_);
        context_composition->Release();
    }

    if (SUCCEEDED(result) && composition_ != nullptr) {
        composition_context_ = context;
        composition_context_->AddRef();
        AdviseLayoutSink(context);
    } else if (SUCCEEDED(result)) {
        result = E_FAIL;
    }
    insertion_range->Release();
    return result;
}

HRESULT TextService::SetCompositionText(
    TfEditCookie edit_cookie, ITfContext* context, const std::wstring& text) {
    if (composition_ == nullptr || composition_context_ != context) {
        return TF_E_DISCONNECTED;
    }

    ITfRange* range = nullptr;
    HRESULT result = composition_->GetRange(&range);
    if (FAILED(result)) {
        return result;
    }

    result = range->SetText(edit_cookie, 0, text.data(), static_cast<LONG>(text.size()));
    if (SUCCEEDED(result)) {
        (void)SetCompositionDisplayAttributes(edit_cookie, context, range);
        ITfRange* selection_range = nullptr;
        result = range->Clone(&selection_range);
        if (SUCCEEDED(result)) {
            result = selection_range->Collapse(edit_cookie, TF_ANCHOR_END);
            if (SUCCEEDED(result)) {
                TF_SELECTION selection{};
                selection.range = selection_range;
                selection.style.ase = TF_AE_NONE;
                selection.style.fInterimChar = FALSE;
                result = context->SetSelection(edit_cookie, 1, &selection);
            }
            selection_range->Release();
        }
    }
    range->Release();
    return result;
}

HRESULT TextService::SetCompositionDisplayAttributes(
    TfEditCookie edit_cookie, ITfContext* context, ITfRange* composition_range) {
    if (context == nullptr || composition_range == nullptr ||
        input_display_attribute_atom_ == TF_INVALID_GUIDATOM) {
        return S_FALSE;
    }
    ITfProperty* property = nullptr;
    HRESULT result = context->GetProperty(GUID_PROP_ATTRIBUTE, &property);
    if (FAILED(result) || property == nullptr) {
        return FAILED(result) ? result : E_FAIL;
    }

    const bool has_converted_underline =
        (IsConverting() || (live_mode_ && conversion_.IsActive())) &&
        converted_display_attribute_atom_ != TF_INVALID_GUIDATOM;
    const TfGuidAtom base_atom =
        has_converted_underline
            ? converted_display_attribute_atom_
            : input_display_attribute_atom_;
    VARIANT base_value{};
    base_value.vt = VT_I4;
    base_value.lVal = static_cast<LONG>(base_atom);
    result = property->SetValue(edit_cookie, composition_range, &base_value);
    if (SUCCEEDED(result) && IsConverting() &&
        target_display_attribute_atom_ != TF_INVALID_GUIDATOM) {
        const auto [active_start, active_length] = conversion_.ActiveDisplayRange();
        const std::size_t display_length = conversion_.DisplayText().size();
        if (active_length > 0 && active_start <= display_length &&
            active_length <= display_length - active_start &&
            display_length <= static_cast<std::size_t>((std::numeric_limits<LONG>::max)())) {
            ITfRange* active_range = nullptr;
            result = composition_range->Clone(&active_range);
            if (SUCCEEDED(result) && active_range != nullptr) {
                LONG shifted = 0;
                result = active_range->ShiftStart(
                    edit_cookie, static_cast<LONG>(active_start), &shifted, nullptr);
                const std::size_t trailing = display_length - active_start - active_length;
                if (SUCCEEDED(result) && trailing > 0) {
                    result = active_range->ShiftEnd(
                        edit_cookie, -static_cast<LONG>(trailing), &shifted, nullptr);
                }
                if (SUCCEEDED(result)) {
                    VARIANT target_value{};
                    target_value.vt = VT_I4;
                    target_value.lVal = static_cast<LONG>(target_display_attribute_atom_);
                    result = property->SetValue(edit_cookie, active_range, &target_value);
                }
                active_range->Release();
            }
        }
    }
    property->Release();
    return result;
}

HRESULT TextService::ClearCompositionDisplayAttributes(
    TfEditCookie edit_cookie, ITfContext* context, ITfRange* composition_range) {
    if (context == nullptr || composition_range == nullptr) {
        return E_INVALIDARG;
    }
    ITfProperty* property = nullptr;
    const HRESULT property_result =
        context->GetProperty(GUID_PROP_ATTRIBUTE, &property);
    if (FAILED(property_result) || property == nullptr) {
        return FAILED(property_result) ? property_result : E_FAIL;
    }
    const HRESULT result = property->Clear(edit_cookie, composition_range);
    property->Release();
    return result;
}

void TextService::InitializeDisplayAttributeAtoms() {
    input_display_attribute_atom_ = TF_INVALID_GUIDATOM;
    converted_display_attribute_atom_ = TF_INVALID_GUIDATOM;
    target_display_attribute_atom_ = TF_INVALID_GUIDATOM;
    ITfCategoryMgr* category_manager = nullptr;
    if (FAILED(CoCreateInstance(
            CLSID_TF_CategoryMgr,
            nullptr,
            CLSCTX_INPROC_SERVER,
            IID_PPV_ARGS(&category_manager))) ||
        category_manager == nullptr) {
        return;
    }
    (void)category_manager->RegisterGUID(
        kInputDisplayAttributeGuid, &input_display_attribute_atom_);
    (void)category_manager->RegisterGUID(
        kConvertedDisplayAttributeGuid, &converted_display_attribute_atom_);
    (void)category_manager->RegisterGUID(
        kTargetDisplayAttributeGuid, &target_display_attribute_atom_);
    category_manager->Release();
}

void TextService::UpdateCandidateWindow(TfEditCookie edit_cookie, ITfContext* context) {
    const bool show_conversion = IsConverting();
    const bool show_live_hint =
        !show_conversion && IsLiveHintActive() && conversion_.VisibleActiveCandidates().size() >= 2;
    const bool show_incremental =
        settings_.incremental && !show_conversion && !show_live_hint && !incremental_candidates_.empty();
    if (!foreground_ || (!show_conversion && !show_live_hint && !show_incremental) ||
        composition_ == nullptr || context == nullptr) {
        candidate_layout_pending_ = false;
        candidate_window_.Hide();
        return;
    }

    ITfRange* range = nullptr;
    if (FAILED(composition_->GetRange(&range)) || range == nullptr) {
        candidate_layout_pending_ = false;
        candidate_window_.Hide();
        return;
    }
    ITfContextView* view = nullptr;
    HRESULT result = context->GetActiveView(&view);
    if (FAILED(result) || view == nullptr) {
        range->Release();
        candidate_layout_pending_ = false;
        candidate_window_.Hide();
        return;
    }

    RECT text_rectangle{};
    BOOL clipped = FALSE;
    result = E_FAIL;
    if (show_conversion || show_live_hint) {
        const auto [active_start, active_length] = conversion_.ActiveDisplayRange();
        const std::size_t display_length = conversion_.DisplayText().size();
        if (active_length > 0 && active_start <= display_length &&
            active_length <= display_length - active_start &&
            display_length <= static_cast<std::size_t>((std::numeric_limits<LONG>::max)())) {
            ITfRange* active_range = nullptr;
            if (SUCCEEDED(range->Clone(&active_range)) && active_range != nullptr) {
                LONG shifted = 0;
                HRESULT shift_result = active_range->ShiftStart(
                    edit_cookie, static_cast<LONG>(active_start), &shifted, nullptr);
                const std::size_t trailing = display_length - active_start - active_length;
                if (SUCCEEDED(shift_result) && trailing > 0) {
                    shift_result = active_range->ShiftEnd(
                        edit_cookie, -static_cast<LONG>(trailing), &shifted, nullptr);
                }
                if (SUCCEEDED(shift_result)) {
                    result = view->GetTextExt(edit_cookie, active_range, &text_rectangle, &clipped);
                    if (SUCCEEDED(result) &&
                        text_rectangle.left == 0 && text_rectangle.top == 0 &&
                        text_rectangle.right == 0 && text_rectangle.bottom == 0) {
                        result = E_FAIL;
                    }
                }
                active_range->Release();
            }
        }
    }
    if (FAILED(result) && result != TS_E_NOLAYOUT) {
        result = view->GetTextExt(edit_cookie, range, &text_rectangle, &clipped);
    }
    UNREFERENCED_PARAMETER(clipped);
    HWND owner = nullptr;
    view->GetWnd(&owner);
    view->Release();
    range->Release();
    if (result == TS_E_NOLAYOUT) {
        // Firefox and other asynchronous TSF text stores may not have layout
        // information immediately after SetText.  Keep the current candidate
        // data/window and retry when ITfTextLayoutSink reports a layout change.
        candidate_layout_pending_ = true;
        return;
    }
    if (FAILED(result)) {
        candidate_layout_pending_ = false;
        candidate_window_.Hide();
        return;
    }

    candidate_layout_pending_ = false;
    if (owner == nullptr) {
        owner = GetFocus();
    }
    if (owner != nullptr) {
        if (HWND root = GetAncestor(owner, GA_ROOT); root != nullptr) {
            owner = root;
        }
    }

    if (show_conversion) {
        const std::vector<commonime::ConversionCandidate> visible_candidates =
            conversion_.VisibleActiveCandidates();
        candidate_window_.Show(
            owner,
            text_rectangle,
            visible_candidates,
            conversion_.VisibleSelectedCandidateIndex(),
            conversion_.ActiveSegmentIndex(),
            conversion_.SegmentCount(),
            true,
            conversion_.ActiveFilter(),
            conversion_.AvailableFilters(),
            false);
    } else if (show_live_hint) {
        std::vector<commonime::ConversionCandidate> hint_candidates =
            conversion_.VisibleActiveCandidates();
        if (hint_candidates.size() > kLiveHintMaxCandidates) {
            hint_candidates.resize(kLiveHintMaxCandidates);
        }
        const std::size_t selected = (std::min)(
            conversion_.VisibleSelectedCandidateIndex(), hint_candidates.size() - 1);
        candidate_window_.Show(
            owner,
            text_rectangle,
            hint_candidates,
            selected,
            conversion_.ActiveSegmentIndex(),
            conversion_.SegmentCount(),
            true,
            commonime::CandidateFilter::All,
            {},
            true);
    } else {
        candidate_window_.Show(
            owner,
            text_rectangle,
            incremental_candidates_,
            0,
            0,
            1,
            false,
            commonime::CandidateFilter::All,
            {},
            true);
        // Freeze the enriched page only after it has reached the display path.
        incremental_suggestions_ready_ = incremental_suggestions_generated_;
    }
}

HRESULT TextService::RetryCandidateWindow(TfEditCookie edit_cookie, ITfContext* context) {
    candidate_layout_retry_queued_ = false;
    if (!candidate_layout_pending_ || context == nullptr || context != composition_context_ ||
        composition_ == nullptr) {
        candidate_layout_pending_ = false;
        return S_OK;
    }
    UpdateCandidateWindow(edit_cookie, context);
    return S_OK;
}

void TextService::AdviseLayoutSink(ITfContext* context) {
    if (context == nullptr ||
        (layout_sink_context_ == context && layout_sink_cookie_ != TF_INVALID_COOKIE)) {
        return;
    }
    UnadviseLayoutSink();

    ITfSource* source = nullptr;
    if (FAILED(context->QueryInterface(IID_PPV_ARGS(&source))) || source == nullptr) {
        return;
    }
    DWORD cookie = TF_INVALID_COOKIE;
    const HRESULT result = source->AdviseSink(
        IID_ITfTextLayoutSink, static_cast<ITfTextLayoutSink*>(this), &cookie);
    source->Release();
    if (SUCCEEDED(result)) {
        layout_sink_context_ = context;
        layout_sink_context_->AddRef();
        layout_sink_cookie_ = cookie;
    }
}

void TextService::UnadviseLayoutSink() {
    if (layout_sink_context_ != nullptr && layout_sink_cookie_ != TF_INVALID_COOKIE) {
        ITfSource* source = nullptr;
        if (SUCCEEDED(layout_sink_context_->QueryInterface(IID_PPV_ARGS(&source))) &&
            source != nullptr) {
            source->UnadviseSink(layout_sink_cookie_);
            source->Release();
        }
    }
    if (layout_sink_context_ != nullptr) {
        layout_sink_context_->Release();
        layout_sink_context_ = nullptr;
    }
    layout_sink_cookie_ = TF_INVALID_COOKIE;
    candidate_layout_pending_ = false;
    candidate_layout_retry_queued_ = false;
}

HRESULT TextService::EndComposition(TfEditCookie edit_cookie, bool remove_text) {
    if (composition_ == nullptr) {
        return S_OK;
    }

    ITfComposition* composition = composition_;
    composition->AddRef();
    ITfRange* range = nullptr;
    if (SUCCEEDED(composition->GetRange(&range)) && range != nullptr) {
        if (composition_context_ != nullptr) {
            // GUID_PROP_ATTRIBUTE is a range property, not temporary window state.
            // Clear it before ending the composition so converted text does not
            // retain the active-segment underline after commit.
            (void)ClearCompositionDisplayAttributes(
                edit_cookie, composition_context_, range);
        }
        if (remove_text) {
            range->SetText(edit_cookie, 0, nullptr, 0);
        }
        range->Release();
    }

    ClearCompositionReferences();
    const HRESULT result = composition->EndComposition(edit_cookie);
    composition->Release();
    return result;
}

void TextService::ClearCompositionReferences() {
    suggestion_timer_.Cancel();
    live_timer_.Cancel();
    CancelLiveHint();
    UnadviseLayoutSink();
    if (composition_ != nullptr) {
        composition_->Release();
        composition_ = nullptr;
    }
    if (composition_context_ != nullptr) {
        composition_context_->Release();
        composition_context_ = nullptr;
    }
}

void TextService::ResetInput() {
    candidate_window_.Hide();
    composer_.Clear();
    ClearCandidates();
    live_mode_ = false;
    preceding_line_context_.clear();
    display_override_.reset();
}

void TextService::SetKeyboardOpen(bool open) {
    if (!open) {
        suggestion_timer_.Cancel();
        live_timer_.Cancel();
        CancelLiveHint();
        ClearNextWordCandidates();
    }
    keyboard_open_fallback_ = open;
    if (input_mode_item_ != nullptr) {
        input_mode_item_->Update(open);
    }
    if (thread_manager_ == nullptr) {
        return;
    }

    ITfCompartmentMgr* compartment_manager = nullptr;
    if (FAILED(thread_manager_->QueryInterface(IID_PPV_ARGS(&compartment_manager)))) {
        return;
    }
    ITfCompartment* compartment = nullptr;
    if (SUCCEEDED(compartment_manager->GetCompartment(
            GUID_COMPARTMENT_KEYBOARD_OPENCLOSE, &compartment))) {
        VARIANT value{};
        value.vt = VT_I4;
        value.lVal = open ? 1 : 0;
        compartment->SetValue(client_id_, &value);
        compartment->Release();
    }
    compartment = nullptr;
    if (SUCCEEDED(compartment_manager->GetCompartment(
            GUID_COMPARTMENT_KEYBOARD_INPUTMODE_CONVERSION, &compartment))) {
        VARIANT value{};
        long conversion_mode = TF_CONVERSIONMODE_ALPHANUMERIC;
        if (SUCCEEDED(compartment->GetValue(&value)) && value.vt == VT_I4) {
            conversion_mode = value.lVal;
        }
        value.vt = VT_I4;
        value.lVal = open ? conversion_mode | TF_CONVERSIONMODE_NATIVE
                          : conversion_mode & ~TF_CONVERSIONMODE_NATIVE;
        compartment->SetValue(client_id_, &value);
        compartment->Release();
    }
    compartment_manager->Release();
}

}  // namespace commonime::tsf
