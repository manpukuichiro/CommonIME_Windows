#pragma once

#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "CandidateLearning.h"
#include "KanaKanjiConverter.h"

namespace commonime {

class ConversionSession final {
public:
    struct SegmentSummary final {
        std::size_t reading_start = 0;
        std::size_t reading_end = 0;
        std::wstring text;
        bool locked = false;
    };

    [[nodiscard]] static bool ShouldHoldLiveKana(
        std::wstring_view segment_reading,
        const ConversionCandidate& top) noexcept;

    bool Begin(
        std::wstring reading,
        const KanaKanjiConverter& converter,
        CandidateLearning* learning = nullptr,
        std::wstring preceding_context = {});
    bool BeginFromPreview(
        std::wstring reading,
        const KanaKanjiConverter& converter,
        CandidateLearning* learning,
        std::wstring preceding_context,
        std::wstring preferred_text,
        std::vector<ConversionCandidate> preview_candidates = {},
        std::wstring_view romaji = {});
    bool BeginPrediction(
        std::wstring reading,
        const KanaKanjiConverter& converter,
        CandidateLearning* learning = nullptr,
        std::wstring_view romaji = {});
    bool UpdateLive(
        std::wstring reading,
        const KanaKanjiConverter& converter,
        CandidateLearning* learning = nullptr,
        std::wstring preceding_context = {},
        bool focus_last_segment = true);
    bool UpdateLiveWhole(
        std::wstring reading,
        const KanaKanjiConverter& converter,
        CandidateLearning* learning = nullptr,
        std::wstring preceding_context = {});
    void Clear();

    [[nodiscard]] bool IsActive() const noexcept;
    [[nodiscard]] bool IsPrediction() const noexcept;
    [[nodiscard]] std::wstring DisplayText() const;
    [[nodiscard]] std::wstring_view Reading() const noexcept;
    [[nodiscard]] std::wstring_view ActiveReading() const noexcept;
    [[nodiscard]] const std::vector<ConversionCandidate>& ActiveCandidates() const noexcept;
    [[nodiscard]] std::vector<ConversionCandidate> VisibleActiveCandidates() const;
    [[nodiscard]] std::size_t SelectedCandidateIndex() const noexcept;
    [[nodiscard]] std::size_t VisibleSelectedCandidateIndex() const noexcept;
    [[nodiscard]] std::size_t ActiveSegmentIndex() const noexcept;
    [[nodiscard]] std::size_t SegmentCount() const noexcept;
    [[nodiscard]] std::vector<SegmentSummary> SegmentSummaries() const;
    [[nodiscard]] bool IsSegmentLocked(std::size_t index) const noexcept;
    [[nodiscard]] std::size_t LockedReadingLength() const noexcept;
    [[nodiscard]] std::pair<std::size_t, std::size_t> ActiveDisplayRange() const noexcept;
    [[nodiscard]] CandidateFilter ActiveFilter() const noexcept;
    [[nodiscard]] std::vector<CandidateFilter> AvailableFilters() const;

    bool SelectCandidate(int direction);
    bool SelectVisibleCandidate(std::size_t visible_index);
    bool SelectCandidatePage(int direction, std::size_t page_size);
    bool CycleCandidateFilter(int direction);
    bool SetCandidateFilter(CandidateFilter filter);
    bool AdjustActiveBoundary(int direction);
    bool MoveActiveSegment(int direction);
    bool FocusLastSegment() noexcept;
    bool LearnSelectedCandidates();
    bool LearnLeadingSegments(std::size_t count);

private:
    struct Segment final {
        std::size_t start = 0;
        std::size_t end = 0;
        std::vector<ConversionCandidate> candidates;
        std::size_t selected_index = 0;
        bool selection_changed = false;
        bool locked = false;
        std::wstring candidate_context;
    };

    [[nodiscard]] Segment BuildSegment(
        std::size_t start,
        std::size_t end,
        bool prefer_hiragana,
        std::wstring_view preferred_text = {},
        bool promote_literal = true) const;
    [[nodiscard]] const Segment* ActiveSegment() const noexcept;
    [[nodiscard]] Segment* ActiveSegment() noexcept;
    [[nodiscard]] std::wstring_view ContextBefore(std::size_t start) const noexcept;
    void RefreshActiveContext();
    [[nodiscard]] bool CandidateMatchesFilter(const ConversionCandidate& candidate) const noexcept;
    [[nodiscard]] std::vector<std::size_t> VisibleCandidateIndices() const;

    const KanaKanjiConverter* converter_ = nullptr;
    CandidateLearning* learning_ = nullptr;
    std::wstring reading_;
    std::wstring preceding_context_;
    std::vector<Segment> segments_;
    std::size_t active_segment_index_ = 0;
    CandidateFilter active_filter_ = CandidateFilter::All;
    bool prediction_ = false;
    // The user moved a segment boundary: the result may be a word assembled
    // from parts the converter cannot build itself (日高 + 屋).
    bool boundary_adjusted_ = false;
};

}  // namespace commonime
