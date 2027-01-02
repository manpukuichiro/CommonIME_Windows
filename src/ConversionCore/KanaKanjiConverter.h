#pragma once

#include <cstddef>
#include <cstdint>
#include <array>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>
#include "TransformerReranker.h"
#include "UserSettings.h"

namespace commonime {

class UserDictionary;

inline constexpr std::size_t kRerankerFeatureCount = 6;
inline constexpr std::size_t kNeuralNumericFeatureCount = 11;
inline constexpr std::size_t kNeuralHashDimension = 128;
inline constexpr std::size_t kNeuralHiddenSize = 32;
inline constexpr std::size_t kNeuralGateFeatureCount = 12;
inline constexpr std::size_t kNeuralInputSize =
    kNeuralNumericFeatureCount + kNeuralHashDimension;
inline constexpr std::size_t kNeuralV7NumericFeatureCount = 22;
inline constexpr std::size_t kNeuralV7HashDimension = 512;
inline constexpr std::size_t kNeuralV7HiddenSize = 64;
inline constexpr std::size_t kNeuralV7InputSize =
    kNeuralV7NumericFeatureCount + kNeuralV7HashDimension;

enum CandidateUiFlag : std::uint32_t {
    kCandidateUiNone = 0,
    kCandidateUiPrediction = 1U << 0U,
    kCandidateUiSingleKanji = 1U << 1U,
    kCandidateUiKana = 1U << 2U,
    kCandidateUiProperNoun = 1U << 3U,
    kCandidateUiLearned = 1U << 4U,
    kCandidateUiSymbol = 1U << 5U,
    kCandidateUiOrthographicVariant = 1U << 6U,
    kCandidateUiCorrection = 1U << 7U,
};

enum class CandidateFilter : std::uint8_t {
    All,
    Normal,
    SingleKanji,
    Kana,
};

[[nodiscard]] constexpr bool HasCandidateUiFlag(
    std::uint32_t flags, CandidateUiFlag flag) noexcept {
    return (flags & static_cast<std::uint32_t>(flag)) != 0;
}

struct ConversionCandidate final {
    std::wstring text;
    std::int64_t score = 0;
    std::array<std::int64_t, kRerankerFeatureCount> reranker_features{};
    std::uint64_t diversity_signature = 0;
    std::uint32_t ui_flags = kCandidateUiNone;
    std::wstring neural_structure;
    std::uint64_t lexical_diversity_signature = 0;
    bool uses_lexical_expansion = false;
    // True when the unchanged reading itself has a whole-word dictionary hit.
    // This is ranking evidence only and is not shown in the candidate UI.
    bool exact_dictionary_match = false;
    // True for an adjectival noun followed by the productive suffix 性.
    bool productive_sei_suffix = false;
    // Dictionary reading for a suggested correction; never replaces the input.
    std::wstring corrected_reading;
    // Shared lexical/context cost before neural ranking. Unlike score, this
    // remains in dictionary cost units and can be compared across input edits.
    std::optional<std::int64_t> comparison_cost;
    // Preserve explicit invalid-inflection evidence through neural reranking.
    bool has_invalid_inflection_split = false;
};

struct ReadingSegment final {
    std::size_t start = 0;
    std::size_t length = 0;
    std::wstring text;
};

class KanaKanjiConverter final {
public:
    // Presentation shortcut: keep the first two choices and expose the literal reading.
    static void PromoteLiteralKatakana(
        std::wstring_view reading, std::vector<ConversionCandidate>& candidates, int rank = 3);
    KanaKanjiConverter() = default;
    explicit KanaKanjiConverter(std::span<const std::byte> data);

