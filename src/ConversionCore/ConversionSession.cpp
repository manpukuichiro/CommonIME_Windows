#include "ConversionSession.h"

#include <algorithm>
#include <iterator>
#include <utility>

namespace commonime {
namespace {

[[nodiscard]] bool EndsClause(std::wstring_view text) noexcept {
    if (text.empty()) {
        return false;
    }
    switch (text.back()) {
    case L'、':
    case L'。':
    case L'，':
    case L'．':
    case L'！':
    case L'？':
    case L'!':
    case L'?':
    case L'；':
    case L';':
    case L'\n':
    case L'\r':
        return true;
    default:
        return false;
    }
}

[[nodiscard]] bool IsPureLiveHiragana(std::wstring_view text) noexcept {
    if (text.empty()) {
        return false;
    }
    for (const wchar_t ch : text) {
        if (!((ch >= L'ぁ' && ch <= L'ゖ') || ch == L'ー')) {
            return false;
        }
    }
    return true;
}

constexpr std::int64_t kLiveRewriteHysteresisMargin = 2500;
constexpr std::size_t kLiveHysteresisSearchLimit = 6;

}  // namespace

// Conservative confidence guard for automatic live conversion: hold forced
// unseen ateji/fragments in hiragana while keeping all candidates reachable
// if the user explicitly opens or taps them.
bool ConversionSession::ShouldHoldLiveKana(
    std::wstring_view segment_reading,
    const ConversionCandidate& top) noexcept {
    if (!IsPureLiveHiragana(segment_reading) || top.text == segment_reading ||
        segment_reading.size() > 6) {
        return false;
    }
    if (HasCandidateUiFlag(top.ui_flags, kCandidateUiLearned) ||
        !top.comparison_cost.has_value()) {
        return false;
    }
    const std::int64_t comparison_cost = *top.comparison_cost;
    const std::int64_t per_char =
        comparison_cost / static_cast<std::int64_t>(segment_reading.size());
    // kFeatureLanguageModel == 3 in KanaKanjiConverter's 6-feature vector.
    const std::int64_t lm_cost = top.reranker_features[3];
    if (top.has_invalid_inflection_split && lm_cost >= 0 && per_char >= 3500) {
        return true;
    }
    if (!top.exact_dictionary_match && lm_cost >= 0 && per_char >= 4000) {
        return true;
    }
    if (!top.exact_dictionary_match && per_char >= 4750) {
        return true;
    }
    if (top.exact_dictionary_match && segment_reading.size() <= 2 &&
        lm_cost >= 0 && comparison_cost >= 14000) {
        return true;
    }
    return false;
}

bool ConversionSession::Begin(
    std::wstring reading,
    const KanaKanjiConverter& converter,
    CandidateLearning* learning,
    std::wstring preceding_context) {
    Clear();
    if (reading.empty()) {
        return false;
    }

    converter_ = &converter;
    learning_ = learning;
    if (learning_ != nullptr) {
        (void)learning_->Refresh();
    }
    reading_ = std::move(reading);
    preceding_context_ = std::move(preceding_context);
    std::vector<ReadingSegment> reading_segments =
        converter.SegmentReading(reading_, preceding_context_);
    // Segments must tile the reading; a gap would vanish from the display, so
    // an inconsistent analysis falls back to one whole-reading segment.
    std::size_t covered = 0;
    for (const ReadingSegment& reading_segment : reading_segments) {
        if (reading_segment.length == 0 || reading_segment.start != covered ||
            reading_segment.length > reading_.size() - reading_segment.start) {
            covered = 0;
            break;
        }
        covered += reading_segment.length;
    }
    if (covered != reading_.size()) {
        reading_segments.clear();
    }
    for (const ReadingSegment& reading_segment : reading_segments) {
        segments_.push_back(BuildSegment(
            reading_segment.start,
            reading_segment.start + reading_segment.length,
            false,
            reading_segment.text));
    }
    if (segments_.empty()) {
        segments_.push_back(BuildSegment(0, reading_.size(), false));
    }
    return !segments_.front().candidates.empty();
}

bool ConversionSession::BeginFromPreview(
    std::wstring reading,
    const KanaKanjiConverter& converter,
    CandidateLearning* learning,
    std::wstring preceding_context,
    std::wstring preferred_text,
    std::vector<ConversionCandidate> preview_candidates,
    std::wstring_view romaji) {
    Clear();
    if (reading.empty()) {
        return false;
    }

    converter_ = &converter;
    learning_ = learning;
    if (learning_ != nullptr) {
        (void)learning_->Refresh();
    }
    reading_ = std::move(reading);
    preceding_context_ = std::move(preceding_context);
    Segment segment = BuildSegment(0, reading_.size(), false, preferred_text, false);
    segment.candidates = converter.Suggest(reading_, std::move(segment.candidates), romaji, true, preceding_context_);
    const bool has_displayed_suggestions = !preview_candidates.empty();
    if (!preview_candidates.empty()) {
        // Retain the displayed candidates and their metadata. Newly available
        // unchanged readings must still precede any displayed corrections.
        for (auto& candidate : segment.candidates) {
            if (std::ranges::find(preview_candidates, candidate.text, &ConversionCandidate::text) ==
                preview_candidates.end()) {
                preview_candidates.push_back(std::move(candidate));
            }
        }
        segment.candidates = std::move(preview_candidates);
        std::stable_partition(segment.candidates.begin(), segment.candidates.end(), [](const auto& candidate) {
            return !HasCandidateUiFlag(candidate.ui_flags, kCandidateUiCorrection);
        });
    }
    const auto preferred = std::ranges::find(
        segment.candidates, preferred_text, &ConversionCandidate::text);
    if (has_displayed_suggestions && preferred != segment.candidates.end()) {
        // Space was pressed while this whole-reading candidate was visible.
        // Keep that user-visible choice first even if deferred learning
        // reordering produced a different formal-conversion order.
        std::rotate(
            segment.candidates.begin(),
            preferred,
            std::next(preferred));
        segment.selected_index = 0;
    }
    if (!has_displayed_suggestions) {
        KanaKanjiConverter::PromoteLiteralKatakana(reading_, segment.candidates, converter.Settings().katakana_rank);
    }
    if (segment.candidates.empty()) {
        Clear();
        return false;
    }
    segments_.push_back(std::move(segment));
    return true;
}

bool ConversionSession::BeginPrediction(
    std::wstring reading,
    const KanaKanjiConverter& converter,
    CandidateLearning* learning,
    std::wstring_view romaji) {
    Clear();
    if (reading.size() < 2 || !converter.Settings().prediction) {
        return false;
    }
    converter_ = &converter;
    learning_ = learning;
    if (learning_ != nullptr) {
        (void)learning_->Refresh();
    }
    reading_ = std::move(reading);
    Segment segment;
    segment.start = 0;
    segment.end = reading_.size();
    auto words = converter.Predict(reading_);
    auto continuations = converter.PredictContinuation(reading_, words.empty() ? 24 : 4);
    if (words.empty()) words = std::move(continuations);
    // Preserve the old first choice and word order, while reserving reachable
    // slots for names and continuations. A name no longer suppresses a sentence.
    const std::size_t first_count = (std::min)(words.size(), std::size_t{4});
    segment.candidates.insert(segment.candidates.end(), words.begin(), words.begin() + first_count);
    const auto append_extra = [&](std::vector<ConversionCandidate> extra) {
        for (auto& candidate : extra) {
            if (std::ranges::find(words, candidate.text, &ConversionCandidate::text) == words.end() &&
                std::ranges::find(segment.candidates, candidate.text, &ConversionCandidate::text) ==
                    segment.candidates.end()) {
                segment.candidates.push_back(std::move(candidate));
            }
        }
    };
    append_extra(converter.PredictProperNames(reading_));
    append_extra(std::move(continuations));
    segment.candidates.insert(segment.candidates.end(), words.begin() + first_count, words.end());
    if (learning_ != nullptr) {
        learning_->ReorderCached(reading_, segment.candidates);
    }
    // Corrections are deliberately outside ordinary learning and reranking.
    auto corrections = converter.Suggest(reading_, {}, romaji, true);
    std::erase_if(corrections, [](const ConversionCandidate& candidate) {
        return !HasCandidateUiFlag(candidate.ui_flags, kCandidateUiCorrection);
    });
    append_extra(std::move(corrections));
    if (segment.candidates.empty()) {
        Clear();
        return false;
    }
    segment.selection_changed = true;
    segments_.push_back(std::move(segment));
    prediction_ = true;
    return true;
}

bool ConversionSession::UpdateLive(
    std::wstring reading,
    const KanaKanjiConverter& converter,
    CandidateLearning* learning,
    std::wstring preceding_context,
    bool focus_last_segment) {
    if (reading.empty()) {
        Clear();
        return false;
    }

    const bool was_active = IsActive() && !prediction_;
    const std::wstring previous_reading = std::move(reading_);
    std::vector<Segment> previous_segments = std::move(segments_);
    const bool previous_boundary_adjusted = boundary_adjusted_;

    converter_ = &converter;
    learning_ = learning;
    if (learning_ != nullptr && !was_active) {
        (void)learning_->Refresh();
    }
    reading_ = std::move(reading);
    preceding_context_ = std::move(preceding_context);
    segments_.clear();
    active_filter_ = CandidateFilter::All;
    prediction_ = false;
    boundary_adjusted_ = false;

    std::size_t locked_prefix_count = 0;
    if (was_active) {
        std::size_t matched_segments = 0;
        for (const Segment& segment : previous_segments) {
            if (segment.end > reading_.size() || segment.end > previous_reading.size() ||
                std::wstring_view(previous_reading).substr(segment.start, segment.end - segment.start) !=
                    std::wstring_view(reading_).substr(segment.start, segment.end - segment.start)) {
                break;
            }
            ++matched_segments;
            if (segment.locked) {
                locked_prefix_count = matched_segments;
            }
        }
    }

    std::size_t locked_end = 0;
    if (locked_prefix_count > 0) {
        segments_.reserve(locked_prefix_count + 4);
        for (std::size_t index = 0; index < locked_prefix_count; ++index) {
            segments_.push_back(std::move(previous_segments[index]));
        }
        locked_end = segments_.back().end;
        boundary_adjusted_ = previous_boundary_adjusted;
    }

    if (locked_end < reading_.size()) {
        const std::wstring_view tail_reading = std::wstring_view(reading_).substr(locked_end);
        const std::wstring_view tail_context = ContextBefore(locked_end);
        std::vector<ReadingSegment> reading_segments =
            converter.SegmentReading(tail_reading, tail_context);
        std::size_t covered = 0;
        for (const ReadingSegment& reading_segment : reading_segments) {
            if (reading_segment.length == 0 || reading_segment.start != covered ||
                reading_segment.length > tail_reading.size() - reading_segment.start) {
                covered = 0;
                break;
            }
            covered += reading_segment.length;
        }
        if (covered != tail_reading.size()) {
            reading_segments.clear();
        }
        if (reading_segments.empty()) {
            Segment built = BuildSegment(locked_end, reading_.size(), false);
            const std::wstring_view seg_reading =
                std::wstring_view(reading_).substr(locked_end);
            if (!built.candidates.empty() &&
                ShouldHoldLiveKana(seg_reading, built.candidates.front())) {
                const auto kana = std::ranges::find(
                    built.candidates, seg_reading, &ConversionCandidate::text);
                if (kana != built.candidates.end()) {
                    built.selected_index =
                        static_cast<std::size_t>(kana - built.candidates.begin());
                }
            }
            segments_.push_back(std::move(built));
        } else {
            const bool typing_forward = reading_.size() >= previous_reading.size();
            for (std::size_t seg_index = 0; seg_index < reading_segments.size(); ++seg_index) {
                const ReadingSegment& reading_segment = reading_segments[seg_index];
                const std::size_t start = locked_end + reading_segment.start;
                const std::size_t end = start + reading_segment.length;
                const std::wstring_view seg_reading =
                    std::wstring_view(reading_).substr(start, end - start);
                const std::wstring_view seg_context = ContextBefore(start);
                const bool is_earlier_segment = seg_index + 1 < reading_segments.size();
                bool reused = false;
                std::wstring previous_surface;
                if (was_active) {
                    for (std::size_t prev_index = locked_prefix_count;
                         prev_index < previous_segments.size(); ++prev_index) {
                        Segment& previous = previous_segments[prev_index];
                        if (previous.start == start && previous.end == end &&
                            previous.end <= previous_reading.size() &&
                            std::wstring_view(previous_reading).substr(start, end - start) ==
                                seg_reading &&
                            previous.candidate_context == seg_context &&
                            !previous.candidates.empty()) {
                            const std::size_t prev_selected =
                                previous.selected_index < previous.candidates.size()
                                    ? previous.selected_index
                                    : 0;
                            if (previous.candidates.front().text == reading_segment.text) {
                                previous.selected_index = prev_selected;
                                previous.selection_changed = false;
                                previous.locked = false;
                                segments_.push_back(std::move(previous));
                                reused = true;
                            } else {
                                previous_surface = previous.candidates[prev_selected].text;
                            }
                            break;
                        }
                    }
                }
                if (!reused) {
                    Segment built = BuildSegment(start, end, false, reading_segment.text);
                    bool kept_by_hysteresis = false;
                    // Stabilize earlier segments against marginal score flicker while
                    // typing forward: only rewrite if the new winner beats the previous
                    // surface by a clear margin or the previous surface left the top group.
                    if (is_earlier_segment && typing_forward &&
                        !previous_surface.empty() && previous_surface != seg_reading &&
                        !built.candidates.empty() &&
                        built.candidates.front().text != previous_surface &&
                        !HasCandidateUiFlag(built.candidates.front().ui_flags, kCandidateUiLearned) &&
                        built.candidates.front().comparison_cost.has_value()) {
                        const std::size_t limit =
                            (std::min)(built.candidates.size(), kLiveHysteresisSearchLimit);
                        for (std::size_t ci = 1; ci < limit; ++ci) {
                            const auto& candidate = built.candidates[ci];
                            if (candidate.text != previous_surface) continue;
                            if (candidate.comparison_cost.has_value() &&
                                *built.candidates.front().comparison_cost +
                                        kLiveRewriteHysteresisMargin >
                                    *candidate.comparison_cost) {
                                std::rotate(
                                    built.candidates.begin(),
                                    built.candidates.begin() + static_cast<std::ptrdiff_t>(ci),
                                    built.candidates.begin() + static_cast<std::ptrdiff_t>(ci + 1));
                                built.selected_index = 0;
                                kept_by_hysteresis = true;
                            }
                            break;
                        }
                    }
                    if (!kept_by_hysteresis && !built.candidates.empty() &&
                        ShouldHoldLiveKana(seg_reading, built.candidates.front())) {
                        const auto kana = std::ranges::find(
                            built.candidates, seg_reading, &ConversionCandidate::text);
                        if (kana != built.candidates.end()) {
                            built.selected_index =
                                static_cast<std::size_t>(kana - built.candidates.begin());
                        }
                    }
                    segments_.push_back(std::move(built));
                }
            }
        }
    }

    if (segments_.empty()) {
        segments_.push_back(BuildSegment(0, reading_.size(), false));
    }
    if (focus_last_segment || active_segment_index_ >= segments_.size()) {
        active_segment_index_ = segments_.size() - 1;
    }
    return !segments_.empty() && !segments_.back().candidates.empty();
}

bool ConversionSession::UpdateLiveWhole(
    std::wstring reading,
    const KanaKanjiConverter& converter,
    CandidateLearning* learning,
    std::wstring preceding_context) {
    if (reading.empty() || !converter.IsReady()) {
        Clear();
        return false;
    }
    if (IsActive() && !prediction_ && !segments_.empty() &&
        segments_.front().locked &&
        segments_.front().end <= reading.size() &&
        segments_.front().end <= reading_.size() &&
        std::wstring_view(reading_).substr(0, segments_.front().end) ==
            std::wstring_view(reading).substr(0, segments_.front().end)) {
        return UpdateLive(
            std::move(reading), converter, learning, std::move(preceding_context), true);
    }
    Clear();
    converter_ = &converter;
    learning_ = learning;
    reading_ = std::move(reading);
    preceding_context_ = std::move(preceding_context);
    prediction_ = false;
    boundary_adjusted_ = false;

    // Split only on punctuation / bracket characters and convert each clause via
    // Convert() so whole-range live conversion handles sentences with 、/。/（
    // while using both 2-pass topic embeddings and the distilled Transformer
    // reranker on every clause.
    auto is_clause_delim = [](wchar_t ch) noexcept {
        switch (ch) {
        case L'、': case L'。': case L'，': case L'．':
        case L'！': case L'？': case L'!': case L'?':
        case L'；': case L';': case L'：': case L':':
        case L'（': case L'）': case L'(': case L')':
        case L'「': case L'」': case L'『': case L'』':
        case L'【': case L'】': case L'・': case L'…':
        case L'　': case L' ': case L'\n': case L'\r':
            return true;
        default:
            return false;
        }
    };
    bool has_delim = false;
    for (const wchar_t ch : reading_) {
        if (is_clause_delim(ch)) {
            has_delim = true;
            break;
        }
    }
    std::wstring preferred_whole;
    if (has_delim) {
        std::wstring running_context = preceding_context_;
        std::size_t pos = 0;
        while (pos < reading_.size()) {
            if (is_clause_delim(reading_[pos])) {
                preferred_whole.push_back(reading_[pos]);
                running_context.push_back(reading_[pos]);
                ++pos;
                continue;
            }
            std::size_t end = pos;
            while (end < reading_.size() && !is_clause_delim(reading_[end])) {
                ++end;
            }
            const std::wstring_view clause =
                std::wstring_view(reading_).substr(pos, end - pos);
            auto candidates = converter.Convert(clause, running_context);
            if (!candidates.empty() && learning != nullptr) {
                learning->ReorderCached(clause, candidates, running_context);
            }
            const std::wstring piece =
                candidates.empty() ? std::wstring(clause) : candidates.front().text;
            preferred_whole.append(piece);
            running_context.append(piece);
            pos = end;
        }
    }
    Segment built = BuildSegment(0, reading_.size(), false, preferred_whole);
    if (!built.candidates.empty() &&
        ShouldHoldLiveKana(reading_, built.candidates.front())) {
        const auto kana = std::ranges::find(
            built.candidates, reading_, &ConversionCandidate::text);
        if (kana != built.candidates.end()) {
            built.selected_index =
                static_cast<std::size_t>(kana - built.candidates.begin());
        }
    }
    // Surface curated common phrase predictions in the 4-item live hint popup
    // right after the live-converted #1 candidate without altering #1 itself.
    if (!has_delim && !built.candidates.empty()) {
        auto phrase_preds = converter.PredictCommonPhrases(reading_, 2);
        if (!phrase_preds.empty()) {
            std::size_t insert_pos = (std::min)(built.candidates.size(), std::size_t{1});
            if (built.selected_index >= insert_pos) {
                // Keep selected_index pointing at the same candidate after insertion.
                insert_pos = (std::min)(built.candidates.size(), built.selected_index + 1);
            }
            for (auto& pred : phrase_preds) {
                if (std::ranges::find(built.candidates, pred.text, &ConversionCandidate::text) ==
                    built.candidates.end()) {
                    built.candidates.insert(
                        built.candidates.begin() + static_cast<std::ptrdiff_t>(insert_pos++),
                        std::move(pred));
                }
            }
        }
    }
    segments_.push_back(std::move(built));
    active_segment_index_ = 0;
    return !segments_.empty() && !segments_.front().candidates.empty();
}

void ConversionSession::Clear() {
    converter_ = nullptr;
    learning_ = nullptr;
    reading_.clear();
    preceding_context_.clear();
    segments_.clear();
    active_segment_index_ = 0;
    active_filter_ = CandidateFilter::All;
    prediction_ = false;
    boundary_adjusted_ = false;
}

bool ConversionSession::IsActive() const noexcept {
    return !segments_.empty();
}

bool ConversionSession::IsPrediction() const noexcept {
    return prediction_ && IsActive();
}

std::wstring ConversionSession::DisplayText() const {
    if (!IsActive()) {
        return reading_;
    }

    std::wstring display;
    for (const Segment& segment : segments_) {
        if (segment.selected_index < segment.candidates.size()) {
            display.append(segment.candidates[segment.selected_index].text);
        }
    }
    return display;
}

std::wstring_view ConversionSession::Reading() const noexcept {
    return reading_;
}

std::wstring_view ConversionSession::ActiveReading() const noexcept {
    const Segment* segment = ActiveSegment();
    return segment == nullptr
               ? std::wstring_view{}
               : std::wstring_view(reading_).substr(segment->start, segment->end - segment->start);
}

const std::vector<ConversionCandidate>& ConversionSession::ActiveCandidates() const noexcept {
    static const std::vector<ConversionCandidate> empty;
    const Segment* segment = ActiveSegment();
    return segment == nullptr ? empty : segment->candidates;
}

std::vector<ConversionCandidate> ConversionSession::VisibleActiveCandidates() const {
    std::vector<ConversionCandidate> visible;
    const Segment* segment = ActiveSegment();
    if (segment == nullptr) {
        return visible;
    }
    visible.reserve(segment->candidates.size());
    for (const ConversionCandidate& candidate : segment->candidates) {
        if (CandidateMatchesFilter(candidate)) {
            visible.push_back(candidate);
        }
    }
    return visible;
}

std::size_t ConversionSession::SelectedCandidateIndex() const noexcept {
    const Segment* segment = ActiveSegment();
    return segment == nullptr ? 0 : segment->selected_index;
}

std::size_t ConversionSession::VisibleSelectedCandidateIndex() const noexcept {
    const Segment* segment = ActiveSegment();
    if (segment == nullptr) {
        return 0;
    }
    std::size_t visible_index = 0;
    for (std::size_t index = 0; index < segment->candidates.size(); ++index) {
        if (!CandidateMatchesFilter(segment->candidates[index])) {
            continue;
        }
        if (index == segment->selected_index) {
            return visible_index;
        }
        ++visible_index;
    }
    return 0;
}

std::size_t ConversionSession::ActiveSegmentIndex() const noexcept {
    return active_segment_index_;
}

std::size_t ConversionSession::SegmentCount() const noexcept {
    return segments_.size();
}

std::vector<ConversionSession::SegmentSummary> ConversionSession::SegmentSummaries() const {
    std::vector<SegmentSummary> result;
    result.reserve(segments_.size());
    for (const Segment& segment : segments_) {
        const std::wstring text = segment.selected_index < segment.candidates.size()
                                      ? segment.candidates[segment.selected_index].text
                                      : reading_.substr(segment.start, segment.end - segment.start);
        result.push_back({segment.start, segment.end, text, segment.locked});
    }
    return result;
}

bool ConversionSession::IsSegmentLocked(std::size_t index) const noexcept {
    return index < segments_.size() && segments_[index].locked;
}

std::size_t ConversionSession::LockedReadingLength() const noexcept {
    std::size_t locked_end = 0;
    for (const Segment& segment : segments_) {
        if (segment.locked) {
            locked_end = segment.end;
        }
    }
    return locked_end;
}

std::pair<std::size_t, std::size_t> ConversionSession::ActiveDisplayRange() const noexcept {
    std::size_t start = 0;
    for (std::size_t index = 0; index < segments_.size(); ++index) {
        const Segment& segment = segments_[index];
        const std::size_t length = segment.selected_index < segment.candidates.size()
                                       ? segment.candidates[segment.selected_index].text.size()
                                       : 0;
        if (index == active_segment_index_) {
            return {start, length};
        }
        start += length;
    }
    return {0, 0};
}

CandidateFilter ConversionSession::ActiveFilter() const noexcept {
    return active_filter_;
}

std::vector<CandidateFilter> ConversionSession::AvailableFilters() const {
    std::vector<CandidateFilter> filters{CandidateFilter::All};
    const Segment* segment = ActiveSegment();
    if (segment == nullptr || prediction_) {
        return filters;
    }
    const auto has_match = [segment](CandidateFilter filter) {
        return std::ranges::any_of(segment->candidates, [filter](const ConversionCandidate& candidate) {
            const bool single = HasCandidateUiFlag(candidate.ui_flags, kCandidateUiSingleKanji);
            const bool kana = HasCandidateUiFlag(candidate.ui_flags, kCandidateUiKana);
            switch (filter) {
            case CandidateFilter::Normal:
                return !single && !kana;
            case CandidateFilter::SingleKanji:
                return single;
            case CandidateFilter::Kana:
                return kana;
            default:
                return true;
            }
        });
    };
    for (CandidateFilter filter : {
             CandidateFilter::Normal, CandidateFilter::SingleKanji, CandidateFilter::Kana}) {
        if (has_match(filter)) {
            filters.push_back(filter);
        }
    }
    return filters;
}

bool ConversionSession::SelectCandidate(int direction) {
    Segment* segment = ActiveSegment();
    if (segment == nullptr || segment->candidates.empty() || direction == 0) {
        return false;
    }
    const std::vector<std::size_t> visible = VisibleCandidateIndices();
    if (visible.empty()) {
        return false;
    }
    const auto selected = std::ranges::find(visible, segment->selected_index);
    std::size_t position = selected == visible.end()
                               ? 0
                               : static_cast<std::size_t>(selected - visible.begin());
    position = direction > 0
                   ? (position + 1) % visible.size()
                   : (position == 0 ? visible.size() - 1 : position - 1);
    segment->selected_index = visible[position];
    segment->selection_changed = true;
    segment->locked = true;
    return true;
}

bool ConversionSession::SelectVisibleCandidate(std::size_t visible_index) {
    Segment* segment = ActiveSegment();
    const std::vector<std::size_t> visible = VisibleCandidateIndices();
    if (segment == nullptr || visible_index >= visible.size()) {
        return false;
    }
    segment->selected_index = visible[visible_index];
    segment->selection_changed = true;
    segment->locked = true;
    return true;
}

bool ConversionSession::SelectCandidatePage(int direction, std::size_t page_size) {
    Segment* segment = ActiveSegment();
    if (segment == nullptr || segment->candidates.empty() || direction == 0 || page_size == 0) {
        return false;
    }
    const std::vector<std::size_t> visible = VisibleCandidateIndices();
    if (visible.empty()) {
        return false;
    }
    const auto selected = std::ranges::find(visible, segment->selected_index);
    const std::size_t selected_position = selected == visible.end()
                                              ? 0
                                              : static_cast<std::size_t>(selected - visible.begin());
    const std::size_t page_count = (visible.size() + page_size - 1) / page_size;
    const std::size_t current_page = selected_position / page_size;
    const std::size_t selected_page = direction > 0
                                          ? (current_page + 1) % page_count
                                          : (current_page == 0 ? page_count - 1 : current_page - 1);
    segment->selected_index = visible[selected_page * page_size];
    segment->selection_changed = true;
    segment->locked = true;
    return true;
}

bool ConversionSession::CycleCandidateFilter(int direction) {
    if (direction == 0 || prediction_) {
        return false;
    }
    const std::vector<CandidateFilter> filters = AvailableFilters();
    if (filters.size() <= 1) {
        return false;
    }
    const auto current = std::ranges::find(filters, active_filter_);
    std::size_t position = current == filters.end()
                               ? 0
                               : static_cast<std::size_t>(current - filters.begin());
    position = direction > 0
                   ? (position + 1) % filters.size()
                   : (position == 0 ? filters.size() - 1 : position - 1);
    return SetCandidateFilter(filters[position]);
}

bool ConversionSession::SetCandidateFilter(CandidateFilter filter) {
    if (prediction_) {
        return false;
    }
    const std::vector<CandidateFilter> filters = AvailableFilters();
    if (std::ranges::find(filters, filter) == filters.end()) {
        return false;
    }
    if (active_filter_ == filter) {
        return false;
    }
    active_filter_ = filter;
    Segment* segment = ActiveSegment();
    const std::vector<std::size_t> visible = VisibleCandidateIndices();
    if (segment == nullptr || visible.empty()) {
        active_filter_ = CandidateFilter::All;
        return false;
    }
    segment->selected_index = visible.front();
    segment->selection_changed = true;
    segment->locked = true;
    return true;
}

bool ConversionSession::AdjustActiveBoundary(int direction) {
    Segment* active = ActiveSegment();
    if (active == nullptr || direction == 0) {
        return false;
    }

    if (direction < 0) {
        if (active->end - active->start <= 1) {
            return false;
        }
        --active->end;
        const std::size_t active_end = active->end;
        segments_[active_segment_index_] = BuildSegment(active->start, active_end, false);
        segments_[active_segment_index_].locked = true;
        if (active_segment_index_ + 1 < segments_.size()) {
            Segment& next = segments_[active_segment_index_ + 1];
            next = BuildSegment(active_end, next.end, true);
        } else {
            segments_.push_back(BuildSegment(active_end, reading_.size(), true));
        }
        active_filter_ = CandidateFilter::All;
        boundary_adjusted_ = true;
        return true;
    }

    if (active_segment_index_ + 1 >= segments_.size()) {
        return false;
    }
    Segment& next = segments_[active_segment_index_ + 1];
    const std::size_t new_end = active->end + 1;
    const std::size_t active_start = active->start;
    const std::size_t next_end = next.end;
    segments_[active_segment_index_] = BuildSegment(active_start, new_end, false);
    segments_[active_segment_index_].locked = true;
    if (new_end == next_end) {
        segments_.erase(segments_.begin() + static_cast<std::ptrdiff_t>(active_segment_index_ + 1));
    } else {
        segments_[active_segment_index_ + 1] = BuildSegment(new_end, next_end, true);
    }
    active_filter_ = CandidateFilter::All;
    boundary_adjusted_ = true;
    return true;
}

bool ConversionSession::MoveActiveSegment(int direction) {
    if (!IsActive() || direction == 0) {
        return false;
    }
    if (direction < 0) {
        if (active_segment_index_ == 0) {
            return false;
        }
        --active_segment_index_;
        active_filter_ = CandidateFilter::All;
        RefreshActiveContext();
        return true;
    }
    if (active_segment_index_ + 1 >= segments_.size()) {
        return false;
    }
    ++active_segment_index_;
    active_filter_ = CandidateFilter::All;
    RefreshActiveContext();
    return true;
}

bool ConversionSession::FocusLastSegment() noexcept {
    if (!IsActive() || segments_.empty()) {
        return false;
    }
    active_segment_index_ = segments_.size() - 1;
    active_filter_ = CandidateFilter::All;
    return true;
}

std::wstring_view ConversionSession::ContextBefore(std::size_t start) const noexcept {
    if (start == 0) {
        return EndsClause(preceding_context_) ? std::wstring_view{} : preceding_context_;
    }
    for (const Segment& previous : segments_) {
        if (previous.end == start && previous.selected_index < previous.candidates.size()) {
            const auto& text = previous.candidates[previous.selected_index].text;
            return EndsClause(text) ? std::wstring_view{} : text;
        }
    }
    return {};
}

void ConversionSession::RefreshActiveContext() {
    Segment* segment = ActiveSegment();
    // Merely visiting a segment must not discard the full-sentence result or
    // an explicit user choice. Rebuild only after its actual left context changes.
    if (prediction_ || segment == nullptr || segment->selection_changed ||
        segment->candidate_context == ContextBefore(segment->start)) return;
    *segment = BuildSegment(segment->start, segment->end, false);
    // BuildSegment leaves selection_changed false: automatic reranking is not learning.
}

bool ConversionSession::LearnLeadingSegments(std::size_t count) {
    if (learning_ == nullptr || !IsActive() || count == 0) {
        return false;
    }
    const std::size_t limit = (std::min)(count, segments_.size());
    std::vector<LearnedCandidate> selected;
    selected.reserve(limit);
    std::wstring context;
    for (std::size_t index = 0; index < limit; ++index) {
        const Segment& segment = segments_[index];
        if (segment.selected_index >= segment.candidates.size()) {
            context.clear();
            continue;
        }
        const auto& candidate = segment.candidates[segment.selected_index];
        const std::wstring& selected_text = candidate.text;
        if (segment.selection_changed &&
            !HasCandidateUiFlag(candidate.ui_flags, kCandidateUiCorrection)) {
            selected.push_back(
                {reading_.substr(segment.start, segment.end - segment.start),
                 selected_text,
                 context});
        }
        context = EndsClause(selected_text) ? std::wstring{} : selected_text;
    }
    if (selected.empty()) return false;
    return learning_->Learn(selected);
}

bool ConversionSession::LearnSelectedCandidates() {
    if (learning_ == nullptr || !IsActive()) {
        return false;
    }
    std::vector<LearnedCandidate> selected;
    selected.reserve(segments_.size());
    // The host document context affects ranking for this session, but is not
    // persisted in the user's learning file.
    std::wstring context;
    for (const Segment& segment : segments_) {
        if (segment.selected_index >= segment.candidates.size()) {
            context.clear();
            continue;
        }
        const auto& candidate = segment.candidates[segment.selected_index];
        const std::wstring& selected_text = candidate.text;
        if (segment.selection_changed &&
            !HasCandidateUiFlag(candidate.ui_flags, kCandidateUiCorrection)) {
            selected.push_back(
                {reading_.substr(segment.start, segment.end - segment.start),
                 selected_text,
                 context});
        }
        // Unchanged segments still supply context to the following segment.
        // Match BuildSegment's clause boundary handling without persisting host text.
        context = EndsClause(selected_text) ? std::wstring{} : selected_text;
    }
    // A short word assembled across segments after moving a boundary (ひだか|や →
    // 日高 + 屋) is also learned for the whole reading, so the next conversion of
    // ひだかや offers 日高屋 first even though the converter cannot build it.
    constexpr std::size_t kMaximumAssembledReading = 12;
    const bool assembled =
        boundary_adjusted_ && segments_.size() >= 2 && reading_.size() >= 2 &&
        reading_.size() <= kMaximumAssembledReading &&
        std::ranges::all_of(reading_, [](wchar_t character) {
            return (character >= L'ぁ' && character <= L'ゖ') || character == L'ー';
        }) &&
        std::ranges::all_of(segments_, [](const Segment& segment) {
            return segment.selected_index < segment.candidates.size() &&
                   !HasCandidateUiFlag(segment.candidates[segment.selected_index].ui_flags,
                                       kCandidateUiCorrection);
        });
    if (assembled) {
        const std::wstring joined = DisplayText();
        const auto whole = converter_->Convert(reading_);
        if (joined != reading_ && (whole.empty() || whole.front().text != joined)) {
            selected.push_back({reading_, joined, {}});
        }
    }
    if (selected.empty()) return false;
    return learning_->Learn(selected);
}

ConversionSession::Segment ConversionSession::BuildSegment(
    std::size_t start,
    std::size_t end,
    bool prefer_hiragana,
    std::wstring_view preferred_text,
    bool promote_literal) const {
    Segment segment;
    segment.start = start;
    segment.end = end;
    if (converter_ == nullptr || start >= end || end > reading_.size()) {
        return segment;
    }

    const std::wstring_view segment_reading =
        std::wstring_view(reading_).substr(start, end - start);
    const std::wstring_view context = ContextBefore(start);
    segment.candidate_context = context;
    segment.candidates = converter_->Convert(segment_reading, context);
    if (segment.candidates.empty()) {
        segment.candidates.push_back({
            std::wstring(segment_reading), 0, {}, 0, kCandidateUiKana});
    }
    if (!preferred_text.empty() &&
        std::ranges::find(segment.candidates, preferred_text, &ConversionCandidate::text) ==
            segment.candidates.end()) {
        // The full-sentence analyzer can find a path that is pruned from the
        // standalone segment's capped candidate list.  Keep that analyzed
        // result selectable so the conversion session does not silently fall
        // back to an unrelated homophone.
        segment.candidates.insert(
            segment.candidates.begin(),
            {std::wstring(preferred_text),
             0,
             {},
             0,
             preferred_text == segment_reading ? kCandidateUiKana : kCandidateUiNone});
    }
    const std::size_t produced_count = segment.candidates.size();
    if (learning_ != nullptr) {
        learning_->ReorderCached(segment_reading, segment.candidates, context);
    }
    // A learned word the converter cannot produce (an assembled 日高屋) was
    // appended by learning; the analyzer's surface must not displace it.
    const bool restored_first =
        segment.candidates.size() > produced_count && !segment.candidates.empty() &&
        HasCandidateUiFlag(segment.candidates.front().ui_flags, kCandidateUiLearned) &&
        learning_->ExplicitCountCached(segment_reading, segment.candidates.front().text, {}) > 0;
    const bool has_learned_first =
        learning_ != nullptr && !segment.candidates.empty() &&
        (restored_first ||
         learning_->ExplicitCountCached(
             segment_reading, segment.candidates.front().text, context) > 0);
    if (!preferred_text.empty() && !has_learned_first) {
        const auto preferred = std::ranges::find(
            segment.candidates, preferred_text, &ConversionCandidate::text);
        if (preferred != segment.candidates.end()) {
            // The analyzer's preferred surface is the initial conversion
            // result.  Put it at the front instead of opening the candidate
            // window on a late page while it is selected.
            std::rotate(
                segment.candidates.begin(),
                preferred,
                std::next(preferred));
            segment.selected_index = 0;
        }
    }
    // Keep corrections after unchanged candidates, including after segment
    // resizing, before restoring an explicitly selected kana representation.
    segment.candidates = converter_->MergeCorrections(
        segment_reading, std::move(segment.candidates), converter_->Correct(segment_reading), context);
    if (promote_literal) {
        KanaKanjiConverter::PromoteLiteralKatakana(segment_reading, segment.candidates, converter_->Settings().katakana_rank);
    }
    if (prefer_hiragana) {
        const auto found = std::ranges::find(
            segment.candidates, segment_reading, &ConversionCandidate::text);
        if (found != segment.candidates.end()) {
            segment.selected_index = static_cast<std::size_t>(found - segment.candidates.begin());
        }
    }
    return segment;
}

const ConversionSession::Segment* ConversionSession::ActiveSegment() const noexcept {
    return active_segment_index_ < segments_.size() ? &segments_[active_segment_index_] : nullptr;
}

ConversionSession::Segment* ConversionSession::ActiveSegment() noexcept {
    return active_segment_index_ < segments_.size() ? &segments_[active_segment_index_] : nullptr;
}

bool ConversionSession::CandidateMatchesFilter(
    const ConversionCandidate& candidate) const noexcept {
    const bool single = HasCandidateUiFlag(candidate.ui_flags, kCandidateUiSingleKanji);
    const bool kana = HasCandidateUiFlag(candidate.ui_flags, kCandidateUiKana);
    switch (active_filter_) {
    case CandidateFilter::Normal:
        return !single && !kana;
    case CandidateFilter::SingleKanji:
        return single;
    case CandidateFilter::Kana:
        return kana;
    default:
        return true;
    }
}

std::vector<std::size_t> ConversionSession::VisibleCandidateIndices() const {
    std::vector<std::size_t> indices;
    const Segment* segment = ActiveSegment();
    if (segment == nullptr) {
        return indices;
    }
    indices.reserve(segment->candidates.size());
    for (std::size_t index = 0; index < segment->candidates.size(); ++index) {
        if (CandidateMatchesFilter(segment->candidates[index])) {
            indices.push_back(index);
        }
    }
    return indices;
}

}  // namespace commonime
