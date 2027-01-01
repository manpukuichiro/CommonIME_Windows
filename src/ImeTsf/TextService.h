#pragma once

#include <msctf.h>

#include <atomic>
#include <cstddef>
#include <optional>
#include <string>
#include <vector>

#include "CandidateWindow.h"
#include "CandidateLearning.h"
#include "ConversionSession.h"
#include "EditSession.h"
#include "InputModeLangBarItem.h"
#include "InputSuggestionTimer.h"
#include "KanaKanjiConverter.h"
#include "ModeIndicatorWindow.h"
#include "RomajiComposer.h"
#include "UserDictionary.h"

namespace commonime::tsf {

class TextService final : public ITfTextInputProcessorEx,
                          public ITfKeyEventSink,
                          public ITfCompositionSink,
                          public ITfTextLayoutSink,
                          public ITfDisplayAttributeProvider {
public:
    TextService();

    static HRESULT CreateInstance(IUnknown* outer, REFIID interface_id, void** object);

    STDMETHODIMP QueryInterface(REFIID interface_id, void** object) override;
    STDMETHODIMP_(ULONG) AddRef() override;
    STDMETHODIMP_(ULONG) Release() override;

    STDMETHODIMP Activate(ITfThreadMgr* thread_manager, TfClientId client_id) override;
    STDMETHODIMP ActivateEx(ITfThreadMgr* thread_manager, TfClientId client_id, DWORD flags) override;
    STDMETHODIMP Deactivate() override;

    STDMETHODIMP OnSetFocus(BOOL foreground) override;
    STDMETHODIMP OnTestKeyDown(ITfContext* context, WPARAM key, LPARAM flags, BOOL* eaten) override;
    STDMETHODIMP OnTestKeyUp(ITfContext* context, WPARAM key, LPARAM flags, BOOL* eaten) override;
    STDMETHODIMP OnKeyDown(ITfContext* context, WPARAM key, LPARAM flags, BOOL* eaten) override;
    STDMETHODIMP OnKeyUp(ITfContext* context, WPARAM key, LPARAM flags, BOOL* eaten) override;
    STDMETHODIMP OnPreservedKey(ITfContext* context, REFGUID guid, BOOL* eaten) override;

    STDMETHODIMP OnCompositionTerminated(TfEditCookie edit_cookie, ITfComposition* composition) override;
    STDMETHODIMP OnLayoutChange(
        ITfContext* context, TfLayoutCode code, ITfContextView* view) override;
    STDMETHODIMP EnumDisplayAttributeInfo(IEnumTfDisplayAttributeInfo** enumerator) override;
    STDMETHODIMP GetDisplayAttributeInfo(
        REFGUID guid, ITfDisplayAttributeInfo** info) override;

    HRESULT ApplyEdit(TfEditCookie edit_cookie, ITfContext* context, EditAction action, const std::wstring& text);
    HRESULT ApplyCandidateSelection(TfEditCookie edit_cookie, ITfContext* context,
        std::size_t index, const std::wstring& text, const std::wstring& expected_reading);
    HRESULT ApplyFilterSelection(TfEditCookie edit_cookie, ITfContext* context,
        commonime::CandidateFilter filter);
    HRESULT ApplyCandidateNavigation(TfEditCookie edit_cookie, ITfContext* context,
        int delta, bool by_page);
    HRESULT ApplyCommitAndContinue(TfEditCookie edit_cookie, ITfContext* context,
        const std::wstring& committed_text, const std::wstring& display_text);

private:
    friend class InputModeLangBarItem;
    friend class ModeIndicatorEditSession;
    friend class CandidateLayoutEditSession;
    virtual ~TextService();

    enum class KeyCommand {
        None,
        Character,
        FullwidthSpace,
        Backspace,
        Commit,
        Cancel,
        Predict,
        Convert,
        SelectNumberedCandidate,
        PreviousCandidate,
        NextCandidatePage,
        PreviousCandidatePage,
        ShortenSegment,
        LengthenSegment,
        PreviousSegment,
        NextSegment,
        PreviousCandidateCategory,
        NextCandidateCategory,
        ToggleInput,
        InputOn,
        InputOff,
        Hiragana,
        Katakana,
        HalfwidthKatakana,
        FullwidthLatin,
        HalfwidthLatin,
    };

    struct ClassifiedKey final {
        KeyCommand command = KeyCommand::None;
        wchar_t character = L'\0';
        std::size_t candidate_number = 0;
    };

    [[nodiscard]] ClassifiedKey ClassifyKey(WPARAM key) const;
    [[nodiscard]] bool IsComposing() const noexcept;
    [[nodiscard]] std::wstring DisplayText() const;
    [[nodiscard]] std::wstring FinalText() const;
    [[nodiscard]] bool IsConverting() const noexcept;
    [[nodiscard]] bool IsPredicting() const noexcept;
    [[nodiscard]] bool IsKeyboardOpen() const;
    bool RequestEdit(ITfContext* context, EditAction action, std::wstring text);
    bool RequestCommitAndContinue(ITfContext* context, std::wstring committed_text, std::wstring display_text);
    void SelectCandidate(int direction);
    bool SelectNumberedCandidate(std::size_t number);
    void StartPrediction();
    void SelectCandidatePage(int direction);
    void AdjustSegmentBoundary(int direction);
    void MoveActiveSegment(int direction);
    void CycleCandidateCategory(int direction);
    void UpdateConversionDisplay();
    void UpdateLiveConversion(bool force_convert);
    bool EnsureLiveEditingSession();
    bool EnsureLiveSegmentedSession();
    [[nodiscard]] std::wstring BuildLiveDisplayText() const;
    static void OnLiveTimer(void* context);
    void RefreshDelayedLiveConversion();
    static constexpr std::size_t kLiveHintMaxCandidates = 4;
    [[nodiscard]] UINT LiveHintDelayMs() const noexcept;
    void ScheduleLiveHint(UINT delay_ms);
    void CancelLiveHint() noexcept;
    static void OnLiveHintTimer(void* context);
    void ShowDelayedLiveHint();
    [[nodiscard]] bool IsLiveHintActive() const noexcept;
    void ShowNextWordCandidates(TfEditCookie edit_cookie, ITfContext* context);
    void ClearNextWordCandidates() noexcept;
    static void OnNextWordTimeout(void* context);
    void RefreshIncrementalCandidates();
    static void OnSuggestionTimer(void* context);
    static void OnCandidateClicked(void* context, std::size_t index, const std::wstring& text);
    static void OnFilterClicked(void* context, commonime::CandidateFilter filter);
    static void OnCandidateNavigated(void* context, int delta, bool by_page);
    void RefreshDelayedSuggestions();
    void ClearCandidates();
    void SetInputOpen(ITfContext* context, bool open);
    void ShowModeIndicator(ITfContext* context, bool open);
    HRESULT ShowModeIndicatorAtSelection(
        TfEditCookie edit_cookie, ITfContext* context, bool open);
    void ShowModeIndicatorFallback(bool open);
    void ToggleInputFromLanguageBar();
    void SetInputOpenFromLanguageBar(bool open);
    void RegisterPreservedKeys(ITfKeystrokeMgr* keystroke_manager);
    void UnregisterPreservedKeys(ITfKeystrokeMgr* keystroke_manager);
    [[nodiscard]] std::wstring ReadPrecedingLineContext(
        TfEditCookie edit_cookie, ITfContext* context) const;
    [[nodiscard]] std::wstring ReadLineContextBefore(TfEditCookie edit_cookie, ITfRange* anchor) const;
    void RecordCommittedLineContext(ITfContext* context, std::wstring_view text);
    void ClearCommittedLineContext() noexcept;
    HRESULT EnsureComposition(TfEditCookie edit_cookie, ITfContext* context);
    HRESULT SetCompositionText(TfEditCookie edit_cookie, ITfContext* context, const std::wstring& text);
    HRESULT SetCompositionDisplayAttributes(
        TfEditCookie edit_cookie, ITfContext* context, ITfRange* composition_range);
    HRESULT ClearCompositionDisplayAttributes(
        TfEditCookie edit_cookie, ITfContext* context, ITfRange* composition_range);
    void InitializeDisplayAttributeAtoms();
    void UpdateCandidateWindow(TfEditCookie edit_cookie, ITfContext* context);
    HRESULT RequestCandidateWindowUpdate(ITfContext* context);
    HRESULT RetryCandidateWindow(TfEditCookie edit_cookie, ITfContext* context);
    void AdviseLayoutSink(ITfContext* context);
    void UnadviseLayoutSink();
    HRESULT EndComposition(TfEditCookie edit_cookie, bool remove_text);
    void ClearCompositionReferences();
    void ResetInput();
    void SetKeyboardOpen(bool open);

    std::atomic<ULONG> reference_count_ = 1;
    ITfThreadMgr* thread_manager_ = nullptr;
    TfClientId client_id_ = TF_CLIENTID_NULL;
    ITfComposition* composition_ = nullptr;
    ITfContext* composition_context_ = nullptr;
    ITfContext* layout_sink_context_ = nullptr;
    DWORD layout_sink_cookie_ = TF_INVALID_COOKIE;
    commonime::RomajiComposer composer_;
    commonime::UserSettings settings_;
    commonime::KanaKanjiConverter converter_;
    commonime::CandidateLearning learning_;
    commonime::UserDictionary user_dictionary_;
    commonime::ConversionSession conversion_;
    std::vector<commonime::ConversionCandidate> next_word_candidates_;
    HWND next_word_focus_hwnd_ = nullptr;
    RECT next_word_caret_rect_{};
    bool next_word_has_caret_ = false;
    ULONGLONG next_word_deadline_ = 0;
    std::vector<commonime::ConversionCandidate> incremental_candidates_;
    std::vector<commonime::ConversionCandidate> incremental_ordinary_candidates_;
    std::wstring incremental_reading_;
    std::wstring incremental_romaji_;
    InputSuggestionTimer suggestion_timer_;
    InputSuggestionTimer live_timer_;
    InputSuggestionTimer live_hint_timer_;
    InputSuggestionTimer next_word_timer_;
    bool live_mode_ = false;
    bool live_editing_ = false;
    bool live_segmented_ = false;
    bool live_hint_visible_ = false;
    std::wstring live_converted_reading_;
    bool incremental_suggestions_ready_ = false;
    bool incremental_suggestions_generated_ = false;
    bool foreground_ = true;
    std::wstring preceding_line_context_;
    std::wstring last_committed_line_context_;
    ITfContext* last_committed_context_ = nullptr;
    std::optional<std::wstring> display_override_;
    bool explicit_katakana_ = false;
    CandidateWindow candidate_window_;
    ModeIndicatorWindow mode_indicator_window_;
    InputModeLangBarItem* input_mode_item_ = nullptr;
    bool keyboard_open_fallback_ = true;
    bool jis_toggle_key_registered_ = false;
    bool us_toggle_key_registered_ = false;
    bool oem_auto_toggle_key_registered_ = false;
    bool oem_enlw_toggle_key_registered_ = false;
    bool convert_input_on_key_registered_ = false;
    bool alternative_convert_input_on_key_registered_ = false;
    bool nonconvert_input_off_key_registered_ = false;
    bool alternative_nonconvert_input_off_key_registered_ = false;
    bool candidate_layout_pending_ = false;
    bool candidate_layout_retry_queued_ = false;
    TfGuidAtom input_display_attribute_atom_ = TF_INVALID_GUIDATOM;
    TfGuidAtom converted_display_attribute_atom_ = TF_INVALID_GUIDATOM;
    TfGuidAtom target_display_attribute_atom_ = TF_INVALID_GUIDATOM;
};

}  // namespace commonime::tsf