    bool Reset(std::span<const std::byte> data);
    bool ResetLanguageModel(std::span<const std::byte> data);
    bool ResetReranker(std::span<const std::byte> data);
    bool ResetNeuralReranker(std::span<const std::byte> data);
    bool ResetTransformerReranker(std::span<const std::byte> data);
    bool ResetTopicEmbeddings(std::span<const std::byte> data);
    [[nodiscard]] bool IsReady() const noexcept;
    [[nodiscard]] bool HasLanguageModel() const noexcept;
    [[nodiscard]] bool HasReranker() const noexcept;
    [[nodiscard]] bool HasNeuralReranker() const noexcept;
    [[nodiscard]] bool HasTransformerReranker() const noexcept;
    [[nodiscard]] bool HasTopicEmbeddings() const noexcept;
    void SetTransformerBlendAlpha(float alpha) noexcept;
    void SetTopicWeight(float weight) noexcept;
    [[nodiscard]] bool HasConnectionCosts() const noexcept;
    // Last phrase, excluding surrounding punctuation. Used by both TSF and suggestions.
    [[nodiscard]] static std::wstring_view SuggestionReading(std::wstring_view reading) noexcept;
    [[nodiscard]] std::vector<ConversionCandidate> Convert(
        std::wstring_view reading,
        std::wstring_view preceding_context = {},
        std::size_t maximum_ordinary_candidates = 24,
        std::size_t short_reading_beam_width = 0) const;
    [[nodiscard]] std::vector<ConversionCandidate> Predict(
        std::wstring_view prefix, std::size_t maximum_candidates = 24) const;
    [[nodiscard]] std::vector<ConversionCandidate> PredictCommonPhrases(
        std::wstring_view prefix, std::size_t maximum_candidates = 2) const;
    [[nodiscard]] std::vector<ConversionCandidate> PredictContinuation(
        std::wstring_view reading, std::size_t maximum_candidates = 24) const;
    [[nodiscard]] std::vector<ConversionCandidate> PredictNext(
        std::wstring_view committed_text, std::size_t maximum_candidates = 4) const;
    // Supplemental Wikidata pool; ordinary proper names are already in Predict.
    [[nodiscard]] std::vector<ConversionCandidate> PredictProperNames(
        std::wstring_view prefix, std::size_t maximum_candidates = 4) const;
    [[nodiscard]] std::vector<ConversionCandidate> Correct(
        std::wstring_view reading, std::size_t maximum_candidates = 4) const;
    [[nodiscard]] std::vector<ConversionCandidate> CorrectRomaji(
        std::wstring_view input, bool finalize = false, std::size_t maximum_candidates = 4) const;
    // One-edit prefix completion, kept separate from whole-word corrections.
    [[nodiscard]] std::vector<ConversionCandidate> PredictCorrected(
        std::wstring_view reading, std::wstring_view romaji = {}, bool finalize = false) const;
    // Adds bounded word suggestions, retaining all ordinary candidates ahead of corrections.
    // Punctuated input converts its prefix and final phrase separately.
    [[nodiscard]] std::vector<ConversionCandidate> Suggest(
        std::wstring_view reading, std::vector<ConversionCandidate> ordinary,
        std::wstring_view romaji = {}, bool finalize_romaji = false,
        std::wstring_view preceding_context = {}) const;
    // Append deduplicated, context-ranked corrections after the unchanged candidates.
    [[nodiscard]] std::vector<ConversionCandidate> MergeCorrections(
        std::wstring_view reading, std::vector<ConversionCandidate> ordinary,
        std::vector<ConversionCandidate> corrections,
        std::wstring_view preceding_context = {}) const;
    [[nodiscard]] std::vector<ReadingSegment> SegmentReading(
        std::wstring_view reading,
        std::wstring_view preceding_context = {}) const;
    void TokenizeContextTail(
        std::wstring_view context,
        std::wstring& previous_two,
        std::wstring& previous) const;

    void SetSettings(const UserSettings& settings) { settings_ = settings; }
    [[nodiscard]] const UserSettings& Settings() const noexcept { return settings_; }
    void SetUserDictionary(const UserDictionary* user_dictionary) noexcept {
        user_dictionary_ = user_dictionary;
        ClearCaches();
    }
    void ClearCaches() const;
private:
    UserSettings settings_;
    struct NeuralRerankerScores final {
        float linear = 0.0F;
        float neural = 0.0F;
    };

