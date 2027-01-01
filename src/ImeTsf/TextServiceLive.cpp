#include "TextService.h"

#include <algorithm>
#include <utility>

namespace commonime::tsf {

namespace {

constexpr UINT kLiveConversionDelayMs = 220;
constexpr UINT kLiveShortConversionDelayMs = 350;
constexpr UINT kNextWordPollIntervalMs = 120;
constexpr UINT kNextWordDismissDelayMs = 4500;
constexpr std::size_t kLiveAutoConvertStride = 12;

[[nodiscard]] UINT LiveConversionDelayFor(std::wstring_view committed_prefix) noexcept {
    return committed_prefix.size() <= 2 ? kLiveShortConversionDelayMs : kLiveConversionDelayMs;
}

[[nodiscard]] bool IsHiraganaReading(std::wstring_view text) noexcept {
    if (text.empty()) {
        return false;
    }
    return std::ranges::all_of(text, [](wchar_t character) {
        return (character >= L'ぁ' && character <= L'ゖ') || character == L'ー';
    });
}

[[nodiscard]] bool HasPendingRomajiSuffix(std::wstring_view text) noexcept {
    if (text.empty()) {
        return false;
    }
    const auto pending = std::ranges::find_if(text, [](wchar_t character) {
        return !((character >= L'ぁ' && character <= L'ゖ') || character == L'ー');
    });
    return pending != text.end() &&
           std::ranges::all_of(pending, text.end(), [](wchar_t character) {
               return character >= L'a' && character <= L'z';
           });
}

[[nodiscard]] std::pair<std::wstring_view, std::wstring_view> SplitCommittedPrefix(
    std::wstring_view text) noexcept {
    std::size_t end = text.size();
    while (end > 0) {
        const wchar_t ch = text[end - 1];
        if ((ch >= L'a' && ch <= L'z') || (ch >= L'A' && ch <= L'Z')) {
            --end;
        } else {
            break;
        }
    }
    return {text.substr(0, end), text.substr(end)};
}

[[nodiscard]] bool IsLivePunctuation(wchar_t ch) noexcept {
    switch (ch) {
    case L'、':
    case L'。':
    case L'，':
    case L'．':
    case L'！':
    case L'？':
    case L'・':
    case L'「':
    case L'」':
    case L'（':
    case L'）':
        return true;
    default:
        return false;
    }
}

[[nodiscard]] bool ShouldTriggerLiveNow(
    std::wstring_view previous_converted, std::wstring_view committed_prefix) noexcept {
    if (committed_prefix.empty() || committed_prefix == previous_converted) {
        return false;
    }
    if (committed_prefix.size() < previous_converted.size()) {
        return true;
    }
    const wchar_t last = committed_prefix.back();
    if (IsLivePunctuation(last)) {
        return true;
    }
    if (committed_prefix.size() - previous_converted.size() >= kLiveAutoConvertStride) {
        return true;
    }
    return false;
}

}  // namespace

UINT TextService::LiveHintDelayMs() const noexcept {
    return settings_.live_hint_delay_ms > 0
               ? static_cast<UINT>(settings_.live_hint_delay_ms)
               : 0U;
}

std::wstring TextService::BuildLiveDisplayText() const {
    const std::wstring current = composer_.CurrentText();
    const auto [committed_prefix, pending_suffix] = SplitCommittedPrefix(current);
    if (conversion_.IsActive()) {
        const std::wstring_view converted_reading = conversion_.Reading();
        if (!converted_reading.empty() &&
            committed_prefix.size() >= converted_reading.size() &&
            committed_prefix.substr(0, converted_reading.size()) == converted_reading) {
            std::wstring result = conversion_.DisplayText();
            result.append(committed_prefix.substr(converted_reading.size()));
            result.append(pending_suffix);
            return result;
        }
    }
    return current;
}

void TextService::UpdateLiveConversion(bool force_convert) {
    live_timer_.Cancel();
    CancelLiveHint();
    if (!live_mode_) {
        return;
    }
    const std::wstring current = composer_.CurrentText();
    const std::wstring target_reading =
        force_convert ? composer_.FinalizedHiragana()
                      : std::wstring(SplitCommittedPrefix(current).first);
    if (target_reading.empty()) {
        conversion_.Clear();
        live_converted_reading_.clear();
        return;
    }

    const auto run_live_update = [&](const std::wstring& reading) -> bool {
        if (live_segmented_) {
            return conversion_.UpdateLive(
                reading, converter_, &learning_, preceding_line_context_, true);
        }
        return conversion_.UpdateLiveWhole(
            reading, converter_, &learning_, preceding_line_context_);
    };

    const UINT hint_delay_ms = LiveHintDelayMs();
    if (force_convert || ShouldTriggerLiveNow(live_converted_reading_, target_reading)) {
        if (run_live_update(target_reading)) {
            live_converted_reading_ = target_reading;
            if (!force_convert && target_reading == current && hint_delay_ms > 0) {
                ScheduleLiveHint(hint_delay_ms);
            }
        } else {
            conversion_.Clear();
            live_converted_reading_.clear();
        }
        return;
    }

    // If Backspace or editing invalidated the converted prefix, resync immediately.
    if (conversion_.IsActive()) {
        const std::wstring_view converted_reading = conversion_.Reading();
        if (target_reading.size() < converted_reading.size() ||
            target_reading.substr(0, converted_reading.size()) != converted_reading) {
            if (run_live_update(target_reading)) {
                live_converted_reading_ = target_reading;
                if (!force_convert && target_reading == current && hint_delay_ms > 0) {
                    ScheduleLiveHint(hint_delay_ms);
                }
            } else {
                conversion_.Clear();
                live_converted_reading_.clear();
            }
            return;
        }
    }

    if (foreground_ && target_reading != live_converted_reading_) {
        live_timer_.Schedule(LiveConversionDelayFor(target_reading));
    } else if (!force_convert && target_reading == current && conversion_.IsActive() &&
               hint_delay_ms > 0) {
        ScheduleLiveHint(hint_delay_ms);
    }
}

bool TextService::EnsureLiveEditingSession() {
    live_timer_.Cancel();
    const bool keep_hint_segment = IsLiveHintActive();
    CancelLiveHint();
    const std::wstring reading = composer_.FinalizedHiragana();
    if (reading.empty()) {
        return false;
    }
    if (!conversion_.IsActive() || conversion_.Reading() != reading) {
        const bool ok = live_segmented_
            ? conversion_.UpdateLive(
                  reading, converter_, &learning_, preceding_line_context_, true)
            : conversion_.UpdateLiveWhole(
                  reading, converter_, &learning_, preceding_line_context_);
        if (!ok) {
            return false;
        }
        live_converted_reading_ = reading;
    } else if (live_segmented_ && !keep_hint_segment) {
        conversion_.FocusLastSegment();
    }
    live_editing_ = true;
    explicit_katakana_ = false;
    UpdateConversionDisplay();
    return true;
}

bool TextService::EnsureLiveSegmentedSession() {
    live_timer_.Cancel();
    CancelLiveHint();
    const std::wstring reading = composer_.FinalizedHiragana();
    if (reading.empty()) {
        return false;
    }
    if (!live_segmented_ || !conversion_.IsActive() || conversion_.Reading() != reading) {
        if (!conversion_.UpdateLive(
                reading, converter_, &learning_, preceding_line_context_, true)) {
            return false;
        }
        live_converted_reading_ = reading;
        live_segmented_ = true;
    }
    live_editing_ = true;
    explicit_katakana_ = false;
    UpdateConversionDisplay();
    return true;
}

void TextService::OnLiveTimer(void* context) {
    auto* service = static_cast<TextService*>(context);
    service->AddRef();
    try {
        service->RefreshDelayedLiveConversion();
    } catch (...) {
        service->live_timer_.Cancel();
    }
    service->Release();
}

void TextService::RefreshDelayedLiveConversion() {
    if (!foreground_ || !IsKeyboardOpen() || !live_mode_ || live_editing_ ||
        display_override_.has_value() || composition_ == nullptr ||
        composition_context_ == nullptr) {
        return;
    }
    const std::wstring current = composer_.CurrentText();
    const std::wstring committed_prefix(SplitCommittedPrefix(current).first);
    if (committed_prefix.empty() || committed_prefix == live_converted_reading_) {
        return;
    }
    const bool ok = live_segmented_
        ? conversion_.UpdateLive(
              committed_prefix, converter_, &learning_, preceding_line_context_, true)
        : conversion_.UpdateLiveWhole(
              committed_prefix, converter_, &learning_, preceding_line_context_);
    if (!ok) {
        return;
    }
    live_converted_reading_ = committed_prefix;
    const UINT hint_delay_ms = LiveHintDelayMs();
    if (committed_prefix == current && hint_delay_ms > 0) {
        const UINT live_delay = LiveConversionDelayFor(committed_prefix);
        const UINT remaining_ms = hint_delay_ms > live_delay
                                      ? hint_delay_ms - live_delay
                                      : hint_delay_ms;
        ScheduleLiveHint(remaining_ms);
    }
    RequestEdit(composition_context_, EditAction::Update, DisplayText());
}

void TextService::ScheduleLiveHint(UINT delay_ms) {
    live_hint_timer_.Cancel();
    live_hint_visible_ = false;
    if (delay_ms == 0 || !foreground_ || !live_mode_ || live_editing_ ||
        display_override_.has_value()) {
        return;
    }
    live_hint_timer_.Schedule(delay_ms);
}

void TextService::CancelLiveHint() noexcept {
    live_hint_timer_.Cancel();
    live_hint_visible_ = false;
}

void TextService::OnLiveHintTimer(void* context) {
    auto* service = static_cast<TextService*>(context);
    service->AddRef();
    try {
        service->ShowDelayedLiveHint();
    } catch (...) {
        service->CancelLiveHint();
    }
    service->Release();
}

void TextService::ShowDelayedLiveHint() {
    if (!foreground_ || !IsKeyboardOpen() || !live_mode_ || live_editing_ ||
        display_override_.has_value() || composition_ == nullptr ||
        composition_context_ == nullptr || !conversion_.IsActive() ||
        LiveHintDelayMs() == 0) {
        return;
    }
    if (conversion_.Reading() != composer_.CurrentText()) {
        return;
    }
    conversion_.FocusLastSegment();
    const auto is_trivial_single_char_kana = [&]() {
        const std::wstring_view active_reading = conversion_.ActiveReading();
        if (active_reading.size() > 1) {
            return false;
        }
        const auto visible = conversion_.VisibleActiveCandidates();
        if (visible.empty()) {
            return true;
        }
        const std::size_t selected = conversion_.VisibleSelectedCandidateIndex();
        const auto& candidate = visible[selected < visible.size() ? selected : 0];
        return candidate.text == active_reading ||
               commonime::HasCandidateUiFlag(candidate.ui_flags, commonime::kCandidateUiKana) ||
               commonime::HasCandidateUiFlag(candidate.ui_flags, commonime::kCandidateUiSymbol);
    };
    while (is_trivial_single_char_kana()) {
        if (conversion_.ActiveSegmentIndex() == 0 || !conversion_.MoveActiveSegment(-1)) {
            return;
        }
    }
    if (conversion_.IsSegmentLocked(conversion_.ActiveSegmentIndex())) {
        return;
    }
    if (conversion_.VisibleActiveCandidates().size() < 2) {
        return;
    }
    live_hint_visible_ = true;
    (void)RequestCandidateWindowUpdate(composition_context_);
}

bool TextService::IsLiveHintActive() const noexcept {
    return live_mode_ && !live_editing_ && live_hint_visible_ &&
           !display_override_.has_value() && conversion_.IsActive();
}

void TextService::RefreshIncrementalCandidates() {
    suggestion_timer_.Cancel();
    incremental_suggestions_ready_ = false;
    incremental_suggestions_generated_ = false;
    incremental_reading_ = composer_.CurrentText();
    incremental_romaji_ = composer_.CorrectionInput();
    incremental_ordinary_candidates_.clear();
    if (conversion_.IsActive()) {
        incremental_candidates_.clear();
        return;
    }
    const std::wstring& current = incremental_reading_;
    if (IsHiraganaReading(current)) {
        // Keep one conversion pass and rank from the composition's learning
        // snapshot. No learning-file reads or locks on each keystroke.
        incremental_ordinary_candidates_ = converter_.Convert(current, preceding_line_context_);
        learning_.ReorderCached(current, incremental_ordinary_candidates_, preceding_line_context_);
        const auto visible_count = (std::min)(incremental_ordinary_candidates_.size(), CandidateWindow::kPageSize);
        incremental_candidates_.assign(incremental_ordinary_candidates_.begin(),
                                       incremental_ordinary_candidates_.begin() + visible_count);
    } else if (composer_.CanCorrectRomaji() ||
               KanaKanjiConverter::SuggestionReading(current).size() != current.size()) {
        // Broken romaji cannot use the kana converter. Display the actual input
        // until the idle timer can compare repair candidates with this fallback.
        incremental_ordinary_candidates_ = {{current, 0}};
        incremental_candidates_ = incremental_ordinary_candidates_;
    } else if (!HasPendingRomajiSuffix(current)) {
        incremental_candidates_.clear();
    }
    KanaKanjiConverter::PromoteLiteralKatakana(current, incremental_candidates_, settings_.katakana_rank);
    if (incremental_candidates_.size() > CandidateWindow::kPageSize) {
        incremental_candidates_.resize(CandidateWindow::kPageSize);
    }
    const auto suggestion_reading = KanaKanjiConverter::SuggestionReading(current);
    if (foreground_ && ((!suggestion_reading.empty() && suggestion_reading.size() <= 24 &&
                         suggestion_reading.size() != current.size()) ||
                        (IsHiraganaReading(current) && current.size() >= 3 && current.size() <= 24) ||
                        composer_.CanCorrectRomaji())) suggestion_timer_.Schedule();
}

void TextService::OnSuggestionTimer(void* context) {
    auto* service = static_cast<TextService*>(context);
    // The layout request can reenter TSF and release its reference to us.
    service->AddRef();
    try {
        service->RefreshDelayedSuggestions();
    } catch (...) {
        // A failed optional suggestion must not unwind into the host message loop.
        service->suggestion_timer_.Cancel();
    }
    service->Release();
}

void TextService::RefreshDelayedSuggestions() {
    if (!foreground_ || !IsKeyboardOpen() || IsConverting() ||
        (display_override_.has_value() && *display_override_ != incremental_reading_) ||
        composition_ == nullptr || composition_context_ == nullptr ||
        incremental_reading_ != composer_.CurrentText() || incremental_romaji_ != composer_.CorrectionInput() ||
        (!IsHiraganaReading(incremental_reading_) && !composer_.CanCorrectRomaji() &&
         KanaKanjiConverter::SuggestionReading(incremental_reading_).size() == incremental_reading_.size())) {
        return;
    }
    auto candidates = converter_.Suggest(incremental_reading_, incremental_ordinary_candidates_,
                                         incremental_romaji_, false, preceding_line_context_);
    learning_.ReorderCached(incremental_reading_, candidates, preceding_line_context_);
    KanaKanjiConverter::PromoteLiteralKatakana(incremental_reading_, candidates, settings_.katakana_rank);
    if (candidates.size() > CandidateWindow::kPageSize) candidates.resize(CandidateWindow::kPageSize);
    incremental_candidates_ = std::move(candidates);
    incremental_suggestions_generated_ = true;
    // Reuse the read-only layout retry; do not replace the host's composition.
    // This also works in text stores that cannot advise a layout sink.
    (void)RequestCandidateWindowUpdate(composition_context_);
}

void TextService::ClearCandidates() {
    explicit_katakana_ = false;
    suggestion_timer_.Cancel();
    live_timer_.Cancel();
    CancelLiveHint();
    live_editing_ = false;
    live_segmented_ = false;
    live_converted_reading_.clear();
    incremental_ordinary_candidates_.clear();
    incremental_reading_.clear();
    incremental_romaji_.clear();
    incremental_suggestions_ready_ = false;
    incremental_suggestions_generated_ = false;
    conversion_.Clear();
    incremental_candidates_.clear();
}

void TextService::ShowNextWordCandidates(TfEditCookie edit_cookie, ITfContext* context) {
    next_word_candidates_.clear();
    if (!foreground_ || !IsKeyboardOpen() || !settings_.next_word_prediction ||
        context == nullptr || last_committed_line_context_.empty()) {
        return;
    }
    auto predictions = converter_.PredictNext(
        last_committed_line_context_, kLiveHintMaxCandidates);
    if (predictions.empty()) {
        return;
    }

    TF_SELECTION selection{};
    ULONG fetched = 0;
    if (FAILED(context->GetSelection(
            edit_cookie, TF_DEFAULT_SELECTION, 1, &selection, &fetched)) ||
        fetched != 1 || selection.range == nullptr) {
        return;
    }
    selection.range->Collapse(edit_cookie, TF_ANCHOR_END);
    ITfContextView* view = nullptr;
    HRESULT result = context->GetActiveView(&view);
    if (FAILED(result) || view == nullptr) {
        selection.range->Release();
        return;
    }
    RECT text_rectangle{};
    BOOL clipped = FALSE;
    result = view->GetTextExt(edit_cookie, selection.range, &text_rectangle, &clipped);
    UNREFERENCED_PARAMETER(clipped);
    HWND owner = nullptr;
    view->GetWnd(&owner);
    view->Release();
    selection.range->Release();
    if (FAILED(result)) {
        return;
    }
    if (owner == nullptr) {
        owner = GetFocus();
    }
    if (owner != nullptr) {
        if (HWND root = GetAncestor(owner, GA_ROOT); root != nullptr) {
            owner = root;
        }
    }

    next_word_candidates_ = std::move(predictions);
    GUITHREADINFO gui_info{sizeof(GUITHREADINFO)};
    if (GetGUIThreadInfo(GetCurrentThreadId(), &gui_info) != 0) {
        next_word_focus_hwnd_ = gui_info.hwndFocus;
    } else {
        next_word_focus_hwnd_ = GetFocus();
    }
    // Defer snapshotting rcCaret until the first poll tick so the host app can
    // finish laying out the newly committed text and repositioning its caret.
    next_word_caret_rect_ = {};
    next_word_has_caret_ = false;
    next_word_deadline_ = GetTickCount64() + kNextWordDismissDelayMs;
    candidate_window_.Show(
        owner,
        text_rectangle,
        next_word_candidates_,
        0,
        0,
        1,
        true,
        commonime::CandidateFilter::All,
        {},
        true);
    next_word_timer_.Schedule(kNextWordPollIntervalMs);
}

void TextService::ClearNextWordCandidates() noexcept {
    next_word_timer_.Cancel();
    next_word_focus_hwnd_ = nullptr;
    next_word_caret_rect_ = {};
    next_word_has_caret_ = false;
    next_word_deadline_ = 0;
    if (!next_word_candidates_.empty()) {
        next_word_candidates_.clear();
        candidate_window_.Hide();
    }
}

void TextService::OnNextWordTimeout(void* context) {
    auto* service = static_cast<TextService*>(context);
    service->AddRef();
    if (!service->next_word_candidates_.empty()) {
        bool dismiss = !service->foreground_ || !service->IsKeyboardOpen() ||
                       service->IsComposing() ||
                       GetTickCount64() >= service->next_word_deadline_;
        if (!dismiss) {
            GUITHREADINFO gui_info{sizeof(GUITHREADINFO)};
            if (GetGUIThreadInfo(GetCurrentThreadId(), &gui_info) != 0) {
                if (gui_info.hwndFocus != service->next_word_focus_hwnd_) {
                    dismiss = true;
                } else if (!service->next_word_has_caret_) {
                    if (!IsRectEmpty(&gui_info.rcCaret)) {
                        service->next_word_caret_rect_ = gui_info.rcCaret;
                        service->next_word_has_caret_ = true;
                    }
                } else if (!IsRectEmpty(&gui_info.rcCaret) &&
                           !EqualRect(&gui_info.rcCaret, &service->next_word_caret_rect_)) {
                    dismiss = true;
                }
            } else if (GetFocus() != service->next_word_focus_hwnd_) {
                dismiss = true;
            }
        }
        if (dismiss) {
            service->ClearNextWordCandidates();
        } else {
            service->next_word_timer_.Schedule(kNextWordPollIntervalMs);
        }
    }
    service->Release();
}

}  // namespace commonime::tsf