    struct NeuralCandidateView final {
        std::wstring_view surface;
        const std::array<std::int64_t, kRerankerFeatureCount>& features;
        std::wstring_view structure;
        bool has_invalid_inflection_split = false;
    };

    struct DictionaryCandidate final {
        std::wstring text;
        std::int32_t cost = 0;
        std::uint8_t flags = 0;
        std::uint8_t pos = 0;
        std::uint8_t morphology = 0;
        std::uint8_t forms = 0;
        std::uint8_t left_context = 0xff;
        std::uint8_t right_context = 0xff;
    };

    [[nodiscard]] std::vector<DictionaryCandidate> Lookup(
        std::wstring_view reading, bool use_cache = true) const;
    [[nodiscard]] std::vector<ConversionCandidate> PredictDictionary(
        std::wstring_view prefix, std::size_t maximum_candidates, bool proper_names_only) const;
    [[nodiscard]] std::vector<ConversionCandidate> RankCorrections(
        std::wstring_view reading,
        const std::unordered_map<std::wstring, std::int64_t>& spellings) const;
    [[nodiscard]] std::vector<ReadingSegment> SegmentReadingClause(
        std::wstring_view reading,
        std::wstring_view preceding_context = {}) const;
    [[nodiscard]] std::int64_t LanguageModelAdjustment(
        std::wstring_view previous_two,
        std::wstring_view previous,
        std::wstring_view current,
        std::wstring_view previous_three = {},
        std::wstring_view previous_four = {}) const;
    [[nodiscard]] std::optional<std::pair<std::int64_t, std::int64_t>> LookupLanguageModelEntry(
        std::string_view key, std::uint32_t first, std::uint32_t count, bool has_backoff) const noexcept;
    [[nodiscard]] std::int64_t ConnectionCost(
        std::uint8_t previous_right, std::uint8_t current_left) const noexcept;
    [[nodiscard]] std::int64_t RerankerScore(
        const std::array<std::int64_t, kRerankerFeatureCount>& features) const noexcept;
    [[nodiscard]] float LinearNeuralScore(
        const std::array<std::int64_t, kRerankerFeatureCount>& features) const noexcept;
    [[nodiscard]] NeuralRerankerScores NeuralScores(
        std::wstring_view reading,
        std::wstring_view preceding_context,
        std::wstring_view surface,
        const std::array<std::int64_t, kRerankerFeatureCount>& features,
        std::wstring_view structure,
        bool has_invalid_inflection_split = false) const;
    [[nodiscard]] std::vector<NeuralRerankerScores> ScoreNeuralGroup(
        std::wstring_view reading,
        std::wstring_view preceding_context,
        std::span<const NeuralCandidateView> candidates) const;
    void ApplyNeuralReranker(
        std::wstring_view reading,
        std::wstring_view preceding_context,
        std::vector<ConversionCandidate>& candidates) const;
    void AppendKatakanaOrthographicVariants(
        std::wstring_view reading,
        std::vector<ConversionCandidate>& candidates) const;
    [[nodiscard]] bool ShouldUseNeuralReranker(
        std::wstring_view reading,
        std::wstring_view preceding_context,
        std::span<const std::wstring> surfaces,
        std::span<const NeuralRerankerScores> scores,
        std::span<const std::wstring> structures) const;
    [[nodiscard]] bool PrecedingContextCompletesKanaWord(
        std::wstring_view preceding_context,
        std::wstring_view reading,
        std::wstring_view competing_surface = {}) const;
    [[nodiscard]] bool Validate() const;
    [[nodiscard]] bool ValidateLanguageModel() const;
    [[nodiscard]] bool ValidateReranker() const;

    const std::byte* data_ = nullptr;
    std::size_t size_ = 0;
    std::uint32_t group_count_ = 0;
    std::uint32_t dictionary_version_ = 0;
    std::size_t dictionary_header_size_ = 0;
    std::uint32_t connection_offset_ = 0;
    std::uint16_t connection_class_count_ = 0;
    std::uint8_t bos_context_class_ = 0xff;
    const std::byte* language_model_data_ = nullptr;
    std::size_t language_model_size_ = 0;
    std::uint32_t language_model_version_ = 0;
    std::uint32_t language_model_bow_scale_ = 100;
    std::uint32_t unigram_count_ = 0;
    std::uint32_t bigram_count_ = 0;
    std::uint32_t trigram_count_ = 0;
    std::uint32_t phrase_count_ = 0;
    const std::byte* reranker_data_ = nullptr;
    std::size_t reranker_size_ = 0;
    std::array<std::int16_t, kRerankerFeatureCount> reranker_weights_{};
    bool neural_reranker_ready_ = false;
    std::uint32_t neural_reranker_version_ = 0;
    std::uint32_t neural_numeric_count_ = 0;
    std::uint32_t neural_hash_dimension_ = 0;
    std::uint32_t neural_hidden_size_ = 0;
    float neural_first_scale_ = 0.0F;
    float neural_output_scale_ = 0.0F;
    float neural_base_scale_ = 0.0F;
    float neural_gate_minimum_gain_ = 0.0F;
    float neural_gate_maximum_penalty_ = 0.0F;
    std::uint32_t neural_gate_flags_ = 0;
    std::array<float, kNeuralNumericFeatureCount> neural_numerical_mean_{};
    std::array<float, kNeuralNumericFeatureCount> neural_numerical_std_{};
    std::array<float, kRerankerFeatureCount> neural_linear_weights_{};
    std::array<std::int8_t, kNeuralInputSize * kNeuralHiddenSize>
        neural_first_weights_{};
    std::array<float, kNeuralHiddenSize> neural_first_bias_{};
    std::array<std::int8_t, kNeuralHiddenSize> neural_output_weights_{};
    std::vector<float> neural_v7_numerical_mean_;
    std::vector<float> neural_v7_numerical_std_;
    std::vector<std::int8_t> neural_v7_first_weights_;
    std::vector<float> neural_v7_first_bias_;
    std::vector<std::int8_t> neural_v7_output_weights_;
    std::array<float, kNeuralGateFeatureCount> neural_gate_mean_{};
    std::array<float, kNeuralGateFeatureCount> neural_gate_std_{};
    std::array<float, kNeuralGateFeatureCount> neural_gate_weights_{};
    float neural_gate_bias_ = 0.0F;
    float neural_gate_threshold_ = 0.0F;
    const UserDictionary* user_dictionary_ = nullptr;
    TransformerReranker transformer_reranker_;
    float transformer_blend_override_ = -1.0F;
    struct TopicEmbeddingTable;
    std::shared_ptr<TopicEmbeddingTable> topic_embeddings_;
    float topic_weight_ = 600.0F;
    mutable std::mutex cache_mutex_;
    mutable std::unordered_map<std::wstring, std::vector<DictionaryCandidate>>
        lookup_cache_;
    // Search state of recent readings, so the next keystroke only searches the
    // positions after the shared prefix. Defined in KanaKanjiConverter.cpp.
    struct BeamCacheEntry;
    mutable std::vector<std::shared_ptr<BeamCacheEntry>> beam_cache_;
    // SegmentReadingClause results by context + U+001F + clause reading. The
    // clauses before the one being typed repeat on every suggestion pass.
    mutable std::unordered_map<std::wstring, std::vector<ReadingSegment>> clause_cache_;
    mutable std::unordered_map<std::wstring, std::int64_t> language_model_cache_;
    mutable std::unordered_map<std::wstring, std::vector<ConversionCandidate>>
        prediction_cache_;
    mutable std::unordered_map<std::wstring, std::vector<ConversionCandidate>>
        continuation_cache_;
    mutable std::unordered_map<std::wstring, std::vector<ConversionCandidate>>
        correction_cache_;
    mutable std::unordered_map<std::wstring, std::vector<ConversionCandidate>>
        romaji_correction_cache_;
    mutable std::unordered_map<std::wstring, std::vector<ConversionCandidate>>
        corrected_prediction_cache_;
};

}  // namespace commonime
