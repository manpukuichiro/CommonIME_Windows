#include "KanaKanjiConverter.h"
#include "KanjiCommonness.h"
#include "UserDictionary.h"
#include "RomajiComposer.h"

#include <Windows.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <cwctype>
#include <ctime>
#include <fstream>
#include <limits>
#include <iterator>
#include <optional>
#include <unordered_set>
#include <utility>

namespace commonime {
namespace {

constexpr std::array<char, 8> kMagic{'C', 'I', 'D', 'I', 'C', '0', '0', '1'};
constexpr std::uint32_t kLegacyFormatVersion = 5;
constexpr std::uint32_t kFormatVersion = 6;
constexpr std::size_t kLegacyHeaderSize = 16;
constexpr std::size_t kHeaderSize = 24;
constexpr std::array<char, 8> kLanguageModelMagic{'C', 'I', 'L', 'M', '0', '0', '0', '1'};
constexpr std::uint32_t kLanguageModelVersion = 2;
constexpr std::uint32_t kPhraseLanguageModelVersion = 3;
constexpr std::uint32_t kBackoffLanguageModelVersion = 4;
constexpr std::size_t kLanguageModelHeaderSize = 28;
constexpr std::uint32_t kMaximumLanguageModelPhrases = 16384;
constexpr std::size_t kMaximumLanguageModelPhraseKeySize = 512;
constexpr std::array<char, 8> kRerankerMagic{'C', 'I', 'R', 'A', 'N', 'K', '0', '1'};
constexpr std::uint32_t kRerankerVersion = 1;
constexpr std::size_t kRerankerHeaderSize = 16;
constexpr std::int64_t kRerankerWeightScale = 256;
constexpr std::array<char, 8> kLegacyNeuralRerankerMagic{
    'C', 'I', 'N', 'N', '0', '0', '0', '2'};
constexpr std::array<char, 8> kContextNeuralRerankerMagic{
    'C', 'I', 'N', 'N', '0', '0', '0', '3'};
constexpr std::array<char, 8> kNeuralRerankerMagic{
    'C', 'I', 'N', 'N', '0', '0', '0', '4'};
constexpr std::array<char, 8> kStructuralNeuralRerankerMagic{
    'C', 'I', 'N', 'N', '0', '0', '0', '5'};
constexpr std::array<char, 8> kSpaceOptimizedNeuralRerankerMagic{
    'C', 'I', 'N', 'N', '0', '0', '0', '6'};
constexpr std::array<char, 8> kMultiDomainNeuralRerankerMagic{
    'C', 'I', 'N', 'N', '0', '0', '0', '7'};
constexpr std::uint32_t kLegacyNeuralRerankerVersion = 2;
constexpr std::uint32_t kContextNeuralRerankerVersion = 3;
constexpr std::uint32_t kNeuralRerankerVersion = 4;
constexpr std::uint32_t kStructuralNeuralRerankerVersion = 5;
constexpr std::uint32_t kSpaceOptimizedNeuralRerankerVersion = 6;
constexpr std::uint32_t kMultiDomainNeuralRerankerVersion = 7;
constexpr std::uint32_t kNeuralGateProtectLinearKana = 1U;
constexpr std::uint32_t kNeuralGateLearnedCandidateGroup = 2U;
constexpr std::uint32_t kNeuralGateProtectWinnerAndRerankTail = 4U;
constexpr std::uint32_t kNeuralKnownGateFlags =
    kNeuralGateProtectLinearKana | kNeuralGateLearnedCandidateGroup |
    kNeuralGateProtectWinnerAndRerankTail;
constexpr std::size_t kNeuralRerankerHeaderSize = 48;
constexpr std::size_t kNeuralMeanOffset = kNeuralRerankerHeaderSize;
constexpr std::size_t kNeuralStdOffset =
    kNeuralMeanOffset + kNeuralNumericFeatureCount * sizeof(float);
constexpr std::size_t kNeuralLinearOffset =
    kNeuralStdOffset + kNeuralNumericFeatureCount * sizeof(float);
constexpr std::size_t kNeuralFirstWeightOffset =
    kNeuralLinearOffset + kRerankerFeatureCount * sizeof(float);
constexpr std::size_t kNeuralFirstBiasOffset =
    kNeuralFirstWeightOffset + kNeuralInputSize * kNeuralHiddenSize;
constexpr std::size_t kNeuralOutputWeightOffset =
    kNeuralFirstBiasOffset + kNeuralHiddenSize * sizeof(float);
constexpr std::size_t kContextNeuralRerankerSize =
    kNeuralOutputWeightOffset + kNeuralHiddenSize;
constexpr std::size_t kNeuralGateMeanOffset = kContextNeuralRerankerSize;
constexpr std::size_t kNeuralGateStdOffset =
    kNeuralGateMeanOffset + kNeuralGateFeatureCount * sizeof(float);
constexpr std::size_t kNeuralGateWeightOffset =
    kNeuralGateStdOffset + kNeuralGateFeatureCount * sizeof(float);
constexpr std::size_t kNeuralGateBiasOffset =
    kNeuralGateWeightOffset + kNeuralGateFeatureCount * sizeof(float);
constexpr std::size_t kNeuralGateThresholdOffset =
    kNeuralGateBiasOffset + sizeof(float);
constexpr std::size_t kNeuralRerankerSize =
    kNeuralGateThresholdOffset + sizeof(float);
constexpr std::size_t kMaximumNeuralContextLength = 16;
constexpr double kNeuralScoreScale = 1'000'000.0;
constexpr std::int64_t kUnknownUnigramAdjustment = 2500;
constexpr std::size_t kMaximumSegmentLength = 24;
constexpr std::size_t kMaximumCandidates = 24;
constexpr std::size_t kMaximumAuditCandidates = 48;
constexpr std::size_t kMaximumAdditionalSingleKanjiCandidates = 128;
constexpr std::size_t kMaximumNumericOrthographicVariants = 2;
constexpr std::size_t kMaximumKatakanaOrthographicVariants = 6;
constexpr std::size_t kMaximumKatakanaSpanLength = 12;
constexpr std::size_t kMaximumKatakanaBoundaryLookahead = 4;
constexpr std::size_t kDiversityReserveSlots = 4;
constexpr std::uint64_t kDiversityHashSeed = 1469598103934665603ULL;
constexpr std::uint64_t kDiversityHashPrime = 1099511628211ULL;
constexpr std::size_t kBeamWidth = 48;
constexpr std::size_t kMaximumAuditBeamWidth = 64;
constexpr std::size_t kMediumBeamWidth = 32;
constexpr std::size_t kLongBeamWidth = 24;
constexpr std::size_t kCandidatesPerSegment = 16;
constexpr std::size_t kMaximumSingleKanaCandidatesPerSegment = 32;
constexpr std::size_t kLexicalExpansionReservePaths = 4;
constexpr std::size_t kExactCandidatesForReranking = 24;
constexpr std::size_t kMediumCandidatesPerSegment = 16;
constexpr std::size_t kLongCandidatesPerSegment = 12;
constexpr std::size_t kMaximumLookupCacheEntries = 4096;
constexpr std::size_t kMaximumLanguageModelCacheEntries = 8192;
constexpr std::size_t kMaximumClauseCacheEntries = 256;
constexpr std::size_t kMaximumPredictionCacheEntries = 256;
constexpr std::size_t kMaximumPredictionGroups = 2048;
constexpr std::size_t kMaximumCorrectionCandidates = 4;
constexpr std::size_t kMaximumCorrectedPredictionGroups = 512;
constexpr std::size_t kMaximumCorrectedGroupsPerPrefix = 32;
constexpr std::int64_t kProductiveSuffixComparisonSlack = 6000;
constexpr std::int64_t kAdditionalSegmentPenalty = 4000;
constexpr std::int64_t kShortExactMatchBonus = 1000;
constexpr std::int64_t kInvalidInflectionSplitPenalty = 9000;
constexpr std::int64_t kSahenConjugationBonus = 6000;
constexpr std::uint8_t kPrefixFlag = 0x01;
constexpr std::uint8_t kSuffixFlag = 0x02;
constexpr std::uint8_t kGrammaticalKanaFlag = 0x04;
constexpr std::uint8_t kWikidataFlag = 0x10;
constexpr std::int64_t kGrammaticalKanaBonus = 4500;
constexpr std::int64_t kConnectionCostScalePercent = 35;
constexpr std::uint8_t kNoContext = 0xff;
constexpr std::size_t kFeatureWordCost = 0;
constexpr std::size_t kFeatureConnectionCost = 1;
constexpr std::size_t kFeatureGrammarCost = 2;
constexpr std::size_t kFeatureLanguageModel = 3;
constexpr std::size_t kFeatureSemanticCost = 4;
constexpr std::size_t kFeatureStructureCost = 5;
constexpr std::uint8_t kPosOther = 0;
constexpr std::uint8_t kPosNoun = 1;
constexpr std::uint8_t kPosProperNoun = 2;
constexpr std::uint8_t kPosVerb = 3;
constexpr std::uint8_t kPosAdjective = 4;
constexpr std::uint8_t kPosAdverb = 5;
constexpr std::uint8_t kPosParticle = 6;
constexpr std::uint8_t kPosAuxiliary = 7;
constexpr std::uint8_t kPosPrefix = 8;
constexpr std::uint8_t kPosSuffix = 9;
constexpr std::uint8_t kPosInterjection = 10;
constexpr std::uint8_t kPosSymbol = 11;
constexpr std::uint8_t kMaximumPos = kPosSymbol;
constexpr std::uint8_t kParticleHintNone = 0;
constexpr std::uint8_t kParticleHintObject = 1;
constexpr std::uint8_t kParticleHintVerbLeaning = 2;
constexpr std::uint8_t kDetailMask = 0x1f;
constexpr std::uint8_t kDetailNounGeneral = 1;
constexpr std::uint8_t kDetailNounVerbal = 2;
constexpr std::uint8_t kDetailNounAdjectival = 3;
constexpr std::uint8_t kDetailNounProper = 4;
constexpr std::uint8_t kDetailPronoun = 5;
constexpr std::uint8_t kDetailNumeral = 6;
constexpr std::uint8_t kDetailVerbGeneral = 7;
constexpr std::uint8_t kDetailVerbDependent = 8;
constexpr std::uint8_t kDetailAdjectiveGeneral = 9;
constexpr std::uint8_t kDetailAdjectiveDependent = 10;
constexpr std::uint8_t kDetailAdjectivalNoun = 11;
constexpr std::uint8_t kDetailAdverb = 12;
constexpr std::uint8_t kDetailAdnominal = 13;
constexpr std::uint8_t kDetailParticleCase = 15;
constexpr std::uint8_t kDetailParticleBinding = 16;
constexpr std::uint8_t kDetailParticleConjunctive = 17;
constexpr std::uint8_t kDetailParticleAdverbial = 18;
constexpr std::uint8_t kDetailParticleFinal = 19;
constexpr std::uint8_t kDetailAuxiliary = 21;
constexpr std::uint8_t kDetailSuffixNoun = 23;
constexpr std::uint8_t kDetailSuffixVerb = 24;
constexpr std::uint8_t kDetailSuffixAdjective = 25;
constexpr std::uint8_t kFormIrrealis = 0x01;
constexpr std::uint8_t kFormContinuative = 0x02;
constexpr std::uint8_t kFormTerminal = 0x04;
constexpr std::uint8_t kFormAttributive = 0x08;
constexpr std::uint8_t kFormVolitional = 0x40;
constexpr std::uint8_t kFormConnectiveTe = 0x80;

template <typename T>
[[nodiscard]] bool ReadValue(
    const std::byte* data, std::size_t size, std::size_t offset, T& value) noexcept {
    if (offset > size || sizeof(T) > size - offset) {
        return false;
    }
    std::memcpy(&value, data + offset, sizeof(T));
    return true;
}

[[nodiscard]] std::string ToUtf8(std::wstring_view text) {
    if (text.empty()) {
        return {};
    }
    const int source_size = static_cast<int>(text.size());
    const int required = WideCharToMultiByte(
        CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), source_size, nullptr, 0, nullptr, nullptr);
    if (required <= 0) {
        return {};
    }
    std::string output(static_cast<std::size_t>(required), '\0');
    if (WideCharToMultiByte(
            CP_UTF8,
            WC_ERR_INVALID_CHARS,
            text.data(),
            source_size,
            output.data(),
            required,
            nullptr,
            nullptr) != required) {
        return {};
    }
    return output;
}

[[nodiscard]] std::wstring FromUtf8(const char* data, std::size_t size) {
    if (size == 0) {
        return {};
    }
    const int source_size = static_cast<int>(size);
    const int required = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, data, source_size, nullptr, 0);
    if (required <= 0) {
        return {};
    }
    std::wstring output(static_cast<std::size_t>(required), L'\0');
    if (MultiByteToWideChar(
            CP_UTF8, MB_ERR_INVALID_CHARS, data, source_size, output.data(), required) != required) {
        return {};
    }
    return output;
}

[[nodiscard]] std::uint32_t Crc32(std::string_view text) noexcept {
    std::uint32_t crc = 0xffffffffU;
    for (const unsigned char value : text) {
        crc ^= value;
        for (int bit = 0; bit < 8; ++bit) {
            const std::uint32_t mask = 0U - (crc & 1U);
            crc = (crc >> 1U) ^ (0xedb88320U & mask);
        }
    }
    return crc ^ 0xffffffffU;
}

[[nodiscard]] std::vector<std::string> Utf8Characters(std::wstring_view text) {
    const std::string encoded = ToUtf8(text);
    std::vector<std::string> characters;
    characters.reserve(text.size() + 2);
    characters.emplace_back("^");
    for (std::size_t position = 0; position < encoded.size();) {
        const unsigned char lead = static_cast<unsigned char>(encoded[position]);
        std::size_t width = 1;
        if ((lead & 0xf8U) == 0xf0U) {
            width = 4;
        } else if ((lead & 0xf0U) == 0xe0U) {
            width = 3;
        } else if ((lead & 0xe0U) == 0xc0U) {
            width = 2;
        }
        width = (std::min)(width, encoded.size() - position);
        characters.emplace_back(encoded.substr(position, width));
        position += width;
    }
    characters.emplace_back("$");
    return characters;
}

void AddHashedNgrams(
    std::array<float, kNeuralHashDimension>& values,
    char name_space,
    std::wstring_view text) {
    const std::vector<std::string> characters = Utf8Characters(text);
    std::size_t token_count = 0;
    for (std::size_t width = 1; width <= 3; ++width) {
        if (characters.size() < width) continue;
        for (std::size_t start = 0; start + width <= characters.size(); ++start) {
            std::string token;
            token.reserve(16);
            token.push_back(name_space);
            token.push_back(static_cast<char>('0' + width));
            token.push_back(':');
            for (std::size_t index = start; index < start + width; ++index) {
                token.append(characters[index]);
            }
            const std::uint32_t value = Crc32(token);
            const std::uint32_t sign = Crc32("sign:" + token);
            values[value % values.size()] += (sign & 1U) != 0 ? 1.0F : -1.0F;
            ++token_count;
        }
    }
    if (token_count != 0) {
        const float divisor = std::sqrt(static_cast<float>(token_count));
        for (float& value : values) value /= divisor;
    }
}

void AddHashedNgramsIndependent(
    std::span<float> values,
    char name_space,
    std::wstring_view text) {
    if (values.empty()) return;
    const std::vector<std::string> characters = Utf8Characters(text);
    const std::size_t n = characters.size();
    const std::size_t token_count =
        (n >= 1 ? n : 0) + (n >= 2 ? n - 1 : 0) + (n >= 3 ? n - 2 : 0);
    if (token_count == 0) return;
    const float scale = 1.0F / std::sqrt(static_cast<float>(token_count));
    for (std::size_t width = 1; width <= 3; ++width) {
        if (n < width) continue;
        for (std::size_t start = 0; start + width <= n; ++start) {
            std::string token;
            token.reserve(16);
            token.push_back(name_space);
            token.push_back(static_cast<char>('0' + width));
            token.push_back(':');
            for (std::size_t index = start; index < start + width; ++index) {
                token.append(characters[index]);
            }
            const std::uint32_t value = Crc32(token);
            const std::uint32_t sign = Crc32("sign:" + token);
            values[value % values.size()] += (sign & 1U) != 0 ? scale : -scale;
        }
    }
}

void AddCrossBoundaryHashes(
    std::span<float> values,
    const std::vector<std::string>& context_chars,
    std::wstring_view surface) {
    if (values.empty() || context_chars.size() <= 2 || surface.empty()) return;
    const std::vector<std::string> surface_chars = Utf8Characters(surface);
    if (surface_chars.size() <= 2) return;
    const std::size_t context_len = context_chars.size() - 2;
    const std::size_t surface_len = surface_chars.size() - 2;
    const std::size_t max_context = (std::min)(context_len, std::size_t{2});
    const std::size_t max_surface = (std::min)(surface_len, std::size_t{2});
    const float scale = 1.0F / std::sqrt(static_cast<float>(max_context * max_surface));
    for (std::size_t cl = 1; cl <= max_context; ++cl) {
        for (std::size_t sl = 1; sl <= max_surface; ++sl) {
            std::string token("x:");
            token.reserve(24);
            for (std::size_t ci = 1 + context_len - cl; ci <= context_len; ++ci) {
                token.append(context_chars[ci]);
            }
            token.push_back('|');
            for (std::size_t si = 1; si <= sl; ++si) {
                token.append(surface_chars[si]);
            }
            const std::uint32_t value = Crc32(token);
            const std::uint32_t sign = Crc32("sign:" + token);
            values[value % values.size()] += (sign & 1U) != 0 ? scale : -scale;
        }
    }
}

template <typename Callback>
void ForEachCodePoint(std::wstring_view text, Callback callback) {
    for (std::size_t index = 0; index < text.size(); ++index) {
        std::uint32_t code_point = static_cast<std::uint32_t>(text[index]);
        if (code_point >= 0xd800U && code_point <= 0xdbffU && index + 1 < text.size()) {
            const std::uint32_t low = static_cast<std::uint32_t>(text[index + 1]);
            if (low >= 0xdc00U && low <= 0xdfffU) {
                code_point = 0x10000U + ((code_point - 0xd800U) << 10U) + (low - 0xdc00U);
                ++index;
            }
        }
        callback(code_point);
    }
}

[[nodiscard]] std::size_t UnicodeLength(std::wstring_view text) noexcept {
    std::size_t length = 0;
    ForEachCodePoint(text, [&length](std::uint32_t) { ++length; });
    return length;
}

[[nodiscard]] float KanjiRatio(std::wstring_view text) noexcept {
    std::size_t length = 0;
    std::size_t kanji = 0;
    ForEachCodePoint(text, [&length, &kanji](std::uint32_t code_point) {
        ++length;
        if ((code_point >= 0x3400U && code_point <= 0x4dbfU) ||
            (code_point >= 0x4e00U && code_point <= 0x9fffU) ||
            (code_point >= 0xf900U && code_point <= 0xfaffU)) {
            ++kanji;
        }
    });
    return length == 0 ? 0.0F : static_cast<float>(kanji) / static_cast<float>(length);
}

[[nodiscard]] std::size_t MaximumKatakanaRun(std::wstring_view text) noexcept {
    std::size_t current = 0;
    std::size_t maximum = 0;
    ForEachCodePoint(text, [&current, &maximum](std::uint32_t code_point) {
        if ((code_point >= 0x30a1U && code_point <= 0x30faU) || code_point == 0x30fcU) {
            ++current;
            maximum = (std::max)(maximum, current);
        } else {
            current = 0;
        }
    });
    return maximum;
}

[[nodiscard]] float KatakanaRatio(std::wstring_view text) noexcept {
    std::size_t length = 0;
    std::size_t katakana = 0;
    ForEachCodePoint(text, [&length, &katakana](std::uint32_t code_point) {
        ++length;
        if ((code_point >= 0x30a1U && code_point <= 0x30faU) || code_point == 0x30fcU) {
            ++katakana;
        }
    });
    return length == 0 ? 0.0F : static_cast<float>(katakana) / static_cast<float>(length);
}

[[nodiscard]] float HiraganaRatio(std::wstring_view text) noexcept {
    std::size_t length = 0;
    std::size_t hiragana = 0;
    ForEachCodePoint(text, [&length, &hiragana](std::uint32_t code_point) {
        ++length;
        if (code_point >= 0x3041U && code_point <= 0x3096U) {
            ++hiragana;
        }
    });
    return length == 0 ? 0.0F : static_cast<float>(hiragana) / static_cast<float>(length);
}

[[nodiscard]] std::int64_t ScaleNeuralScore(float value) noexcept {
    const double score = static_cast<double>(value) * kNeuralScoreScale;
    if (score >= static_cast<double>((std::numeric_limits<std::int64_t>::max)())) {
        return (std::numeric_limits<std::int64_t>::max)();
    }
    if (score <= static_cast<double>((std::numeric_limits<std::int64_t>::min)())) {
        return (std::numeric_limits<std::int64_t>::min)();
    }
    return static_cast<std::int64_t>(std::llround(score));
}

struct Path final {
    std::wstring text;
    std::int64_t score = 0;
    std::int64_t raw_score = 0;
    std::size_t segment_count = 0;
    bool last_segment_was_grammatical = false;
    std::uint8_t last_pos = kPosOther;
    std::uint8_t last_particle_hint = kParticleHintNone;
    std::uint8_t last_morphology = 0;
    std::uint8_t last_forms = 0;
    std::uint8_t conjunctive_source_forms = 0;
    std::uint8_t last_right_context = kNoContext;
    std::wstring last_noun;
    std::wstring object;
    bool honorific_stem = false;
    std::wstring previous_two_token;
    std::wstring previous_token;
    std::wstring previous_three_token;
    std::wstring previous_four_token;
    std::array<std::int64_t, kRerankerFeatureCount> features{};
    std::uint64_t diversity_signature = kDiversityHashSeed;
    std::uint64_t lexical_diversity_signature = kDiversityHashSeed;
    bool uses_lexical_expansion = false;
    bool productive_sei_suffix = false;
    bool has_invalid_inflection_split = false;
    std::wstring neural_structure_steps;
};

struct ContextSeed final {
    std::wstring previous_two;
    std::wstring previous;
    std::wstring object;
    bool ends_with_particle = false;

    [[nodiscard]] bool Empty() const noexcept {
        return previous_two.empty() && previous.empty() && object.empty();
    }
};

[[nodiscard]] std::wstring_view RelevantContextSuffix(std::wstring_view text) noexcept {
    const std::size_t boundary = text.find_last_of(L"。！？!?；;\n\r\u2028\u2029");
    if (boundary != std::wstring_view::npos) {
        text.remove_prefix(boundary + 1);
    }
    while (!text.empty() && std::iswspace(text.back()) != 0) {
        text.remove_suffix(1);
    }
    while (!text.empty() && std::iswspace(text.front()) != 0) {
        text.remove_prefix(1);
    }
    return text;
}

[[nodiscard]] std::wstring_view NeuralContextSuffix(std::wstring_view text) noexcept {
    text = RelevantContextSuffix(text);
    if (text.size() > kMaximumNeuralContextLength) {
        text.remove_prefix(text.size() - kMaximumNeuralContextLength);
    }
    return text;
}

enum class ContextScript : std::uint8_t {
    Other,
    Han,
    Hiragana,
    Katakana,
    LatinOrNumber,
};

[[nodiscard]] ContextScript ContextScriptOf(wchar_t character) noexcept {
    if ((character >= L'\u3400' && character <= L'\u4dbf') ||
        (character >= L'\u4e00' && character <= L'\u9fff') ||
        (character >= L'\uf900' && character <= L'\ufaff')) {
        return ContextScript::Han;
    }
    if (character >= L'\u3040' && character <= L'\u309f') {
        return ContextScript::Hiragana;
    }
    if ((character >= L'\u30a0' && character <= L'\u30ff') || character == L'ー' ||
        (character >= L'\uff66' && character <= L'\uff9f')) {
        return ContextScript::Katakana;
    }
    if ((character >= L'A' && character <= L'Z') ||
        (character >= L'a' && character <= L'z') ||
        (character >= L'0' && character <= L'9') ||
        (character >= L'\uff10' && character <= L'\uff19') ||
        (character >= L'\uff21' && character <= L'\uff3a') ||
        (character >= L'\uff41' && character <= L'\uff5a')) {
        return ContextScript::LatinOrNumber;
    }
    return ContextScript::Other;
}

[[nodiscard]] std::wstring LastContextToken(std::wstring_view text) {
    while (!text.empty() &&
           (std::iswspace(text.back()) != 0 ||
            ContextScriptOf(text.back()) == ContextScript::Other)) {
        text.remove_suffix(1);
    }
    if (text.empty()) {
        return {};
    }
    const ContextScript script = ContextScriptOf(text.back());
    if (script == ContextScript::Other) {
        return {};
    }
    std::size_t start = text.size() - 1;
    while (start > 0 && ContextScriptOf(text[start - 1]) == script) {
        --start;
    }
    return std::wstring(text.substr(start));
}

[[nodiscard]] bool IsSeedParticle(std::wstring_view token) noexcept {
    constexpr std::array<std::wstring_view, 15> particles{
        L"から", L"まで", L"より", L"って", L"を", L"に", L"へ", L"が",
        L"は", L"で", L"と", L"の", L"も", L"や", L"か"};
    return std::ranges::find(particles, token) != particles.end();
}

[[nodiscard]] ContextSeed BuildContextSeed(
    std::wstring_view preceding_context,
    const KanaKanjiConverter* converter = nullptr) {
    ContextSeed seed;
    const std::wstring_view context = RelevantContextSuffix(preceding_context);
    if (context.empty()) {
        return seed;
    }
    if (converter != nullptr && converter->HasLanguageModel()) {
        // Clause boundaries (、， etc.) never span an n-gram in the LM.
        if (context.back() == L'、' || context.back() == L'，' || context.back() == L',') {
            return seed;
        }
        converter->TokenizeContextTail(context, seed.previous_two, seed.previous);
        if (!seed.previous.empty()) {
            seed.ends_with_particle = IsSeedParticle(seed.previous);
            if (seed.previous == L"を") {
                seed.object = seed.previous_two;
            }
            return seed;
        }
    }
    constexpr std::array<std::wstring_view, 15> particles{
        L"から", L"まで", L"より", L"って", L"を", L"に", L"へ", L"が",
        L"は", L"で", L"と", L"の", L"も", L"や", L"か"};
    for (const std::wstring_view particle : particles) {
        if (context.size() <= particle.size() || !context.ends_with(particle)) {
            continue;
        }
        seed.previous = particle;
        seed.ends_with_particle = true;
        seed.previous_two = LastContextToken(
            context.substr(0, context.size() - particle.size()));
        if (particle == L"を") {
            seed.object = seed.previous_two;
        }
        return seed;
    }
    seed.previous = LastContextToken(context);
    return seed;
}

[[nodiscard]] std::uint64_t AppendDiversityToken(
    std::uint64_t signature,
    std::size_t reading_length,
    std::uint8_t pos,
    std::uint8_t morphology,
    std::uint8_t forms) noexcept {
    const std::array<std::uint64_t, 4> values{
        reading_length,
        pos,
        static_cast<std::uint8_t>(morphology & kDetailMask),
        forms,
    };
    for (const std::uint64_t value : values) {
        signature ^= value + 1;
        signature *= kDiversityHashPrime;
    }
    return signature;
}

[[nodiscard]] std::uint64_t AppendLexicalDiversityToken(
    std::uint64_t signature,
    std::size_t reading_length,
    std::uint8_t pos,
    std::wstring_view surface) noexcept {
    if (reading_length != 1 ||
        (pos != kPosNoun && pos != kPosProperNoun && pos != kPosSuffix)) {
        return signature;
    }
    signature ^= static_cast<std::uint64_t>(pos) + 1;
    signature *= kDiversityHashPrime;
    for (const wchar_t character : surface) {
        signature ^= static_cast<std::uint64_t>(character) + 1;
        signature *= kDiversityHashPrime;
    }
    return signature;
}

[[nodiscard]] bool IsContentPos(std::uint8_t pos) noexcept {
    return pos == kPosNoun || pos == kPosProperNoun || pos == kPosVerb ||
           pos == kPosAdjective || pos == kPosAdverb || pos == kPosInterjection;
}

[[nodiscard]] bool IsGrammaticalPos(std::uint8_t pos) noexcept {
    return pos == kPosParticle || pos == kPosAuxiliary;
}

constexpr std::size_t kNeuralStructureFieldsPerToken = 6;

[[nodiscard]] std::uint8_t SurfaceScriptMask(std::wstring_view text) noexcept {
    std::uint8_t mask = 0;
    ForEachCodePoint(text, [&mask](std::uint32_t code_point) {
        if ((code_point >= 0x3400U && code_point <= 0x4dbfU) ||
            (code_point >= 0x4e00U && code_point <= 0x9fffU) ||
            (code_point >= 0xf900U && code_point <= 0xfaffU)) {
            mask |= 0x01;
        } else if (code_point >= 0x3040U && code_point <= 0x309fU) {
            mask |= 0x02;
        } else if ((code_point >= 0x30a0U && code_point <= 0x30ffU) ||
                   code_point == 0x30fcU ||
                   (code_point >= 0xff66U && code_point <= 0xff9fU)) {
            mask |= 0x04;
        } else if ((code_point >= L'0' && code_point <= L'9') ||
                   (code_point >= 0xff10U && code_point <= 0xff19U)) {
            mask |= 0x10;
        } else if ((code_point >= L'A' && code_point <= L'Z') ||
                   (code_point >= L'a' && code_point <= L'z') ||
                   (code_point >= 0xff21U && code_point <= 0xff3aU) ||
                   (code_point >= 0xff41U && code_point <= 0xff5aU)) {
            mask |= 0x08;
        } else {
            mask |= 0x20;
        }
    });
    return mask;
}

void AppendNeuralStructureStep(
    std::wstring& steps,
    std::size_t reading_length,
    std::uint8_t flags,
    std::uint8_t pos,
    std::uint8_t morphology,
    std::uint8_t forms,
    std::wstring_view surface) {
    steps.reserve(steps.size() + kNeuralStructureFieldsPerToken);
    steps.push_back(static_cast<wchar_t>(0xe100U + (std::min)(reading_length, std::size_t{31})));
    steps.push_back(static_cast<wchar_t>(0xe140U + (std::min)(pos, std::uint8_t{31})));
    steps.push_back(static_cast<wchar_t>(0xe180U + (morphology & kDetailMask)));
    steps.push_back(static_cast<wchar_t>(0xe1c0U + forms));
    steps.push_back(static_cast<wchar_t>(
        0xe2c0U + (flags & (kPrefixFlag | kSuffixFlag | kGrammaticalKanaFlag))));
    steps.push_back(static_cast<wchar_t>(0xe300U + SurfaceScriptMask(surface)));
}

[[nodiscard]] std::wstring BuildNeuralStructure(std::wstring_view steps) {
    if (steps.empty() || steps.size() % kNeuralStructureFieldsPerToken != 0) {
        return {};
    }
    const std::size_t token_count = steps.size() / kNeuralStructureFieldsPerToken;
    std::size_t one_character_count = 0;
    std::size_t grammatical_count = 0;
    std::size_t short_run = 0;
    std::size_t maximum_short_run = 0;
    for (std::size_t token = 0; token < token_count; ++token) {
        const std::size_t offset = token * kNeuralStructureFieldsPerToken;
        if (steps[offset] == static_cast<wchar_t>(0xe101U)) {
            ++one_character_count;
            maximum_short_run = (std::max)(maximum_short_run, ++short_run);
        } else {
            short_run = 0;
        }
        const std::uint8_t pos = static_cast<std::uint8_t>(steps[offset + 1] - 0xe140U);
        const std::uint8_t flags = static_cast<std::uint8_t>(steps[offset + 4] - 0xe2c0U);
        if (IsGrammaticalPos(pos) || (flags & kGrammaticalKanaFlag) != 0) {
            ++grammatical_count;
        }
    }

    std::wstring structure;
    structure.reserve(4 + kNeuralStructureFieldsPerToken * (token_count + 1));
    structure.push_back(static_cast<wchar_t>(0xe000U + (std::min)(token_count, std::size_t{32})));
    structure.push_back(static_cast<wchar_t>(
        0xe040U + (std::min)(one_character_count, std::size_t{32})));
    structure.push_back(static_cast<wchar_t>(
        0xe080U + (std::min)(maximum_short_run, std::size_t{32})));
    structure.push_back(static_cast<wchar_t>(
        0xe0c0U + (std::min)(grammatical_count, std::size_t{32})));
    for (std::size_t field = 0; field < kNeuralStructureFieldsPerToken; ++field) {
        structure.push_back(static_cast<wchar_t>(0xef00U + field));
        for (std::size_t token = 0; token < token_count; ++token) {
            structure.push_back(steps[token * kNeuralStructureFieldsPerToken + field]);
        }
    }
    return structure;
}

[[nodiscard]] bool IsClauseBoundary(wchar_t character) noexcept {
    switch (character) {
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

// Symbols the dictionary cannot analyze inside a clause. Unlike clause
// punctuation they become their own segment, so brackets keep their
// QuoteCandidates and never hide the neighboring words.
// True for a long surface whose reading cannot spell it: every kanji and
// every full-size kana needs at least one kana of reading. Catches partial
// external readings (鹿児島市立吉野小学校 read よしの) and readings embedded in
// UniDic surfaces (貰（もら）う). All-kanji common nouns keep two characters of
// slack for genuine jukujikun (従兄弟姉妹 いとこ, 市街電車 とらむ).
[[nodiscard]] bool IsReadingTooShort(
    std::wstring_view reading, std::wstring_view surface, std::uint8_t pos) noexcept {
    constexpr std::wstring_view small = L"ぁぃぅぇぉっゃゅょゎゕゖァィゥェォッャュョヮヵヶー";
    std::size_t spelled = 0;
    bool all_kanji = true;
    for (const wchar_t character : surface) {
        if (character >= 0xDC00 && character <= 0xDFFF) continue;  // second half of a pair
        const bool kanji = (character >= 0x4E00 && character <= 0x9FFF) ||
                           (character >= 0x3400 && character <= 0x4DBF) ||
                           (character >= 0xD800 && character <= 0xDBFF) ||
                           character == L'々' || character == L'〆';
        const bool kana = ((character >= L'ぁ' && character <= L'ゖ') ||
                           (character >= L'ァ' && character <= L'ヺ')) &&
                          small.find(character) == std::wstring_view::npos;
        spelled += kanji || kana;
        all_kanji = all_kanji && kanji;
    }
    // Only long names: short rare readings (啄木鳥 てら, 百舌鳥 もず) are genuine.
    if (spelled < 4) return false;
    const std::size_t slack = all_kanji && pos != kPosProperNoun ? 2 : 0;
    return spelled > reading.size() + slack;
}

[[nodiscard]] bool IsSymbolBoundary(wchar_t character) noexcept {
    constexpr std::wstring_view symbols = L"「」『』（）()[]［］【】〈〉《》〔〕：:・…‥";
    return symbols.find(character) != std::wstring_view::npos;
}

// True when the reading continues committed text in the same clause, e.g.
// after 「…」 or a word left of the caret. A particle may then start the
// reading, so the clause-initial particle penalty does not apply.
[[nodiscard]] bool ContinuesContext(std::wstring_view preceding_context) noexcept {
    const std::wstring_view context = RelevantContextSuffix(preceding_context);
    if (context.empty() || IsClauseBoundary(context.back())) return false;
    // After ・ or an opening bracket a new word starts; a closing bracket ends
    // a phrase that a particle can follow.
    constexpr std::wstring_view closing = L"」』）)]］】〉》〕";
    return !IsSymbolBoundary(context.back()) || closing.find(context.back()) != std::wstring_view::npos;
}

// Part of speech the continued text ends with: a particle the seed recognized,
// otherwise a nominal phrase such as a quotation or a word.
[[nodiscard]] std::uint8_t ContinuationPos(
    bool continues_context, const ContextSeed& seed) noexcept {
    if (!continues_context) return kPosOther;
    return seed.ends_with_particle ? kPosParticle : kPosNoun;
}

[[nodiscard]] bool IsSingleKanji(std::wstring_view text) noexcept {
    if (text.size() != 1) {
        return false;
    }
    const wchar_t character = text.front();
    return (character >= L'\u3400' && character <= L'\u4dbf') ||
           (character >= L'\u4e00' && character <= L'\u9fff') ||
           (character >= L'\uf900' && character <= L'\ufaff');
}

// Single-kanji candidates keep the slots they hold, but within those slots
// 常用漢字 come first, then JIS level 1 and 2 kanji, each in model order.
// The top candidate stays: only the alternatives a user scrolls to move.
void OrderSingleKanjiByCommonness(std::vector<ConversionCandidate>& candidates) {
    std::vector<std::size_t> slots;
    for (std::size_t index = 1; index < candidates.size(); ++index) {
        if (IsSingleKanji(candidates[index].text)) slots.push_back(index);
    }
    std::vector<ConversionCandidate> singles;
    singles.reserve(slots.size());
    for (const std::size_t slot : slots) singles.push_back(std::move(candidates[slot]));
    std::ranges::stable_sort(singles, {}, [](const ConversionCandidate& candidate) {
        return KanjiCommonnessTier(candidate.text.front());
    });
    for (std::size_t index = 0; index < slots.size(); ++index) {
        candidates[slots[index]] = std::move(singles[index]);
    }
}

[[nodiscard]] bool IsKanaSurface(std::wstring_view text) noexcept {
    return !text.empty() && std::ranges::all_of(text, [](wchar_t character) {
        return (character >= L'ぁ' && character <= L'ゖ') ||
               (character >= L'ァ' && character <= L'ヺ') || character == L'ー';
    });
}

[[nodiscard]] int JapaneseDigit(wchar_t character) noexcept {
    switch (character) {
    case L'〇':
    case L'零': return 0;
    case L'一': return 1;
    case L'二': return 2;
    case L'三': return 3;
    case L'四': return 4;
    case L'五': return 5;
    case L'六': return 6;
    case L'七': return 7;
    case L'八': return 8;
    case L'九': return 9;
    default: return -1;
    }
}

[[nodiscard]] std::uint64_t SmallJapaneseUnit(wchar_t character) noexcept {
    switch (character) {
    case L'十': return 10;
    case L'百': return 100;
    case L'千': return 1000;
    default: return 0;
    }
}

[[nodiscard]] std::uint64_t LargeJapaneseUnit(wchar_t character) noexcept {
    switch (character) {
    case L'万': return 10'000ULL;
    case L'億': return 100'000'000ULL;
    case L'兆': return 1'000'000'000'000ULL;
    default: return 0;
    }
}

[[nodiscard]] bool IsJapaneseNumeral(wchar_t character) noexcept {
    return JapaneseDigit(character) >= 0 || SmallJapaneseUnit(character) != 0 ||
           LargeJapaneseUnit(character) != 0;
}

[[nodiscard]] bool IsNumericCounter(wchar_t character) noexcept {
    constexpr std::wstring_view counters =
        L"つ個人本枚回歳才時分秒年月日円番号階台冊匹点度割件名着杯組校社週丁畳泊期位";
    return counters.find(character) != std::wstring_view::npos;
}

[[nodiscard]] bool ShouldPromoteArabicNumeralToTop1(
    std::wstring_view kanji_surface, std::wstring_view arabic_surface) noexcept {
    if (kanji_surface == arabic_surface || arabic_surface.empty()) {
        return false;
    }
    // Preserve common idiomatic/adverbial kanji expressions that happen to look numeric.
    if (kanji_surface.find(L"万歳") != std::wstring_view::npos ||
        kanji_surface.find(L"一時") != std::wstring_view::npos ||
        kanji_surface.find(L"十分") != std::wstring_view::npos ||
        kanji_surface.find(L"一度") != std::wstring_view::npos ||
        kanji_surface.find(L"一人") != std::wstring_view::npos ||
        kanji_surface.find(L"二人") != std::wstring_view::npos ||
        kanji_surface.find(L"一杯") != std::wstring_view::npos ||
        kanji_surface.find(L"一日中") != std::wstring_view::npos) {
        return false;
    }
    // Check that at least one Arabic digit span is followed by a modern-Arabic counter
    // (dates, times, currency, ranks, ages, quantities; excluding native Japanese つ).
    constexpr std::wstring_view promote_counters =
        L"年月日時間分秒円歳才位個人本枚回番号階台冊匹点度割件名着杯組校社週丁畳泊期";
    for (std::size_t pos = 0; pos < arabic_surface.size(); ++pos) {
        if (arabic_surface[pos] < L'0' || arabic_surface[pos] > L'9') {
            continue;
        }
        std::size_t end = pos;
        while (end < arabic_surface.size() &&
               arabic_surface[end] >= L'0' && arabic_surface[end] <= L'9') {
            ++end;
        }
        if (end < arabic_surface.size() &&
            promote_counters.find(arabic_surface[end]) != std::wstring_view::npos) {
            return true;
        }
        pos = end;
    }
    return false;
}

[[nodiscard]] std::optional<std::uint64_t> ParseJapaneseNumeral(
    std::wstring_view text) noexcept {
    if (text.empty()) return std::nullopt;
    const bool has_unit = std::ranges::any_of(text, [](wchar_t character) {
        return SmallJapaneseUnit(character) != 0 || LargeJapaneseUnit(character) != 0;
    });
    if (!has_unit) {
        std::uint64_t value = 0;
        for (const wchar_t character : text) {
            const int digit = JapaneseDigit(character);
            if (digit < 0 || value > ((std::numeric_limits<std::uint64_t>::max)() - digit) / 10) {
                return std::nullopt;
            }
            value = value * 10 + static_cast<std::uint64_t>(digit);
        }
        return value;
    }

    std::uint64_t total = 0;
    std::uint64_t section = 0;
    std::optional<std::uint64_t> current_digit;
    std::uint64_t previous_small_unit = 10'000;
    std::uint64_t previous_large_unit = (std::numeric_limits<std::uint64_t>::max)();
    for (const wchar_t character : text) {
        if (const int digit = JapaneseDigit(character); digit >= 0) {
            if (current_digit.has_value()) return std::nullopt;
            current_digit = static_cast<std::uint64_t>(digit);
            continue;
        }
        if (const std::uint64_t unit = SmallJapaneseUnit(character); unit != 0) {
            if (unit >= previous_small_unit) return std::nullopt;
            const std::uint64_t multiplier = current_digit.value_or(1);
            if (multiplier > (std::numeric_limits<std::uint64_t>::max)() / unit ||
                section > (std::numeric_limits<std::uint64_t>::max)() - multiplier * unit) {
                return std::nullopt;
            }
            section += multiplier * unit;
            current_digit.reset();
            previous_small_unit = unit;
            continue;
        }
        const std::uint64_t unit = LargeJapaneseUnit(character);
        if (unit == 0 || unit >= previous_large_unit) return std::nullopt;
        if (current_digit.has_value()) {
            if (section > (std::numeric_limits<std::uint64_t>::max)() - *current_digit) {
                return std::nullopt;
            }
            section += *current_digit;
            current_digit.reset();
        }
        if (section == 0) section = 1;
        if (section > (std::numeric_limits<std::uint64_t>::max)() / unit ||
            total > (std::numeric_limits<std::uint64_t>::max)() - section * unit) {
            return std::nullopt;
        }
        total += section * unit;
        section = 0;
        previous_small_unit = 10'000;
        previous_large_unit = unit;
    }
    if (current_digit.has_value()) {
        if (section > (std::numeric_limits<std::uint64_t>::max)() - *current_digit) {
            return std::nullopt;
        }
        section += *current_digit;
    }
    if (total > (std::numeric_limits<std::uint64_t>::max)() - section) {
        return std::nullopt;
    }
    return total + section;
}

[[nodiscard]] std::optional<std::wstring> ArabicNumeralVariant(
    std::wstring_view surface) {
    if (std::ranges::any_of(surface, [](wchar_t character) {
            return (character >= L'0' && character <= L'9') ||
                   (character >= L'０' && character <= L'９');
        })) {
        return std::nullopt;
    }
    std::wstring variant;
    variant.reserve(surface.size() + 2);
    bool changed = false;
    bool blocked = false;
    for (std::size_t position = 0; position < surface.size();) {
        if (!IsJapaneseNumeral(surface[position])) {
            variant.push_back(surface[position++]);
            continue;
        }
        const std::size_t start = position;
        while (position < surface.size() && IsJapaneseNumeral(surface[position])) {
            ++position;
        }
        const std::wstring_view numeral = surface.substr(start, position - start);
        const bool followed_by_counter =
            position < surface.size() && IsNumericCounter(surface[position]);
        const bool multi_digit_at_end = numeral.size() >= 2 && position == surface.size();
        const auto value = followed_by_counter || multi_digit_at_end
            ? ParseJapaneseNumeral(numeral)
            : std::nullopt;
        if (!value.has_value()) {
            variant.append(numeral);
            blocked = true;
            continue;
        }
        variant.append(std::to_wstring(*value));
        changed = true;
    }
    return changed && !blocked && variant != surface
        ? std::optional<std::wstring>(std::move(variant))
        : std::nullopt;
}

[[nodiscard]] std::optional<std::wstring> SlashDateVariant(
    std::wstring_view surface) {
    const auto read_number = [surface](std::size_t start)
        -> std::optional<std::pair<std::uint64_t, std::size_t>> {
        if (start >= surface.size() || surface[start] < L'0' || surface[start] > L'9') {
            return std::nullopt;
        }
        std::uint64_t value = 0;
        std::size_t position = start;
        while (position < surface.size() && surface[position] >= L'0' &&
               surface[position] <= L'9') {
            const std::uint64_t digit = static_cast<std::uint64_t>(surface[position] - L'0');
            if (value > ((std::numeric_limits<std::uint64_t>::max)() - digit) / 10) {
                return std::nullopt;
            }
            value = value * 10 + digit;
            ++position;
        }
        return std::pair{value, position};
    };
    for (std::size_t start = 0; start < surface.size(); ++start) {
        const auto year = read_number(start);
        if (!year.has_value() || year->second >= surface.size() ||
            surface[year->second] != L'年') {
            continue;
        }
        const auto month = read_number(year->second + 1);
        if (!month.has_value() || month->second >= surface.size() ||
            surface[month->second] != L'月' || month->first < 1 || month->first > 12) {
            continue;
        }
        const auto day = read_number(month->second + 1);
        if (!day.has_value() || day->second >= surface.size() ||
            surface[day->second] != L'日' || day->first < 1 || day->first > 31) {
            continue;
        }
        std::wstring variant(surface.substr(0, start));
        variant.append(std::to_wstring(year->first));
        variant.push_back(L'/');
        variant.append(std::to_wstring(month->first));
        variant.push_back(L'/');
        variant.append(std::to_wstring(day->first));
        variant.append(surface.substr(day->second + 1));
        return variant;
    }
    return std::nullopt;
}

[[nodiscard]] std::optional<std::wstring> CommaCurrencyVariant(
    std::wstring_view surface) {
    for (std::size_t start = 0; start < surface.size();) {
        if (surface[start] < L'0' || surface[start] > L'9') {
            ++start;
            continue;
        }
        std::size_t end = start;
        while (end < surface.size() && surface[end] >= L'0' && surface[end] <= L'9') {
            ++end;
        }
        if (end - start < 4 || end >= surface.size() || surface[end] != L'円') {
            start = end;
            continue;
        }
        std::wstring variant(surface.substr(0, start));
        const std::size_t length = end - start;
        for (std::size_t index = 0; index < length; ++index) {
            if (index != 0 && (length - index) % 3 == 0) variant.push_back(L',');
            variant.push_back(surface[start + index]);
        }
        variant.append(surface.substr(end));
        return variant;
    }
    return std::nullopt;
}

[[nodiscard]] std::optional<std::wstring> NumericFormatVariant(
    std::wstring_view surface) {
    if (const auto date = SlashDateVariant(surface); date.has_value()) return date;
    return CommaCurrencyVariant(surface);
}

[[nodiscard]] std::wstring HiraganaToKatakana(std::wstring_view text) {
    std::wstring output(text);
    for (wchar_t& character : output) {
        if (character >= L'ぁ' && character <= L'ゖ') {
            character = static_cast<wchar_t>(character + (L'ァ' - L'ぁ'));
        }
    }
    return output;
}

[[nodiscard]] bool StartsWithParticle(std::wstring_view text) noexcept {
    constexpr std::array<std::wstring_view, 15> particles{
        L"から", L"まで", L"より", L"って", L"を", L"に", L"へ", L"が",
        L"は", L"で", L"と", L"の", L"も", L"や", L"か"};
    return std::ranges::any_of(particles, [text](std::wstring_view particle) {
        return text.starts_with(particle);
    });
}

[[nodiscard]] std::wstring FormatTwoDigit(int value) {
    wchar_t buf[8]{};
    swprintf_s(buf, L"%02d", value);
    return buf;
}

[[nodiscard]] std::wstring FormatFourDigit(int value) {
    wchar_t buf[16]{};
    swprintf_s(buf, L"%04d", value);
    return buf;
}

[[nodiscard]] std::pair<const wchar_t*, const wchar_t*> JapaneseDayOfWeek(int wday) noexcept {
    switch (wday) {
    case 0: return {L"日曜日", L"日"};
    case 1: return {L"月曜日", L"月"};
    case 2: return {L"火曜日", L"火"};
    case 3: return {L"水曜日", L"水"};
    case 4: return {L"木曜日", L"木"};
    case 5: return {L"金曜日", L"金"};
    case 6: return {L"土曜日", L"土"};
    default: return {L"", L""};
    }
}

[[nodiscard]] std::optional<std::wstring> JapaneseReiwaYear(int year) {
    if (year == 2019) return L"令和元年";
    if (year > 2019) return L"令和" + std::to_wstring(year - 2018) + L"年";
    return std::nullopt;
}

[[nodiscard]] std::vector<std::wstring> BuildDynamicDateTimeSurfaces(std::wstring_view reading) {
    const std::time_t now_t = std::time(nullptr);
    std::tm local_tm{};
    if (localtime_s(&local_tm, &now_t) != 0) {
        return {};
    }

    const auto shifted_days = [&](int delta_days) -> std::tm {
        std::tm t = local_tm;
        t.tm_mday += delta_days;
        t.tm_isdst = -1;
        (void)std::mktime(&t);
        return t;
    };
    const auto format_date = [&](const std::tm& d) -> std::vector<std::wstring> {
        const int y = d.tm_year + 1900;
        const int m = d.tm_mon + 1;
        const int day = d.tm_mday;
        const auto [dow_full, dow_short] = JapaneseDayOfWeek(d.tm_wday);
        (void)dow_full;
        std::vector<std::wstring> out;
        out.push_back(std::to_wstring(y) + L"年" + std::to_wstring(m) + L"月" + std::to_wstring(day) + L"日");
        out.push_back(FormatFourDigit(y) + L"/" + FormatTwoDigit(m) + L"/" + FormatTwoDigit(day));
        out.push_back(std::to_wstring(m) + L"月" + std::to_wstring(day) + L"日");
        out.push_back(std::to_wstring(m) + L"月" + std::to_wstring(day) + L"日(" + dow_short + L")");
        out.push_back(std::to_wstring(m) + L"/" + std::to_wstring(day));
        out.push_back(FormatFourDigit(y) + L"-" + FormatTwoDigit(m) + L"-" + FormatTwoDigit(day));
        if (y > 2019 || (y == 2019 && m >= 5)) {
            if (const auto era = JapaneseReiwaYear(y); era.has_value()) {
                out.push_back(*era + std::to_wstring(m) + L"月" + std::to_wstring(day) + L"日");
            }
        }
        return out;
    };
    const auto format_year = [](int year) -> std::vector<std::wstring> {
        std::vector<std::wstring> out;
        out.push_back(std::to_wstring(year) + L"年");
        if (const auto era = JapaneseReiwaYear(year); era.has_value()) {
            out.push_back(*era);
        }
        return out;
    };
    const auto format_month = [&](int delta_months) -> std::vector<std::wstring> {
        std::tm t = local_tm;
        t.tm_mday = 1;
        t.tm_mon += delta_months;
        t.tm_isdst = -1;
        (void)std::mktime(&t);
        const int y = t.tm_year + 1900;
        const int m = t.tm_mon + 1;
        return {std::to_wstring(m) + L"月", std::to_wstring(y) + L"年" + std::to_wstring(m) + L"月"};
    };

    if (reading == L"きょう" || reading == L"ほんじつ" || reading == L"ひづけ") {
        return format_date(local_tm);
    }
    if (reading == L"きのう" || reading == L"さくじつ") {
        return format_date(shifted_days(-1));
    }
    if (reading == L"おととい" || reading == L"いっさくじつ") {
        return format_date(shifted_days(-2));
    }
    if (reading == L"あした" || reading == L"あす" || reading == L"みょうにち") {
        return format_date(shifted_days(1));
    }
    if (reading == L"あさって" || reading == L"みょうごにち") {
        return format_date(shifted_days(2));
    }
    if (reading == L"いま" || reading == L"じかん" || reading == L"じこく") {
        return {
            FormatTwoDigit(local_tm.tm_hour) + L":" + FormatTwoDigit(local_tm.tm_min),
            std::to_wstring(local_tm.tm_hour) + L"時" + FormatTwoDigit(local_tm.tm_min) + L"分",
        };
    }
    if (reading == L"にちじ") {
        const int y = local_tm.tm_year + 1900;
        const int m = local_tm.tm_mon + 1;
        const int d = local_tm.tm_mday;
        const std::wstring hm = FormatTwoDigit(local_tm.tm_hour) + L":" + FormatTwoDigit(local_tm.tm_min);
        return {
            FormatFourDigit(y) + L"/" + FormatTwoDigit(m) + L"/" + FormatTwoDigit(d) + L" " + hm,
            std::to_wstring(y) + L"年" + std::to_wstring(m) + L"月" + std::to_wstring(d) + L"日 " + hm,
            FormatFourDigit(y) + L"-" + FormatTwoDigit(m) + L"-" + FormatTwoDigit(d) + L" " + hm,
        };
    }
    if (reading == L"ことし" || reading == L"こんねん") {
        return format_year(local_tm.tm_year + 1900);
    }
    if (reading == L"らいねん" || reading == L"みょうねん") {
        return format_year(local_tm.tm_year + 1901);
    }
    if (reading == L"きょねん" || reading == L"さくねん") {
        return format_year(local_tm.tm_year + 1899);
    }
    if (reading == L"こんげつ") {
        return format_month(0);
    }
    if (reading == L"らいげつ") {
        return format_month(1);
    }
    if (reading == L"せんげつ") {
        return format_month(-1);
    }
    if (reading == L"ようび") {
        const auto [full, short_name] = JapaneseDayOfWeek(local_tm.tm_wday);
        return {full, std::wstring(L"(") + short_name + L")"};
    }
    return {};
}

void InsertDynamicDateTimeCandidates(
    std::wstring_view reading, std::vector<ConversionCandidate>& candidates) {
    const auto dynamic_surfaces = BuildDynamicDateTimeSurfaces(reading);
    if (dynamic_surfaces.empty()) {
        return;
    }
    std::unordered_set<std::wstring> existing;
    existing.reserve(candidates.size() + dynamic_surfaces.size());
    for (const auto& c : candidates) {
        existing.insert(c.text);
    }
    std::vector<ConversionCandidate> to_insert;
    to_insert.reserve(dynamic_surfaces.size());
    const std::int64_t base_score =
        candidates.empty() ? 0 : candidates.front().score;
    for (const std::wstring& surface : dynamic_surfaces) {
        if (!existing.insert(surface).second) {
            continue;
        }
        ConversionCandidate item{};
        item.text = surface;
        item.score = base_score;
        item.ui_flags = kCandidateUiOrthographicVariant;
        to_insert.push_back(std::move(item));
    }
    if (to_insert.empty()) {
        return;
    }
    const std::size_t insert_offset = (std::min)(candidates.size(), std::size_t{2});
    candidates.insert(
        candidates.begin() + static_cast<std::ptrdiff_t>(insert_offset),
        std::make_move_iterator(to_insert.begin()),
        std::make_move_iterator(to_insert.end()));
}

void AppendNumericOrthographicVariants(std::vector<ConversionCandidate>& candidates) {
    const std::size_t original_count = candidates.size();
    std::unordered_set<std::wstring> seen;
    seen.reserve(original_count + kMaximumNumericOrthographicVariants);
    for (const ConversionCandidate& candidate : candidates) seen.insert(candidate.text);
    std::size_t added = 0;
    std::size_t front_inserted = 0;
    for (std::size_t index = 0;
         index < original_count && added < kMaximumNumericOrthographicVariants;
         ++index) {
        const ConversionCandidate source = candidates[index + front_inserted];
        if (source.score == (std::numeric_limits<std::int64_t>::max)()) continue;
        const auto text = ArabicNumeralVariant(source.text);
        if (!text.has_value()) continue;
        const bool promote_top1 =
            index == 0 && ShouldPromoteArabicNumeralToTop1(source.text, *text);
        const auto append = [&](std::wstring value, bool insert_front) {
            if (added >= kMaximumNumericOrthographicVariants ||
                !seen.insert(value).second) {
                return;
            }
            ConversionCandidate variant = source;
            variant.text = std::move(value);
            variant.ui_flags &= ~static_cast<std::uint32_t>(kCandidateUiKana);
            variant.ui_flags |= kCandidateUiOrthographicVariant;
            if (insert_front) {
                if (variant.score > (std::numeric_limits<std::int64_t>::min)()) {
                    variant.score -= 1;
                }
                candidates.insert(candidates.begin(), std::move(variant));
                ++front_inserted;
            } else {
                candidates.push_back(std::move(variant));
            }
            ++added;
        };
        append(*text, promote_top1);
        if (const auto formatted = NumericFormatVariant(*text); formatted.has_value()) {
            append(*formatted, false);
        }
    }
}

[[nodiscard]] std::vector<ConversionCandidate> QuoteCandidates(
    std::wstring_view reading) {
    constexpr std::array<std::wstring_view, 12> opening{
        L"「", L"『", L"【", L"〈", L"《", L"〔",
        L"［", L"｛", L"（", L"“", L"‘", L"〝"};
    constexpr std::array<std::wstring_view, 12> closing{
        L"」", L"』", L"】", L"〉", L"》", L"〕",
        L"］", L"｝", L"）", L"”", L"’", L"〟"};
    constexpr std::array<std::wstring_view, 12> pairs{
        L"「」", L"『』", L"【】", L"〈〉", L"《》", L"〔〕",
        L"［］", L"｛｝", L"（）", L"“”", L"‘’", L"〝〟"};
    const std::array<std::wstring_view, 12>* symbols = nullptr;
    if (reading == L"「") {
        symbols = &opening;
    } else if (reading == L"」") {
        symbols = &closing;
    } else if (reading == L"「」") {
        symbols = &pairs;
    } else {
        return {};
    }
    std::vector<ConversionCandidate> candidates;
    candidates.reserve(symbols->size());
    for (std::size_t index = 0; index < symbols->size(); ++index) {
        candidates.push_back({
            std::wstring((*symbols)[index]),
            static_cast<std::int64_t>(index),
            {},
            0,
            kCandidateUiSymbol});
    }
    return candidates;
}

void AddArrowCandidates(std::wstring_view reading, std::vector<ConversionCandidate>& candidates) {
    struct Entry { std::wstring_view reading; std::wstring_view symbols; };
    static constexpr Entry entries[]{
        {L"やじるし", L"→←↑↓↔↕↗↘↖↙⇒⇐⇔"},
        {L"みぎ", L"→⇒"}, {L"みぎやじるし", L"→⇒"}, {L"ひがし", L"→"},
        {L"ひだり", L"←⇐"}, {L"ひだりやじるし", L"←⇐"}, {L"にし", L"←"},
        {L"うえ", L"↑⇑"}, {L"うえやじるし", L"↑⇑"}, {L"きた", L"↑"},
        {L"した", L"↓⇓"}, {L"したやじるし", L"↓⇓"}, {L"みなみ", L"↓"},
        {L"みぎうえ", L"↗"}, {L"ほくとう", L"↗"},
        {L"みぎした", L"↘"}, {L"なんとう", L"↘"},
        {L"ひだりうえ", L"↖"}, {L"ほくせい", L"↖"},
        {L"ひだりした", L"↙"}, {L"なんせい", L"↙"},
        {L"さゆう", L"↔⇔"}, {L"じょうげ", L"↕⇕"},
    };
    for (const auto& entry : entries) {
        if (reading != entry.reading) continue;
        // Preserve the ordinary winner and relative order, with symbols on the
        // first page. Match only the complete reading, never a sentence prefix.
        std::size_t position = (std::min)(std::size_t{1}, candidates.size());
        for (const wchar_t symbol : entry.symbols) {
            const std::wstring text(1, symbol);
            const auto found = std::ranges::find(candidates, text, &ConversionCandidate::text);
            if (found != candidates.end()) {
                found->ui_flags |= kCandidateUiSymbol;
                if (static_cast<std::size_t>(found - candidates.begin()) >= position) {
                    std::rotate(candidates.begin() + position, found, std::next(found));
                    ++position;
                }
                continue;
            }
            ConversionCandidate candidate;
            candidate.text = text;
            candidate.score = candidates.empty() ? 0 : candidates.front().score;
            if (!candidates.empty()) candidate.comparison_cost = candidates.front().comparison_cost;
            candidate.ui_flags = kCandidateUiSymbol;
            candidates.insert(candidates.begin() + position++, std::move(candidate));
        }
        return;
    }
}

void AddReadingSymbolCandidates(
    std::wstring_view reading, std::vector<ConversionCandidate>& candidates) {
    struct SymbolEntry final {
        std::wstring_view reading;
        std::initializer_list<std::wstring_view> symbols;
    };
    static const SymbolEntry kEntries[] = {
        // 注釈・反復・郵便
        {L"こめ", {L"※"}},
        {L"こめじるし", {L"※"}},
        {L"しめ", {L"〆"}},
        {L"のま", {L"々"}},
        {L"おなじ", {L"々", L"〃"}},
        {L"くりかえし", {L"々", L"ゝ", L"ゞ", L"〃"}},
        {L"ゆうびん", {L"〒"}},
        {L"ゆうびんばんごう", {L"〒"}},
        {L"せくしょん", {L"§"}},
        {L"だんらく", {L"¶"}},
        // 中黒・リーダー・波・区切り
        {L"てん", {L"・", L"…", L"‥", L"•"}},
        {L"なかぐろ", {L"・"}},
        {L"ぽち", {L"・", L"•"}},
        {L"さんてん", {L"…", L"‥"}},
        {L"りーだー", {L"…", L"‥"}},
        {L"てんてん", {L"…", L"‥"}},
        {L"なみ", {L"〜", L"～", L"~"}},
        {L"から", {L"〜", L"～"}},
        {L"ちるだ", {L"〜", L"～", L"~"}},
        {L"だっしゅ", {L"―", L"ー", L"－"}},
        {L"はいふん", {L"‐", L"－", L"-", L"ー"}},
        {L"あんだーばー", {L"＿", L"_"}},
        {L"かせん", {L"＿", L"_"}},
        {L"すらっしゅ", {L"／", L"/"}},
        {L"ばっくすらっしゅ", {L"＼", L"\\"}},
        {L"えんまーく", {L"￥", L"¥"}},
        // 感嘆符・疑問符・ASCII記号
        {L"びっくり", {L"！", L"!", L"！？"}},
        {L"かんたんふ", {L"！", L"!"}},
        {L"はてな", {L"？", L"?", L"！？"}},
        {L"ぎもんふ", {L"？", L"?"}},
        {L"ころん", {L"：", L":"}},
        {L"せみころん", {L"；", L";"}},
        {L"あっと", {L"＠", L"@"}},
        {L"あっとまーく", {L"＠", L"@"}},
        {L"しゃーぷ", {L"＃", L"#", L"♯"}},
        {L"いげた", {L"＃", L"#"}},
        {L"はっしゅ", {L"＃", L"#"}},
        {L"あんど", {L"＆", L"&"}},
        {L"あすたりすく", {L"＊", L"*"}},
        {L"どる", {L"＄", L"$"}},
        {L"ゆーろ", {L"€"}},
        {L"ぽんど", {L"£"}},
        // 括弧類
        {L"かっこ", {L"（）", L"「」", L"『』", L"【】", L"［］", L"〈〉", L"《》", L"〔〕", L"｛｝", L"()"}},
        {L"かぎかっこ", {L"「」", L"『』", L"「", L"」"}},
        {L"すみつき", {L"【】", L"【", L"】"}},
        {L"すみつきかっこ", {L"【】", L"【", L"】"}},
        {L"まるかっこ", {L"（）", L"()", L"（", L"）"}},
        {L"かくかっこ", {L"［］", L"[]", L"［", L"］"}},
        {L"だいかっこ", {L"［］", L"[]", L"［", L"］"}},
        {L"なみかっこ", {L"｛｝", L"{}", L"｛", L"｝"}},
        {L"ちゅうかっこ", {L"｛｝", L"{}", L"｛", L"｝"}},
        {L"やまかっこ", {L"〈〉", L"《》", L"＜＞", L"<>"}},
        {L"いんよう", {L"“”", L"\"\"", L"‘’"}},
        // 図形・装飾
        {L"まる", {L"○", L"●", L"◎", L"〇"}},
        {L"にじゅうまる", {L"◎"}},
        {L"くろまる", {L"●", L"•"}},
        {L"しろまる", {L"○", L"〇"}},
        {L"さんかく", {L"△", L"▲", L"▽", L"▼"}},
        {L"しかく", {L"□", L"■", L"◇", L"◆"}},
        {L"ひしがた", {L"◇", L"◆"}},
        {L"だいや", {L"◇", L"◆", L"♦"}},
        {L"ほし", {L"☆", L"★"}},
        {L"おんぷ", {L"♪", L"♫", L"♭", L"♯"}},
        {L"はーと", {L"♡", L"♥"}},
        {L"ちぇっく", {L"✓", L"✔"}},
        {L"ばつ", {L"×", L"✕", L"✖"}},
        {L"ぺけ", {L"×", L"✕", L"✖"}},
        {L"すぺーど", {L"♠"}},
        {L"くらぶ", {L"♣"}},
        {L"おす", {L"♂"}},
        {L"めす", {L"♀"}},
        // 数学・単位・商業記号
        {L"ぷらす", {L"＋", L"+"}},
        {L"たす", {L"＋", L"+"}},
        {L"まいなす", {L"－", L"-"}},
        {L"かける", {L"×"}},
        {L"わる", {L"÷"}},
        {L"いこーる", {L"＝", L"=", L"≠", L"≒"}},
        {L"のっといこーる", {L"≠"}},
        {L"にありーいこーる", {L"≒"}},
        {L"ぷらまい", {L"±"}},
        {L"ぷらすまいなす", {L"±"}},
        {L"しょうなり", {L"＜", L"<", L"≦"}},
        {L"だいなり", {L"＞", L">", L"≧"}},
        {L"むげん", {L"∞"}},
        {L"むげんだい", {L"∞"}},
        {L"るーと", {L"√"}},
        {L"ぱい", {L"π"}},
        {L"ゆえに", {L"∴"}},
        {L"なぜなら", {L"∵"}},
        {L"ぱーせんと", {L"％", L"%"}},
        {L"ぱーみる", {L"‰"}},
        {L"ど", {L"℃", L"°", L"℉"}},
        {L"せっし", {L"℃"}},
        {L"へいほうめーとる", {L"㎡"}},
        {L"りっぽうめーとる", {L"㎥"}},
        {L"きろめーとる", {L"㎞"}},
        {L"きろぐらむ", {L"㎏"}},
        {L"せんちめーとる", {L"㎝"}},
        {L"みりめーとる", {L"㎜"}},
        {L"りっとる", {L"ℓ"}},
        {L"なんばー", {L"№"}},
        {L"こぴーらいと", {L"©"}},
        {L"とれーどまーく", {L"™", L"®"}},
        // 汎用記号一覧
        {L"きごう", {
            L"※", L"・", L"→", L"←", L"↑", L"↓", L"☆", L"★",
            L"○", L"●", L"◎", L"△", L"□", L"♪", L"〒", L"〜",
            L"…", L"【】", L"『』", L"「」", L"（）",
        }},
    };
    for (const auto& entry : kEntries) {
        if (reading != entry.reading) continue;
        // Keep ordinary top candidates intact while surfacing symbols on page 1.
        std::size_t position = (std::min)(std::size_t{2}, candidates.size());
        for (const std::wstring_view sym : entry.symbols) {
            const std::wstring text(sym);
            const auto found = std::ranges::find(candidates, text, &ConversionCandidate::text);
            if (found != candidates.end()) {
                found->ui_flags |= kCandidateUiSymbol;
                if (static_cast<std::size_t>(found - candidates.begin()) >= position) {
                    std::rotate(candidates.begin() + static_cast<std::ptrdiff_t>(position), found, std::next(found));
                    ++position;
                }
                continue;
            }
            ConversionCandidate candidate;
            candidate.text = text;
            candidate.score = candidates.empty() ? 0 : candidates.front().score;
            if (!candidates.empty()) candidate.comparison_cost = candidates.front().comparison_cost;
            candidate.ui_flags = kCandidateUiSymbol;
            candidates.insert(candidates.begin() + static_cast<std::ptrdiff_t>(position++), std::move(candidate));
        }
        return;
    }
}

[[nodiscard]] std::vector<ConversionCandidate> CommonPhrasePredictionsFor(
    std::wstring_view reading, std::size_t max_results = 2) {
    if (max_results == 0 || reading.size() < 2 || reading.size() > 10) return {};
    struct PhraseEntry final {
        std::wstring_view reading;
        std::wstring_view text;
    };
    static constexpr PhraseEntry kPhrases[] = {
        // Greetings & thanks
        {L"ありがとうございます", L"ありがとうございます"},
        {L"ありがとうございました", L"ありがとうございました"},
        {L"よろしくおねがいします", L"よろしくお願いします"},
        {L"よろしくおねがいいたします", L"よろしくお願いいたします"},
        {L"おつかれさまです", L"お疲れ様です"},
        {L"おつかれさまでした", L"お疲れ様でした"},
        {L"おはようございます", L"おはようございます"},
        {L"おやすみなさい", L"おやすみなさい"},
        {L"こんにちは", L"こんにちは"},
        {L"こんばんは", L"こんばんは"},
        {L"おめでとうございます", L"おめでとうございます"},
        {L"あけましておめでとうございます", L"あけましておめでとうございます"},
        {L"ことしもよろしくおねがいします", L"今年もよろしくお願いします"},
        {L"ことしもよろしくおねがいいたします", L"今年もよろしくお願いいたします"},
        {L"ほんねんもよろしくおねがいします", L"本年もよろしくお願いします"},
        {L"ほんねんもよろしくおねがいいたします", L"本年もよろしくお願いいたします"},
        {L"よいおとしを", L"良いお年を"},
        {L"おたんじょうびおめでとうございます", L"お誕生日おめでとうございます"},
        {L"いつもありがとうございます", L"いつもありがとうございます"},
        {L"おだいじになさってください", L"お大事になさってください"},
        {L"ごちそうさまでした", L"ごちそうさまでした"},
        {L"いただきます", L"いただきます"},
        {L"いってきます", L"行ってきます"},
        {L"おかえりなさい", L"おかえりなさい"},
        {L"ただいまもどりました", L"ただいま戻りました"},
        {L"おさきにしつれいします", L"お先に失礼します"},
        // Apologies & polite business phrases
        {L"もうしわけございません", L"申し訳ございません"},
        {L"もうしわけありません", L"申し訳ありません"},
        {L"ごめんなさい", L"ごめんなさい"},
        {L"すみませんが", L"すみませんが"},
        {L"おせわになっております", L"お世話になっております"},
        {L"ごぶさたしております", L"ご無沙汰しております"},
        {L"しつれいいたします", L"失礼いたします"},
        {L"しつれいしました", L"失礼しました"},
        {L"しょうちいたしました", L"承知いたしました"},
        {L"かしこまりました", L"かしこまりました"},
        {L"りょうかいしました", L"了解しました"},
        {L"わかりました", L"わかりました"},
        {L"だいじょうぶです", L"大丈夫です"},
        {L"おねがいします", L"お願いします"},
        {L"おねがいいたします", L"お願いいたします"},
        {L"おてすうですが", L"お手数ですが"},
        {L"おてすうをおかけします", L"お手数をおかけします"},
        {L"おまちしております", L"お待ちしております"},
        {L"おまちください", L"お待ちください"},
        {L"ごれんらくありがとうございます", L"ご連絡ありがとうございます"},
        {L"ごへんしんありがとうございます", L"ご返信ありがとうございます"},
        {L"ごかくにんよろしくおねがいします", L"ご確認よろしくお願いします"},
        {L"ごきょうりょくありがとうございます", L"ご協力ありがとうございます"},
        {L"ひきつづきよろしくおねがいします", L"引き続きよろしくお願いします"},
        {L"どうぞよろしくおねがいします", L"どうぞよろしくお願いします"},
        {L"またよろしくおねがいします", L"またよろしくお願いします"},
        {L"よろしければ", L"よろしければ"},
        // Quick chat replies
        {L"いまからむかいます", L"今から向かいます"},
        {L"いまからかえります", L"今から帰ります"},
        {L"これからむかいます", L"これから向かいます"},
        {L"あとでれんらくします", L"後で連絡します"},
        {L"すこしおくれます", L"少し遅れます"},
        {L"たのしみにしています", L"楽しみにしています"},
        {L"きをつけてね", L"気をつけてね"},
    };
    std::vector<ConversionCandidate> out;
    out.reserve(max_results);
    for (const auto& entry : kPhrases) {
        if (entry.reading.size() > reading.size() && entry.reading.starts_with(reading)) {
            ConversionCandidate cand;
            cand.text = std::wstring(entry.text);
            cand.ui_flags = kCandidateUiPrediction;
            out.push_back(std::move(cand));
            if (out.size() >= max_results) break;
        }
    }
    return out;
}

[[nodiscard]] std::size_t BeamWidthForLength(std::size_t length) noexcept {
    if (length > 80) {
        return kLongBeamWidth;
    }
    if (length > 40) {
        return kMediumBeamWidth;
    }
    return kBeamWidth;
}

[[nodiscard]] std::size_t CandidateLimitForLength(std::size_t length) noexcept {
    if (length > 80) {
        return kLongCandidatesPerSegment;
    }
    if (length > 40) {
        return kMediumCandidatesPerSegment;
    }
    return kCandidatesPerSegment;
}

[[nodiscard]] std::size_t CandidateLimitForSpan(
    std::size_t total_length,
    std::size_t span_length) noexcept {
    const std::size_t ordinary_limit = CandidateLimitForLength(total_length);
    if (span_length != 1) {
        return ordinary_limit;
    }
    return (std::min)(
        kMaximumSingleKanaCandidatesPerSegment,
        ordinary_limit * 2);
}

[[nodiscard]] std::int64_t ContentLengthBonus(
    std::uint8_t pos, std::size_t reading_length) noexcept {
    if (!IsContentPos(pos) || reading_length <= 1) {
        return 0;
    }
    // A soft longest-match preference.  Hard longest match misreads common
    // grammar such as きょうは as a single uncommon noun, so POS transitions
    // and dictionary costs remain able to override this modest reward.
    const std::int64_t per_character = pos == kPosProperNoun ? 1100 : 400;
    return -per_character * static_cast<std::int64_t>(reading_length - 1);
}

[[nodiscard]] std::int64_t ExactMatchBonus(std::size_t reading_length) noexcept {
    // For a short reading, prefer one dictionary word over a coincidental
    // split.  Longer input still relies on POS-aware analysis so a phrase such
    // as きょうは is not forced into an uncommon whole-reading homophone.
    return reading_length <= 3 ? kShortExactMatchBonus : 0;
}

template <std::size_t Size>
[[nodiscard]] bool MatchesAny(
    std::wstring_view text, const std::array<std::wstring_view, Size>& values) noexcept {
    return std::ranges::find(values, text) != values.end();
}

[[nodiscard]] std::uint8_t Detail(std::uint8_t morphology) noexcept;
[[nodiscard]] bool HasForm(std::uint8_t forms, std::uint8_t form) noexcept;
[[nodiscard]] bool IsNominalDetail(std::uint8_t detail) noexcept;

[[nodiscard]] std::int64_t ObjectVerbAffinity(
    std::wstring_view object, std::wstring_view verb) noexcept {
    if (object.empty()) {
        return 0;
    }

    // Small semantic frames for common object + verb combinations.  Nouns are
    // grouped by meaning so the same rule covers multiple expressions and can
    // be extended without adding whole-sentence replacements.
    constexpr std::array<std::wstring_view, 5> reference_words{
        L"辞書", L"辞典", L"字典", L"事典", L"百科事典"};
    constexpr std::array<std::wstring_view, 8> instruments{
        L"ギター", L"ピアノ", L"バイオリン", L"ヴァイオリン",
        L"琴", L"三味線", L"ベース", L"楽器"};
    constexpr std::array<std::wstring_view, 8> coverings{
        L"布団", L"蒲団", L"マット", L"シート", L"カーペット", L"砂利", L"芝", L"線路"};
    constexpr std::array<std::wstring_view, 4> illnesses{
        L"風邪", L"かぜ", L"風邪気", L"流感"};
    constexpr std::array<std::wstring_view, 5> drawn_lines{
        L"線", L"直線", L"曲線", L"下線", L"境界線"};
    constexpr std::array<std::wstring_view, 7> reading_materials{
        L"本", L"書籍", L"小説", L"新聞", L"雑誌", L"記事", L"文章"};

    const bool reference = MatchesAny(object, reference_words);
    const bool instrument = MatchesAny(object, instruments);
    const bool covering = MatchesAny(object, coverings);
    const bool illness = MatchesAny(object, illnesses);
    const bool drawn_line = MatchesAny(object, drawn_lines);
    const bool reading_material = MatchesAny(object, reading_materials);
    if (verb == L"引く" || verb == L"引い") {
        return reference || illness || drawn_line ? -8000 :
               instrument || covering ? 3500 : 0;
    }
    if (verb == L"弾く" || verb == L"弾い") {
        return instrument ? -9000 : reference || illness || covering ? 4000 : 0;
    }
    if (verb == L"敷く" || verb == L"敷い") {
        return covering ? -9000 : reference || instrument || illness || drawn_line ? 4000 : 0;
    }
    if (verb == L"読む" || verb == L"読ん") {
        return reading_material ? -7000 : 0;
    }
    if (verb == L"買う" || verb == L"買っ") {
        return reading_material ? -6500 : 0;
    }
    if (verb == L"勝つ" || verb == L"勝っ") {
        return reading_material ? 4000 : 0;
    }
    if (verb == L"呼ぶ" || verb == L"呼ん") {
        return reading_material ? 3500 : 0;
    }
    return 0;
}

[[nodiscard]] bool IsHonorificPrefix(
    std::uint8_t pos, std::wstring_view text) noexcept {
    return pos == kPosPrefix && (text == L"お" || text == L"御" || text == L"ご");
}

[[nodiscard]] bool CanContinueHonorificStem(
    std::uint8_t pos, std::uint8_t morphology, std::uint8_t forms) noexcept {
    return IsNominalDetail(Detail(morphology)) ||
           ((pos == kPosVerb || pos == kPosAdjective) &&
            HasForm(forms, kFormContinuative));
}

[[nodiscard]] bool IsHonorificSuru(
    bool honorific_stem, std::uint8_t pos, std::wstring_view text) noexcept {
    return honorific_stem && pos == kPosVerb &&
           (text == L"し" || text == L"為" || text == L"致し");
}

[[nodiscard]] std::uint8_t ParticleHint(
    std::uint8_t pos, std::wstring_view text) noexcept {
    if (pos != kPosParticle) {
        return kParticleHintNone;
    }
    if (text == L"を") {
        return kParticleHintObject;
    }
    if (text == L"に" || text == L"へ") {
        return kParticleHintVerbLeaning;
    }
    return kParticleHintNone;
}

[[nodiscard]] std::int64_t GrammaticalKanaBonus(
    bool grammatical, std::uint8_t previous_pos, std::wstring_view text) noexcept {
    if (!grammatical) {
        return 0;
    }
    // A final "や" is also common in names ending in 屋.  Giving it the
    // full particle reward after a proper noun breaks long names into pieces
    // (紀伊國 + や).  Corpus n-grams can still select genuine lists
    // such as 東京 + や + 大阪.
    return previous_pos == kPosProperNoun && text == L"や"
               ? 0
               : kGrammaticalKanaBonus;
}

// A reading that continues committed text may start with a particle, but a
// content word remains the more common start; keep a moderate preference.
constexpr std::int64_t kContinuationGrammaticalStartCost = 3000;

[[nodiscard]] std::int64_t ContinuationStartCost(
    bool first_token, bool continues_context, std::uint8_t current) noexcept {
    return first_token && continues_context &&
                   (current == kPosParticle || current == kPosAuxiliary || current == kPosSuffix)
               ? kContinuationGrammaticalStartCost
               : 0;
}

[[nodiscard]] bool IsClauseInitialParticle(
    std::uint8_t pos, std::wstring_view text) noexcept {
    if (pos != kPosParticle) {
        return false;
    }
    return text == L"を" || text == L"の" || text == L"に" || text == L"は" ||
           text == L"が" || text == L"で" || text == L"と" || text == L"も" ||
           text == L"へ" || text == L"まで" || text == L"から";
}

constexpr bool IsCaseOrTopicParticleChar(wchar_t ch) noexcept {
    return ch == L'の' || ch == L'は' || ch == L'が' || ch == L'を' ||
           ch == L'に' || ch == L'で' || ch == L'へ' || ch == L'と' ||
           ch == L'も';
}

constexpr bool IsSynthesizedKatakanaBlockedEdge(wchar_t ch) noexcept {
    return ch == L'を' || ch == L'っ' || ch == L'が' || ch == L'は' ||
           ch == L'の' || ch == L'に' || ch == L'で' || ch == L'も';
}

[[nodiscard]] bool ShouldSynthesizeUnknownKatakana(std::wstring_view span_reading) noexcept {
    if (span_reading.size() < 3 || span_reading.size() > 7 || span_reading.front() == L'ー') {
        return false;
    }
    const std::size_t prolonged_pos = span_reading.find(L'ー');
    if (prolonged_pos == std::wstring_view::npos || prolonged_pos + 1 >= span_reading.size()) {
        return false;
    }
    if (!std::ranges::all_of(span_reading, [](wchar_t ch) {
            return (ch >= L'ぁ' && ch <= L'ゖ') || ch == L'ー';
        })) {
        return false;
    }
    // Avoid swallowing a leading particle or する/した/して into a following katakana word
    // (e.g., のサマーワンピ, するモーク), while allowing real stems like ハーゾグ, モーク.
    if (span_reading[1] != L'ー') {
        if (IsCaseOrTopicParticleChar(span_reading.front()) ||
            span_reading.starts_with(L"する") || span_reading.starts_with(L"した") ||
            span_reading.starts_with(L"して")) {
            return false;
        }
    }
    // Katakana loanwords never contain を, and a long pre-prolonged prefix (4+ chars)
    // containing a particle like の/は/が usually merges a preceding Japanese word with
    // a following katakana word (e.g., じんのでにーす -> ジンノデニース, だちのでにーす).
    if (span_reading.find(L'を') != std::wstring_view::npos) {
        return false;
    }
    if (prolonged_pos >= 4) {
        for (std::size_t i = 1; i + 1 < prolonged_pos; ++i) {
            const wchar_t ch = span_reading[i];
            if (ch == L'の' || ch == L'は' || ch == L'が') {
                return false;
            }
        }
    }
    // Avoid swallowing a trailing particle or sokuon verb stem (e.g., マクネーアが, クリームおごっ).
    if (IsSynthesizedKatakanaBlockedEdge(span_reading.back())) {
        return false;
    }
    return true;
}

constexpr bool IsNumericDigit(wchar_t ch) noexcept {
    return (ch >= L'0' && ch <= L'9') || (ch >= L'０' && ch <= L'９');
}

constexpr bool IsNumericJoiner(wchar_t ch) noexcept {
    return ch == L'.' || ch == L',' || ch == L'．' || ch == L'，' ||
           ch == L':' || ch == L'：' || ch == L'/' || ch == L'／';
}

constexpr bool IsNumericSuffixSymbol(wchar_t ch) noexcept {
    return ch == L'%' || ch == L'％';
}

constexpr bool IsPassThroughNumericSymbol(wchar_t ch) noexcept {
    return ch == L':' || ch == L'：' || ch == L'/' || ch == L'／' ||
           ch == L'+' || ch == L'＋' || ch == L'-' || ch == L'－' ||
           ch == L'~' || ch == L'～';
}

// Prolonged sound mark used as a range dash next to digits (e.g. 1ー2 -> 1～2, 10じー12じ).
[[nodiscard]] bool IsNumericRangeProlongedMark(
    std::wstring_view reading,
    std::size_t position,
    std::size_t end) noexcept {
    if (end - position != 1 || reading[position] != L'ー') {
        return false;
    }
    const bool prev_digit = position > 0 && IsNumericDigit(reading[position - 1]);
    const bool next_digit = end < reading.size() && IsNumericDigit(reading[end]);
    return prev_digit || next_digit;
}

// Synthesize maximal numeric spans (e.g. "1", "2026", "3.5", "1,000") so mixed
// readings like "1ねんかん" -> "1年間" or "2026ねん3がつ" -> "2026年3月" flow
// through the beam search as a single noun token without splitting digits.
[[nodiscard]] bool ShouldSynthesizeNumericSpan(
    std::wstring_view reading,
    std::size_t position,
    std::size_t end) noexcept {
    if (position >= end || end > reading.size()) {
        return false;
    }
    const std::wstring_view span = reading.substr(position, end - position);
    if (!IsNumericDigit(span.front()) || !IsNumericDigit(span.back())) {
        return false;
    }
    std::size_t run_start = position;
    while (run_start > 0) {
        const wchar_t prev = reading[run_start - 1];
        if (IsNumericDigit(prev)) {
            --run_start;
        } else if (IsNumericJoiner(prev) && run_start >= 2 &&
                   IsNumericDigit(reading[run_start - 2])) {
            --run_start;
        } else {
            break;
        }
    }
    if (run_start < position && ((position - run_start) % kMaximumSegmentLength) != 0) {
        return false;
    }
    const bool next_continues = end < reading.size() &&
        (IsNumericDigit(reading[end]) ||
         (IsNumericJoiner(reading[end]) && end + 1 < reading.size() &&
          IsNumericDigit(reading[end + 1])));
    if (next_continues && (end - position) < kMaximumSegmentLength) {
        return false;
    }
    bool prev_joiner = false;
    for (const wchar_t ch : span) {
        if (IsNumericDigit(ch)) {
            prev_joiner = false;
        } else if (IsNumericJoiner(ch) && !prev_joiner) {
            prev_joiner = true;
        } else {
            return false;
        }
    }
    return true;
}

[[nodiscard]] std::int64_t TransitionCost(
    std::uint8_t previous,
    std::uint8_t current,
    bool at_start,
    std::uint8_t particle_hint) noexcept {
    if (at_start) {
        if (current == kPosParticle) {
            return 4500;
        }
        if (current == kPosAuxiliary || current == kPosSuffix) {
            return 12000;
        }
        return current == kPosSymbol ? 4000 : 0;
    }
    if ((previous == kPosNoun || previous == kPosProperNoun) && current == kPosParticle) {
        return -2000;
    }
    if ((previous == kPosVerb || previous == kPosAdjective) && current == kPosParticle) {
        return -2000;
    }
    if ((previous == kPosVerb || previous == kPosAdjective) && current == kPosAuxiliary) {
        return -7000;
    }
    if (previous == kPosAuxiliary &&
        (current == kPosAuxiliary || current == kPosParticle)) {
        return -2500;
    }
    if ((previous == kPosNoun || previous == kPosProperNoun) && current == kPosAuxiliary) {
        return -7000;
    }
    if (previous == kPosParticle && current == kPosVerb) {
        if (particle_hint == kParticleHintObject) {
            return -6000;
        }
        return particle_hint == kParticleHintVerbLeaning ? -3500 : -1500;
    }
    if (previous == kPosParticle && current == kPosAdjective) {
        return -2000;
    }
    if (previous == kPosParticle && current == kPosAdverb) {
        return -2500;
    }
    if (previous == kPosParticle &&
        (current == kPosNoun || current == kPosProperNoun)) {
        if (particle_hint == kParticleHintObject) {
            return 1000;
        }
        return particle_hint == kParticleHintVerbLeaning ? -1000 : -1500;
    }
    if (previous == kPosParticle && current == kPosAuxiliary) {
        return 2000;
    }
    if (previous == kPosPrefix && IsContentPos(current)) {
        return -1500;
    }
    if (previous == kPosPrefix && !IsContentPos(current)) {
        return 4000;
    }
    if ((previous == kPosNoun || previous == kPosProperNoun) && current == kPosSuffix) {
        return -500;
    }
    if ((previous == kPosVerb || previous == kPosAdjective) &&
        (current == kPosNoun || current == kPosProperNoun)) {
        return 1500;
    }
    if (previous == kPosSymbol || current == kPosSymbol) {
        return 2000;
    }
    return 0;
}

[[nodiscard]] std::uint8_t Detail(std::uint8_t morphology) noexcept {
    return morphology & kDetailMask;
}

[[nodiscard]] bool HasForm(std::uint8_t forms, std::uint8_t form) noexcept {
    return (forms & form) != 0;
}

[[nodiscard]] bool IsNominalDetail(std::uint8_t detail) noexcept {
    return detail == kDetailNounGeneral || detail == kDetailNounVerbal ||
           detail == kDetailNounAdjectival || detail == kDetailNounProper ||
           detail == kDetailPronoun || detail == kDetailNumeral;
}

[[nodiscard]] std::int64_t DetailedTransitionCost(
    std::uint8_t previous_pos,
    std::uint8_t previous_morphology,
    std::uint8_t previous_forms,
    std::wstring_view previous_text,
    std::uint8_t current_pos,
    std::uint8_t current_morphology,
    std::wstring_view current_text,
    bool final_token,
    wchar_t next_kana = L'\0') noexcept {
    const std::uint8_t previous_detail = Detail(previous_morphology);
    const std::uint8_t current_detail = Detail(current_morphology);

    // UniDic also has interjection and dependent-verb (いる) analyses of isolated い.
    // None of these analyses licenses attachment to a bare noun; predicate + かい still works.
    if ((current_pos == kPosParticle ||
         ((current_pos == kPosInterjection || current_detail == kDetailVerbDependent) &&
          final_token)) &&
        current_text == L"い" &&
        (IsNominalDetail(previous_detail) || previous_detail == kDetailAdjectivalNoun)) {
        return kInvalidInflectionSplitPenalty;
    }

    if (IsNominalDetail(previous_detail)) {
        // Catch the same orphan inflection regardless of whether UniDic
        // classified the one-character token as an auxiliary or a particle.
        // Adjectival nouns (困難な, 安全な) and attributive copula な before
        // nominalizers の/ん (雨なのに, 仕事なんです) are standard grammar.
        const bool nominalizer_follows = (next_kana == L'の' || next_kana == L'ん');
        if ((current_text == L"な" &&
             previous_detail != kDetailNounAdjectival &&
             !nominalizer_follows) ||
            current_text == L"ん") {
            return kInvalidInflectionSplitPenalty;
        }
        if (current_text == L"た") {
            return kInvalidInflectionSplitPenalty + 800;
        }
    }
    if (current_detail == kDetailParticleCase) {
        return IsNominalDetail(previous_detail) ? -1800 :
               previous_pos == kPosVerb || previous_pos == kPosAdjective ? 1200 : 0;
    }
    if (current_detail == kDetailParticleBinding ||
        current_detail == kDetailParticleAdverbial) {
        return IsContentPos(previous_pos) ? -600 : 0;
    }
    if (current_detail == kDetailParticleConjunctive) {
        if (previous_pos == kPosAdjective) {
            if (current_text == L"て" || current_text == L"で") {
                // Modern Japanese adjectives only connect to て/で via -く/-っ (e.g. 愛しくて, 美しくて).
                // Reject classical シク活用 stems such as 愛し(いとし)+て so 意図している never becomes 愛している.
                const bool modern_adj_te =
                    HasForm(previous_forms, kFormConnectiveTe) &&
                    (previous_text.ends_with(L"く") || previous_text.ends_with(L"っ"));
                return modern_adj_te ? -4500 : (kInvalidInflectionSplitPenalty * 3);
            }
            return -2800;
        }
        if (previous_pos == kPosVerb) {
            if (current_text == L"て" || current_text == L"で") {
                return HasForm(previous_forms, kFormConnectiveTe) ? -4500 : 3500;
            }
            return -2800;
        }
        return 1400;
    }
    if (current_detail == kDetailParticleFinal) {
        return HasForm(previous_forms, kFormTerminal) ? -1200 : 0;
    }
    if (previous_detail == kDetailNounVerbal && current_pos == kPosVerb &&
        (current_text == L"し" || current_text == L"する")) {
        // Productive サ変名詞 + する should survive homophones such as
        // 反対+市+た and 案内+死+た.
        return -kSahenConjugationBonus;
    }
    if (current_detail == kDetailAuxiliary || current_pos == kPosAuxiliary) {
        if (current_text == L"ます" || current_text == L"ました" ||
            current_text == L"ません" || current_text == L"ましょう" ||
            current_text == L"まし" || current_text == L"ませ") {
            if (IsNominalDetail(previous_detail) ||
                (previous_pos == kPosAdjective && !HasForm(previous_forms, kFormContinuative))) {
                return kInvalidInflectionSplitPenalty;
            }
            return HasForm(previous_forms, kFormContinuative) ? -5000 : 2500;
        }
        if (current_text == L"ない" || current_text == L"ぬ") {
            return HasForm(previous_forms, kFormIrrealis) ? -4500 : 1000;
        }
        if (current_text == L"た" || current_text == L"だ") {
            return HasForm(previous_forms, kFormContinuative) ? -4000 : 800;
        }
        if (current_text == L"です" || current_text == L"である") {
            return IsNominalDetail(previous_detail) ||
                           previous_detail == kDetailAdjectivalNoun
                       ? -4000
                       : 800;
        }
        if (current_text == L"れる" || current_text == L"られる" ||
            current_text == L"せる" || current_text == L"させる" ||
            current_text == L"れ" || current_text == L"られ" ||
            current_text == L"せ" || current_text == L"させ") {
            if (IsNominalDetail(previous_detail) || previous_pos == kPosAdjective) {
                return kInvalidInflectionSplitPenalty;
            }
            return HasForm(previous_forms, kFormIrrealis) ? -4000 : 1200;
        }
        return HasForm(previous_forms, kFormContinuative) ||
                       HasForm(previous_forms, kFormIrrealis) ||
                       HasForm(previous_forms, kFormTerminal)
                   ? -1000
                   : 0;
    }
    if (current_detail == kDetailVerbDependent &&
        previous_detail == kDetailParticleConjunctive) {
        return -4500;
    }
    if (current_detail == kDetailAdjectiveDependent &&
        (previous_pos == kPosVerb || previous_pos == kPosAdjective) &&
        HasForm(previous_forms, kFormIrrealis)) {
        return -7500;
    }
    if (current_detail == kDetailSuffixNoun && IsNominalDetail(previous_detail)) {
        return -500;
    }
    if (previous_detail == kDetailNumeral &&
        (current_pos == kPosNoun || current_pos == kPosProperNoun ||
         current_pos == kPosSuffix)) {
        // UniDic sometimes gives the homophonous particle a lower word cost
        // than a numeral.  Numeral + nominal unit is a productive compound
        // (二学期, 三年間, 四人), so keep that path in preference to an
        // accidental particle split.
        return -4500;
    }
    if (current_detail == kDetailSuffixVerb && previous_pos == kPosVerb) {
        return -1800;
    }
    if (current_detail == kDetailSuffixAdjective &&
        (previous_pos == kPosAdjective || IsNominalDetail(previous_detail))) {
        return -1500;
    }
    if ((current_pos == kPosNoun || current_pos == kPosProperNoun) &&
        (previous_pos == kPosVerb || previous_pos == kPosAdjective) &&
        HasForm(previous_forms, kFormAttributive)) {
        return -2500;
    }
    if ((current_pos == kPosNoun || current_pos == kPosProperNoun) &&
        (previous_pos == kPosVerb || previous_pos == kPosAdjective) &&
        HasForm(previous_forms, kFormVolitional)) {
        // Volitional forms cannot modify a following noun.  This suppresses
        // paths such as 引こう+中 without penalizing productive continuative
        // compounds such as 書き+方 or 飲み+物.
        return kInvalidInflectionSplitPenalty;
    }
    return 0;
}

template <typename Item>
void RetainWithDiversityReserve(
    std::vector<Item>& items,
    std::size_t maximum_items) {
    if (items.size() <= maximum_items) {
        return;
    }
    const std::size_t reserve_slots =
        (std::min)(kDiversityReserveSlots, maximum_items);
    const std::size_t protected_count = maximum_items - reserve_slots;
    std::vector<bool> selected(items.size(), false);
    std::unordered_set<std::uint64_t> represented_families;
    std::unordered_set<std::uint64_t> represented_lexical_families;
    for (std::size_t index = 0; index < protected_count; ++index) {
        selected[index] = true;
        represented_families.insert(items[index].diversity_signature);
        represented_lexical_families.insert(
            items[index].lexical_diversity_signature);
    }
    std::size_t selected_count = protected_count;
    for (std::size_t index = protected_count;
         index < items.size() && selected_count < maximum_items;
         ++index) {
        if (represented_lexical_families.insert(
                items[index].lexical_diversity_signature).second) {
            selected[index] = true;
            ++selected_count;
        }
    }
    for (std::size_t index = protected_count;
         index < items.size() && selected_count < maximum_items;
         ++index) {
        if (selected[index]) {
            continue;
        }
        if (represented_families.insert(items[index].diversity_signature).second) {
            selected[index] = true;
            ++selected_count;
        }
    }
    for (std::size_t index = protected_count;
         index < items.size() && selected_count < maximum_items;
         ++index) {
        if (!selected[index]) {
            selected[index] = true;
            ++selected_count;
        }
    }
    std::vector<Item> diverse;
    diverse.reserve(maximum_items);
    for (std::size_t index = 0; index < items.size(); ++index) {
        if (selected[index]) {
            diverse.push_back(std::move(items[index]));
        }
    }
    items = std::move(diverse);
}

template <typename Item>
void RetainWithStructuralDiversityReserve(
    std::vector<Item>& items,
    std::size_t maximum_items) {
    if (items.size() <= maximum_items) {
        return;
    }
    const std::size_t reserve_slots =
        (std::min)(kDiversityReserveSlots, maximum_items);
    const std::size_t protected_count = maximum_items - reserve_slots;
    std::vector<bool> selected(items.size(), false);
    std::unordered_set<std::uint64_t> represented_families;
    for (std::size_t index = 0; index < protected_count; ++index) {
        selected[index] = true;
        represented_families.insert(items[index].diversity_signature);
    }
    std::size_t selected_count = protected_count;
    for (std::size_t index = protected_count;
         index < items.size() && selected_count < maximum_items;
         ++index) {
        if (represented_families.insert(items[index].diversity_signature).second) {
            selected[index] = true;
            ++selected_count;
        }
    }
    for (std::size_t index = protected_count;
         index < items.size() && selected_count < maximum_items;
         ++index) {
        if (!selected[index]) {
            selected[index] = true;
            ++selected_count;
        }
    }
    std::vector<Item> diverse;
    diverse.reserve(maximum_items);
    for (std::size_t index = 0; index < items.size(); ++index) {
        if (selected[index]) {
            diverse.push_back(std::move(items[index]));
        }
    }
    items = std::move(diverse);
}

void Prune(std::vector<Path>& paths, std::size_t beam_width, bool final_position = false) {
    std::ranges::sort(paths, [](const Path& left, const Path& right) {
        if (left.text == right.text &&
            left.uses_lexical_expansion != right.uses_lexical_expansion) {
            return !left.uses_lexical_expansion;
        }
        if (left.score != right.score) {
            return left.score < right.score;
        }
        return left.text < right.text;
    });
    if (final_position) {
        std::unordered_set<std::wstring> seen;
        std::erase_if(paths, [&seen](const Path& path) { return !seen.insert(path.text).second; });
    } else {
        // Keep a predicate stem (e.g. verb continuative 疲れ before た) alongside
        // a homonymous nominal surface (noun 疲れ) until the final position.
        std::unordered_set<std::wstring> seen;
        std::erase_if(paths, [&seen](const Path& path) {
            const bool predicate_stem =
                (path.last_pos == kPosVerb || path.last_pos == kPosAdjective) &&
                (HasForm(path.last_forms, kFormContinuative) ||
                 HasForm(path.last_forms, kFormIrrealis));
            const unsigned state =
                (predicate_stem ? 1U : 0U) | (path.honorific_stem ? 2U : 0U);
            std::wstring key = path.text;
            if (state != 0U) {
                key.push_back(static_cast<wchar_t>(L'\x1c' + state));
            }
            return !seen.insert(std::move(key)).second;
        });
    }
    std::vector<Path> baseline;
    std::vector<Path> lexical_expansion;
    baseline.reserve(paths.size());
    lexical_expansion.reserve(kLexicalExpansionReservePaths);
    for (Path& path : paths) {
        (path.uses_lexical_expansion ? lexical_expansion : baseline)
            .push_back(std::move(path));
    }
    RetainWithStructuralDiversityReserve(baseline, beam_width);
    RetainWithDiversityReserve(
        lexical_expansion,
        kLexicalExpansionReservePaths);
    paths = std::move(baseline);
    for (Path& path : lexical_expansion) {
        paths.push_back(std::move(path));
    }
    std::ranges::sort(paths, [](const Path& left, const Path& right) {
        if (left.score != right.score) {
            return left.score < right.score;
        }
        return left.text < right.text;
    });
}

[[nodiscard]] std::unordered_map<std::wstring, std::int64_t> KanaCorrectionReadings(
    std::wstring_view reading) {
    const std::wstring input(reading);
    std::unordered_map<std::wstring, std::int64_t> spellings;
    const auto add = [&](std::wstring spelling, std::int64_t penalty) {
        if (spelling == input || spelling.size() > kMaximumSegmentLength) return;
        const auto [iterator, inserted] = spellings.try_emplace(std::move(spelling), penalty);
        if (!inserted) iterator->second = (std::min)(iterator->second, penalty);
    };
    constexpr std::wstring_view similar_kana[] = {
        L"ぁあ", L"ぃい", L"ぅう", L"ぇえ", L"ぉお", L"ゃや", L"ゅゆ", L"ょよ",
        L"っつ", L"ゎわ", L"かが", L"きぎ", L"くぐ", L"けげ", L"こご",
        L"さざ", L"しじ", L"すず", L"せぜ", L"そぞ", L"ただ", L"ちぢ",
        L"つづ", L"てで", L"とど", L"はばぱ", L"ひびぴ", L"ふぶぷ",
        L"へべぺ", L"ほぼぽ", L"うゔ"};
    for (std::size_t position = 0; position < input.size(); ++position) {
        auto spelling = input;
        spelling.erase(position, 1);
        add(std::move(spelling), 9000);
        if (position + 1 < input.size()) {
            spelling = input;
            std::swap(spelling[position], spelling[position + 1]);
            add(std::move(spelling), 6000);
        }
    }
    // Hiragana plus the long-vowel mark. At most 4,311 variants at length 24.
    for (wchar_t character = L'ぁ'; character <= L'゗'; ++character) {
        const wchar_t kana = character == L'゗' ? L'ー' : character;
        for (std::size_t position = 0; position <= input.size(); ++position) {
            auto spelling = input;
            spelling.insert(position, 1, kana);
            add(std::move(spelling), 9000);
            if (position == input.size() || input[position] == kana) continue;
            const bool similar = std::ranges::any_of(similar_kana, [&](std::wstring_view group) {
                return group.find(input[position]) != std::wstring_view::npos &&
                       group.find(kana) != std::wstring_view::npos;
            });
            spelling = input;
            spelling[position] = kana;
            add(std::move(spelling), similar ? 4000 : 12000);
        }
    }

    return spellings;
}

}  // namespace

KanaKanjiConverter::KanaKanjiConverter(std::span<const std::byte> data) {
    (void)Reset(data);
}

bool KanaKanjiConverter::Reset(std::span<const std::byte> data) {
    {
        const std::scoped_lock lock(cache_mutex_);
        lookup_cache_.clear();
        beam_cache_.clear();
        clause_cache_.clear();
        prediction_cache_.clear();
        continuation_cache_.clear();
        correction_cache_.clear();
        romaji_correction_cache_.clear();
        corrected_prediction_cache_.clear();
    }
    data_ = data.data();
    size_ = data.size();
    group_count_ = 0;
    dictionary_version_ = 0;
    dictionary_header_size_ = 0;
    connection_offset_ = 0;
    connection_class_count_ = 0;
    bos_context_class_ = kNoContext;
    if (!Validate()) {
        data_ = nullptr;
        size_ = 0;
        return false;
    }
    if (!ReadValue(data_, size_, 8, dictionary_version_) ||
        !ReadValue(data_, size_, 12, group_count_)) {
        data_ = nullptr;
        size_ = 0;
        return false;
    }
    dictionary_header_size_ =
        dictionary_version_ == kFormatVersion ? kHeaderSize : kLegacyHeaderSize;
    if (dictionary_version_ == kFormatVersion &&
        (!ReadValue(data_, size_, 16, connection_offset_) ||
         !ReadValue(data_, size_, 20, connection_class_count_) ||
         !ReadValue(data_, size_, 22, bos_context_class_))) {
        data_ = nullptr;
        size_ = 0;
        return false;
    }
    return true;
}

bool KanaKanjiConverter::ResetLanguageModel(std::span<const std::byte> data) {
    {
        const std::scoped_lock lock(cache_mutex_);
        language_model_cache_.clear();
        beam_cache_.clear();
        clause_cache_.clear();
        continuation_cache_.clear();
        correction_cache_.clear();
        romaji_correction_cache_.clear();
        corrected_prediction_cache_.clear();
    }
    language_model_data_ = data.data();
    language_model_size_ = data.size();
    language_model_version_ = 0;
    language_model_bow_scale_ = 100;
    unigram_count_ = 0;
    bigram_count_ = 0;
    trigram_count_ = 0;
    phrase_count_ = 0;
    std::uint32_t version = 0;
    std::uint32_t extra = 0;
    if (!ValidateLanguageModel() ||
        !ReadValue(language_model_data_, language_model_size_, 8, version) ||
        !ReadValue(language_model_data_, language_model_size_, 12, unigram_count_) ||
        !ReadValue(language_model_data_, language_model_size_, 16, bigram_count_) ||
        !ReadValue(language_model_data_, language_model_size_, 20, trigram_count_) ||
        !ReadValue(language_model_data_, language_model_size_, 24, extra)) {
        language_model_data_ = nullptr;
        language_model_size_ = 0;
        language_model_version_ = 0;
        language_model_bow_scale_ = 100;
        unigram_count_ = 0;
        bigram_count_ = 0;
        trigram_count_ = 0;
        phrase_count_ = 0;
        return false;
    }
    language_model_version_ = version;
    if (version == kPhraseLanguageModelVersion) {
        phrase_count_ = extra;
    } else if (version == kBackoffLanguageModelVersion) {
        language_model_bow_scale_ = extra;
    }
    return true;
}

bool KanaKanjiConverter::ResetReranker(std::span<const std::byte> data) {
    {
        const std::scoped_lock lock(cache_mutex_);
        clause_cache_.clear();
    }
    reranker_data_ = data.data();
    reranker_size_ = data.size();
    reranker_weights_.fill(0);
    if (!ValidateReranker()) {
        reranker_data_ = nullptr;
        reranker_size_ = 0;
        return false;
    }
    for (std::size_t index = 0; index < reranker_weights_.size(); ++index) {
        if (!ReadValue(
                reranker_data_, reranker_size_,
                kRerankerHeaderSize + index * sizeof(std::int16_t),
                reranker_weights_[index])) {
            reranker_data_ = nullptr;
            reranker_size_ = 0;
            reranker_weights_.fill(0);
            return false;
        }
    }
    return true;
}

bool KanaKanjiConverter::ResetNeuralReranker(std::span<const std::byte> data) {
    {
        const std::scoped_lock lock(cache_mutex_);
        clause_cache_.clear();
    }
    neural_reranker_ready_ = false;
    neural_reranker_version_ = 0;
    neural_numeric_count_ = 0;
    neural_hash_dimension_ = 0;
    neural_hidden_size_ = 0;
    neural_first_scale_ = 0.0F;
    neural_output_scale_ = 0.0F;
    neural_base_scale_ = 0.0F;
    neural_gate_minimum_gain_ = 0.0F;
    neural_gate_maximum_penalty_ = 0.0F;
    neural_gate_flags_ = 0;
    neural_numerical_mean_.fill(0.0F);
    neural_numerical_std_.fill(0.0F);
    neural_linear_weights_.fill(0.0F);
    neural_first_weights_.fill(0);
    neural_first_bias_.fill(0.0F);
    neural_output_weights_.fill(0);
    neural_v7_numerical_mean_.clear();
    neural_v7_numerical_std_.clear();
    neural_v7_first_weights_.clear();
    neural_v7_first_bias_.clear();
    neural_v7_output_weights_.clear();
    neural_gate_mean_.fill(0.0F);
    neural_gate_std_.fill(1.0F);
    neural_gate_weights_.fill(0.0F);
    neural_gate_bias_ = 0.0F;
    neural_gate_threshold_ = 0.0F;

    if (data.size() < kLegacyNeuralRerankerMagic.size()) return false;
    const bool legacy_magic = std::memcmp(
        data.data(), kLegacyNeuralRerankerMagic.data(), kLegacyNeuralRerankerMagic.size()) == 0;
    const bool context_magic = std::memcmp(
        data.data(),
        kContextNeuralRerankerMagic.data(),
        kContextNeuralRerankerMagic.size()) == 0;
    const bool learned_magic = std::memcmp(
        data.data(), kNeuralRerankerMagic.data(), kNeuralRerankerMagic.size()) == 0;
    const bool structural_magic = std::memcmp(
        data.data(),
        kStructuralNeuralRerankerMagic.data(),
        kStructuralNeuralRerankerMagic.size()) == 0;
    const bool space_optimized_magic = std::memcmp(
        data.data(),
        kSpaceOptimizedNeuralRerankerMagic.data(),
        kSpaceOptimizedNeuralRerankerMagic.size()) == 0;
    const bool multi_domain_magic = std::memcmp(
        data.data(),
        kMultiDomainNeuralRerankerMagic.data(),
        kMultiDomainNeuralRerankerMagic.size()) == 0;
    if (!legacy_magic && !context_magic && !learned_magic && !structural_magic &&
        !space_optimized_magic && !multi_domain_magic) {
        return false;
    }
    std::uint32_t version = 0;
    std::uint32_t numeric_count = 0;
    std::uint32_t hash_dimension = 0;
    std::uint32_t hidden_size = 0;
    if (!ReadValue(data.data(), data.size(), 8, version) ||
        !ReadValue(data.data(), data.size(), 12, numeric_count) ||
        !ReadValue(data.data(), data.size(), 16, hash_dimension) ||
        !ReadValue(data.data(), data.size(), 20, hidden_size) ||
        !ReadValue(data.data(), data.size(), 24, neural_first_scale_) ||
        !ReadValue(data.data(), data.size(), 28, neural_output_scale_) ||
        !ReadValue(data.data(), data.size(), 32, neural_base_scale_) ||
        !ReadValue(data.data(), data.size(), 36, neural_gate_minimum_gain_) ||
        !ReadValue(data.data(), data.size(), 40, neural_gate_maximum_penalty_) ||
        !ReadValue(data.data(), data.size(), 44, neural_gate_flags_) ||
        !std::isfinite(neural_first_scale_) || neural_first_scale_ <= 0.0F ||
        !std::isfinite(neural_output_scale_) || neural_output_scale_ <= 0.0F ||
        !std::isfinite(neural_base_scale_) || neural_base_scale_ <= 0.0F ||
        !std::isfinite(neural_gate_minimum_gain_) || neural_gate_minimum_gain_ < 0.0F ||
        !std::isfinite(neural_gate_maximum_penalty_) ||
        neural_gate_maximum_penalty_ < 0.0F ||
        (neural_gate_flags_ & ~kNeuralKnownGateFlags) != 0) {
        return false;
    }

    const auto read_float_array = [&data](std::size_t offset, auto& values) {
        for (std::size_t index = 0; index < values.size(); ++index) {
            if (!ReadValue(
                    data.data(), data.size(), offset + index * sizeof(float), values[index]) ||
                !std::isfinite(values[index])) {
                return false;
            }
        }
        return true;
    };

    if (multi_domain_magic) {
        if (version != kMultiDomainNeuralRerankerVersion ||
            numeric_count != kNeuralV7NumericFeatureCount ||
            hash_dimension < 64 || hash_dimension > 2048 ||
            hidden_size < 8 || hidden_size > 256 ||
            (neural_gate_flags_ & kNeuralGateLearnedCandidateGroup) == 0 ||
            (neural_gate_flags_ & kNeuralGateProtectWinnerAndRerankTail) == 0) {
            return false;
        }
        const std::size_t input_size =
            static_cast<std::size_t>(numeric_count) + static_cast<std::size_t>(hash_dimension);
        const std::size_t mean_offset = kNeuralRerankerHeaderSize;
        const std::size_t std_offset = mean_offset + numeric_count * sizeof(float);
        const std::size_t linear_offset = std_offset + numeric_count * sizeof(float);
        const std::size_t first_weight_offset =
            linear_offset + kRerankerFeatureCount * sizeof(float);
        const std::size_t first_bias_offset = first_weight_offset + input_size * hidden_size;
        const std::size_t output_weight_offset =
            first_bias_offset + hidden_size * sizeof(float);
        const std::size_t gate_mean_offset = output_weight_offset + hidden_size;
        const std::size_t gate_std_offset =
            gate_mean_offset + kNeuralGateFeatureCount * sizeof(float);
        const std::size_t gate_weight_offset =
            gate_std_offset + kNeuralGateFeatureCount * sizeof(float);
        const std::size_t gate_bias_offset =
            gate_weight_offset + kNeuralGateFeatureCount * sizeof(float);
        const std::size_t gate_threshold_offset = gate_bias_offset + sizeof(float);
        const std::size_t expected_size = gate_threshold_offset + sizeof(float);
        if (data.size() != expected_size) {
            return false;
        }
        neural_v7_numerical_mean_.resize(numeric_count);
        neural_v7_numerical_std_.resize(numeric_count);
        neural_v7_first_weights_.resize(input_size * hidden_size);
        neural_v7_first_bias_.resize(hidden_size);
        neural_v7_output_weights_.resize(hidden_size);
        if (!read_float_array(mean_offset, neural_v7_numerical_mean_) ||
            !read_float_array(std_offset, neural_v7_numerical_std_) ||
            !read_float_array(linear_offset, neural_linear_weights_) ||
            !read_float_array(first_bias_offset, neural_v7_first_bias_) ||
            !read_float_array(gate_mean_offset, neural_gate_mean_) ||
            !read_float_array(gate_std_offset, neural_gate_std_) ||
            !read_float_array(gate_weight_offset, neural_gate_weights_) ||
            !ReadValue(data.data(), data.size(), gate_bias_offset, neural_gate_bias_) ||
            !ReadValue(
                data.data(), data.size(), gate_threshold_offset, neural_gate_threshold_) ||
            !std::isfinite(neural_gate_bias_) ||
            !std::isfinite(neural_gate_threshold_) ||
            std::ranges::any_of(
                neural_v7_numerical_std_, [](float value) { return value <= 0.0F; }) ||
            std::ranges::any_of(
                neural_gate_std_, [](float value) { return value <= 0.0F; })) {
            neural_v7_numerical_mean_.clear();
            neural_v7_numerical_std_.clear();
            neural_v7_first_weights_.clear();
            neural_v7_first_bias_.clear();
            neural_v7_output_weights_.clear();
            return false;
        }
        std::memcpy(
            neural_v7_first_weights_.data(),
            data.data() + first_weight_offset,
            neural_v7_first_weights_.size());
        std::memcpy(
            neural_v7_output_weights_.data(),
            data.data() + output_weight_offset,
            neural_v7_output_weights_.size());
        neural_numeric_count_ = numeric_count;
        neural_hash_dimension_ = hash_dimension;
        neural_hidden_size_ = hidden_size;
        neural_reranker_version_ = version;
        neural_reranker_ready_ = true;
        return true;
    }

    if (!((legacy_magic && version == kLegacyNeuralRerankerVersion &&
           data.size() == kContextNeuralRerankerSize) ||
          (context_magic && version == kContextNeuralRerankerVersion &&
           data.size() == kContextNeuralRerankerSize) ||
          (learned_magic && version == kNeuralRerankerVersion &&
           data.size() == kNeuralRerankerSize) ||
          (structural_magic && version == kStructuralNeuralRerankerVersion &&
           data.size() == kNeuralRerankerSize) ||
          (space_optimized_magic && version == kSpaceOptimizedNeuralRerankerVersion &&
           data.size() == kNeuralRerankerSize)) ||
        numeric_count != kNeuralNumericFeatureCount ||
        hash_dimension != kNeuralHashDimension || hidden_size != kNeuralHiddenSize ||
        (version < kNeuralRerankerVersion &&
         (neural_gate_flags_ & kNeuralGateLearnedCandidateGroup) != 0) ||
        (version >= kNeuralRerankerVersion &&
         (neural_gate_flags_ & kNeuralGateLearnedCandidateGroup) == 0) ||
        (version < kSpaceOptimizedNeuralRerankerVersion &&
         (neural_gate_flags_ & kNeuralGateProtectWinnerAndRerankTail) != 0) ||
        (version >= kSpaceOptimizedNeuralRerankerVersion &&
         (neural_gate_flags_ & kNeuralGateProtectWinnerAndRerankTail) == 0)) {
        return false;
    }

    if (!read_float_array(kNeuralMeanOffset, neural_numerical_mean_) ||
        !read_float_array(kNeuralStdOffset, neural_numerical_std_) ||
        !read_float_array(kNeuralLinearOffset, neural_linear_weights_) ||
        !read_float_array(kNeuralFirstBiasOffset, neural_first_bias_) ||
        (version >= kNeuralRerankerVersion &&
         (!read_float_array(kNeuralGateMeanOffset, neural_gate_mean_) ||
          !read_float_array(kNeuralGateStdOffset, neural_gate_std_) ||
          !read_float_array(kNeuralGateWeightOffset, neural_gate_weights_) ||
          !ReadValue(
              data.data(), data.size(), kNeuralGateBiasOffset, neural_gate_bias_) ||
          !ReadValue(
              data.data(), data.size(), kNeuralGateThresholdOffset,
              neural_gate_threshold_) ||
          !std::isfinite(neural_gate_bias_) ||
          !std::isfinite(neural_gate_threshold_)))) {
        return false;
    }
    if (std::ranges::any_of(
            neural_numerical_std_, [](float value) { return value <= 0.0F; }) ||
        (version >= kNeuralRerankerVersion &&
         std::ranges::any_of(
             neural_gate_std_, [](float value) { return value <= 0.0F; }))) {
        return false;
    }
    std::memcpy(
        neural_first_weights_.data(),
        data.data() + kNeuralFirstWeightOffset,
        neural_first_weights_.size());
    std::memcpy(
        neural_output_weights_.data(),
        data.data() + kNeuralOutputWeightOffset,
        neural_output_weights_.size());
    neural_numeric_count_ = numeric_count;
    neural_hash_dimension_ = hash_dimension;
    neural_hidden_size_ = hidden_size;
    neural_reranker_version_ = version;
    neural_reranker_ready_ = true;
    return true;
}

bool KanaKanjiConverter::IsReady() const noexcept {
    return data_ != nullptr && group_count_ != 0;
}

bool KanaKanjiConverter::HasLanguageModel() const noexcept {
    return language_model_data_ != nullptr && unigram_count_ != 0;
}

bool KanaKanjiConverter::HasReranker() const noexcept {
    return reranker_data_ != nullptr && reranker_size_ >=
        kRerankerHeaderSize + kRerankerFeatureCount * sizeof(std::int16_t);
}

bool KanaKanjiConverter::HasNeuralReranker() const noexcept {
    return neural_reranker_ready_;
}

bool KanaKanjiConverter::ResetTransformerReranker(std::span<const std::byte> data) {
    const bool ok = transformer_reranker_.Reset(data);
    ClearCaches();
    return ok;
}

bool KanaKanjiConverter::HasTransformerReranker() const noexcept {
    return transformer_reranker_.IsReady();
}

struct KanaKanjiConverter::TopicEmbeddingTable final {
    static constexpr std::size_t kDim = 32;

    struct TopicContext final {
        std::array<float, kDim> sum{};
        std::vector<std::uint32_t> source_ids;
        int count = 0;
        int from_preceding = 0;
    };

    std::uint32_t vocab_size = 0;
    std::vector<std::byte> storage;
    const std::uint32_t* offsets = nullptr;
    const wchar_t* pool = nullptr;
    const std::int8_t* embeddings = nullptr;

    [[nodiscard]] bool Ready() const noexcept {
        return vocab_size > 0 && offsets != nullptr && pool != nullptr && embeddings != nullptr;
    }

    [[nodiscard]] std::wstring_view WordAt(std::uint32_t id) const noexcept {
        const std::uint32_t start = offsets[id];
        const std::uint32_t end = offsets[id + 1];
        return std::wstring_view(pool + start, end - start);
    }

    [[nodiscard]] const std::int8_t* VecAt(std::uint32_t id) const noexcept {
        return embeddings + static_cast<std::size_t>(id) * kDim;
    }

    [[nodiscard]] std::optional<std::uint32_t> FindWord(std::wstring_view word) const noexcept {
        if (!Ready() || word.empty()) return std::nullopt;
        std::uint32_t lo = 0;
        std::uint32_t hi = vocab_size;
        while (lo < hi) {
            const std::uint32_t mid = lo + (hi - lo) / 2;
            const int cmp = WordAt(mid).compare(word);
            if (cmp == 0) return mid;
            if (cmp < 0) {
                lo = mid + 1;
            } else {
                hi = mid;
            }
        }
        return std::nullopt;
    }

    [[nodiscard]] TopicContext ExtractContext(
        std::wstring_view preceding_context,
        std::wstring_view pass1_text) const {
        TopicContext ctx;
        if (!Ready()) return ctx;
        auto scan = [&](std::wstring_view text, bool is_preceding) {
            std::size_t i = 0;
            while (i < text.size()) {
                std::size_t best_len = 0;
                std::uint32_t best_id = 0;
                const std::size_t max_len =
                    (std::min)(static_cast<std::size_t>(12), text.size() - i);
                for (std::size_t len = max_len; len >= 1; --len) {
                    if (auto id = FindWord(text.substr(i, len)); id.has_value()) {
                        best_len = len;
                        best_id = *id;
                        break;
                    }
                }
                if (best_len > 0) {
                    if (std::ranges::find(ctx.source_ids, best_id) == ctx.source_ids.end()) {
                        ctx.source_ids.push_back(best_id);
                        const std::int8_t* v = VecAt(best_id);
                        const float scale = is_preceding ? 1.25f : 1.0f;
                        for (std::size_t d = 0; d < kDim; ++d) {
                            ctx.sum[d] += static_cast<float>(v[d]) * (scale / 127.0f);
                        }
                        ++ctx.count;
                        if (is_preceding) ++ctx.from_preceding;
                    }
                    i += best_len;
                } else {
                    ++i;
                }
            }
        };
        if (!preceding_context.empty()) {
            const std::size_t tail =
                (std::min)(preceding_context.size(), static_cast<std::size_t>(80));
            scan(preceding_context.substr(preceding_context.size() - tail), true);
        }
        if (!pass1_text.empty()) {
            scan(pass1_text, false);
        }
        return ctx;
    }

    [[nodiscard]] std::int64_t CostAdjustment(
        const TopicContext& ctx, std::wstring_view word, float weight) const noexcept {
        if (!Ready() || ctx.count == 0 || weight <= 0.0F) return 0;
        const auto id_opt = FindWord(word);
        if (!id_opt.has_value()) return 0;
        const std::uint32_t id = *id_opt;
        const bool in_src = std::ranges::find(ctx.source_ids, id) != ctx.source_ids.end();
        if (ctx.count - (in_src ? 1 : 0) <= 0) return 0;

        const std::int8_t* v = VecAt(id);
        float dot = 0.0F;
        float norm_sq = 0.0F;
        for (std::size_t d = 0; d < kDim; ++d) {
            const float vd = static_cast<float>(v[d]) / 127.0F;
            const float od = ctx.sum[d] - (in_src ? vd : 0.0F);
            dot += od * vd;
            norm_sq += od * od;
        }
        if (norm_sq < 1e-6F) return 0;
        const float sim = (std::clamp)(dot / std::sqrt(norm_sq), -0.30F, 0.85F);
        return -static_cast<std::int64_t>(std::llround(sim * weight));
    }
};

bool KanaKanjiConverter::ResetTopicEmbeddings(std::span<const std::byte> data) {
    topic_embeddings_.reset();
    ClearCaches();
    constexpr std::size_t kHeaderBytes = 8 + 16;
    if (data.size() < kHeaderBytes || std::memcmp(data.data(), "CMTE0001", 8) != 0) {
        return false;
    }
    std::uint32_t header[4]{};
    std::memcpy(header, data.data() + 8, sizeof(header));
    if (header[0] != 1 || header[1] == 0 || header[2] != TopicEmbeddingTable::kDim) {
        return false;
    }
    const std::size_t vocab = header[1];
    const std::size_t offsets_bytes = (vocab + 1) * sizeof(std::uint32_t);
    if (data.size() < kHeaderBytes + offsets_bytes) {
        return false;
    }
    const auto* offsets =
        reinterpret_cast<const std::uint32_t*>(data.data() + kHeaderBytes);
    const std::size_t pool_chars = offsets[vocab];
    const std::size_t pool_bytes = pool_chars * sizeof(wchar_t);
    const std::size_t emb_bytes = vocab * TopicEmbeddingTable::kDim;
    if (data.size() < kHeaderBytes + offsets_bytes + pool_bytes + emb_bytes) {
        return false;
    }
    auto table = std::make_shared<TopicEmbeddingTable>();
    table->storage.assign(data.begin(), data.end());
    const std::byte* base = table->storage.data();
    table->vocab_size = header[1];
    table->offsets = reinterpret_cast<const std::uint32_t*>(base + kHeaderBytes);
    table->pool = reinterpret_cast<const wchar_t*>(base + kHeaderBytes + offsets_bytes);
    table->embeddings = reinterpret_cast<const std::int8_t*>(
        base + kHeaderBytes + offsets_bytes + pool_bytes);
    topic_embeddings_ = std::move(table);
    return true;
}

bool KanaKanjiConverter::HasTopicEmbeddings() const noexcept {
    return topic_embeddings_ != nullptr && topic_embeddings_->Ready();
}

void KanaKanjiConverter::SetTopicWeight(float weight) noexcept {
    topic_weight_ = weight;
    ClearCaches();
}

void KanaKanjiConverter::SetTransformerBlendAlpha(float alpha) noexcept {
    transformer_blend_override_ = alpha;
    ClearCaches();
}

bool KanaKanjiConverter::HasConnectionCosts() const noexcept {
    return IsReady() && dictionary_version_ == kFormatVersion &&
           connection_class_count_ != 0 && bos_context_class_ < connection_class_count_;
}

void KanaKanjiConverter::PromoteLiteralKatakana(
    std::wstring_view reading, std::vector<ConversionCandidate>& candidates, int rank) {
    if (candidates.empty() || (rank != 2 && rank != 3)) return;
    bool has_hiragana = false;
    for (const wchar_t ch : reading) {
        if ((ch >= L'a' && ch <= L'z') || (ch >= L'A' && ch <= L'Z')) return;
        has_hiragana |= ch >= L'ぁ' && ch <= L'ゖ';
    }
    if (!has_hiragana) return;
    const std::wstring text = HiraganaToKatakana(reading);
    auto found = std::ranges::find(candidates, text, &ConversionCandidate::text);
    const std::size_t position = (std::min)(static_cast<std::size_t>(rank - 1), candidates.size());
    if (found != candidates.end()) {
        if (static_cast<std::size_t>(found - candidates.begin()) > position) {
            std::rotate(candidates.begin() + position, found, std::next(found));
        } else {
            return;
        }
    } else {
        ConversionCandidate literal;
        literal.text = text;
        literal.ui_flags = kCandidateUiKana;
        candidates.insert(candidates.begin() + position, std::move(literal));
    }
    // Keep a prediction/correction already on the eight-item page reachable.
    // Move a lower ordinary candidate to the next page instead of dropping it.
    constexpr std::size_t page_size = 8;
    constexpr auto reserved = kCandidateUiPrediction | kCandidateUiCorrection | kCandidateUiProperNoun;
    if (candidates.size() > page_size && (candidates[page_size].ui_flags & reserved) != 0) {
        for (std::size_t index = page_size - 1; index > position; --index) {
            if ((candidates[index].ui_flags & (reserved | kCandidateUiLearned)) == 0) {
                std::rotate(candidates.begin() + index, candidates.begin() + index + 1,
                            candidates.begin() + page_size + 1);
                break;
            }
        }
    }
}

void KanaKanjiConverter::AppendKatakanaOrthographicVariants(
    std::wstring_view reading,
    std::vector<ConversionCandidate>& candidates) const {
    if (!IsReady() || reading.size() < 2 || candidates.empty()) {
        return;
    }
    struct Span final {
        std::size_t reading_start = 0;
        std::size_t reading_length = 0;
        bool proper_name = false;
        std::vector<std::wstring> source_surfaces;
    };
    std::vector<Span> spans;
    const auto has_nearby_right_boundary = [reading](std::size_t end) {
        const std::size_t maximum_skip = (std::min)(
            kMaximumKatakanaBoundaryLookahead,
            reading.size() - end);
        for (std::size_t skip = 0; skip <= maximum_skip; ++skip) {
            const std::wstring_view suffix = reading.substr(end + skip);
            if (suffix.empty() || StartsWithParticle(suffix)) {
                return true;
            }
        }
        return false;
    };
    for (std::size_t start = 0; start + 2 <= reading.size(); ++start) {
        const std::size_t maximum_length = (std::min)(
            reading.size() - start,
            kMaximumKatakanaSpanLength);
        for (std::size_t length = maximum_length; length >= 2; --length) {
            if (!has_nearby_right_boundary(start + length)) {
                continue;
            }
            const std::wstring_view span_reading = reading.substr(start, length);
            if (!std::ranges::all_of(span_reading, [](wchar_t character) {
                    return (character >= L'ぁ' && character <= L'ゖ') ||
                           character == L'ー';
                })) {
                continue;
            }
            const auto entries = Lookup(span_reading);
            const bool has_proper_name = std::ranges::any_of(
                entries,
                [](const DictionaryCandidate& entry) {
                    return entry.pos == kPosProperNoun;
                });
            const bool has_katakana_surface = std::ranges::any_of(
                entries,
                [](const DictionaryCandidate& entry) {
                    const std::uint8_t scripts = SurfaceScriptMask(entry.text);
                    return (scripts & 0x04) != 0 && (scripts & 0x01) == 0;
                });
            const std::wstring_view suffix = reading.substr(start + length);
            if ((!has_proper_name && !has_katakana_surface) ||
                (has_proper_name && !has_katakana_surface &&
                 !suffix.empty() && !StartsWithParticle(suffix))) {
                continue;
            }
            Span span{
                start,
                length,
                has_proper_name,
                {std::wstring(span_reading)}};
            for (const DictionaryCandidate& entry : entries) {
                if (std::ranges::find(span.source_surfaces, entry.text) ==
                    span.source_surfaces.end()) {
                    span.source_surfaces.push_back(entry.text);
                }
            }
            spans.push_back(std::move(span));
        }
    }
    if (spans.empty()) {
        return;
    }

    for (ConversionCandidate& candidate : candidates) {
        for (const Span& span : spans) {
            if (candidate.text.find(HiraganaToKatakana(
                    reading.substr(span.reading_start, span.reading_length))) !=
                std::wstring::npos) {
                candidate.ui_flags &=
                    ~static_cast<std::uint32_t>(kCandidateUiKana);
                candidate.ui_flags |= kCandidateUiOrthographicVariant;
                break;
            }
        }
    }

    std::unordered_set<std::wstring> seen;
    seen.reserve(candidates.size() + kMaximumKatakanaOrthographicVariants);
    for (const ConversionCandidate& candidate : candidates) {
        seen.insert(candidate.text);
    }
    const std::size_t original_count = candidates.size();
    std::vector<std::size_t> source_indices;
    source_indices.reserve(original_count);
    source_indices.push_back(0);
    const auto fallback = std::ranges::find(
        candidates.begin(),
        candidates.begin() + static_cast<std::ptrdiff_t>(original_count),
        reading,
        &ConversionCandidate::text);
    const std::size_t fallback_index =
        fallback != candidates.begin() + static_cast<std::ptrdiff_t>(original_count)
            ? static_cast<std::size_t>(fallback - candidates.begin())
            : original_count;
    if (original_count > 1 && fallback_index != 1) {
        source_indices.push_back(1);
    }
    if (fallback_index < original_count && fallback_index != 0) {
        source_indices.push_back(fallback_index);
    }
    for (std::size_t index = 1; index < original_count; ++index) {
        if (index == 1 && fallback_index != 1) continue;
        if (index == fallback_index) continue;
        source_indices.push_back(index);
    }
    std::size_t added = 0;
    for (const std::size_t candidate_index : source_indices) {
        if (added >= kMaximumKatakanaOrthographicVariants) {
            break;
        }
        const ConversionCandidate source = candidates[candidate_index];
        if (HasCandidateUiFlag(
                source.ui_flags,
                kCandidateUiOrthographicVariant)) {
            continue;
        }
        struct Replacement final {
            std::size_t reading_start = 0;
            std::size_t reading_length = 0;
            std::size_t surface_start = 0;
            std::size_t surface_length = 0;
        };
        std::vector<Replacement> matches;
        for (const Span& span : spans) {
            for (const std::wstring& surface : span.source_surfaces) {
                std::size_t position = source.text.find(surface);
                while (position != std::wstring::npos) {
                    matches.push_back({
                        span.reading_start,
                        span.reading_length,
                        position,
                        surface.size()});
                    position = source.text.find(surface, position + 1);
                }
            }
            if (span.proper_name && span.reading_start == 0 &&
                source.text.size() >= span.reading_length &&
                (source.text.size() == span.reading_length ||
                 StartsWithParticle(std::wstring_view(source.text).substr(
                     span.reading_length))) &&
                std::ranges::any_of(
                    span.source_surfaces,
                    [&span](const std::wstring& surface) {
                        return surface.size() == span.reading_length;
                    })) {
                matches.push_back({
                    span.reading_start,
                    span.reading_length,
                    0,
                    span.reading_length});
            }
        }
        std::ranges::sort(matches, [](const Replacement& left, const Replacement& right) {
            if (left.reading_start != right.reading_start) {
                return left.reading_start < right.reading_start;
            }
            if (left.reading_length != right.reading_length) {
                return left.reading_length > right.reading_length;
            }
            if (left.surface_start != right.surface_start) {
                return left.surface_start < right.surface_start;
            }
            return left.surface_length > right.surface_length;
        });
        std::vector<Replacement> selected;
        std::size_t reading_cursor = 0;
        std::size_t surface_cursor = 0;
        for (const Replacement& match : matches) {
            if (match.reading_start < reading_cursor ||
                match.surface_start < surface_cursor) {
                continue;
            }
            const std::wstring katakana = HiraganaToKatakana(
                reading.substr(match.reading_start, match.reading_length));
            if (std::wstring_view(source.text).substr(
                    match.surface_start,
                    match.surface_length) == katakana) {
                continue;
            }
            selected.push_back(match);
            reading_cursor = match.reading_start + match.reading_length;
            surface_cursor = match.surface_start + match.surface_length;
        }
        if (selected.empty()) {
            continue;
        }
        const auto append_variant = [&](std::span<const Replacement> replacements) {
            if (added >= kMaximumKatakanaOrthographicVariants) {
                return;
            }
            std::wstring text;
            std::size_t copied = 0;
            for (const Replacement& replacement : replacements) {
                text.append(std::wstring_view(source.text).substr(
                    copied,
                    replacement.surface_start - copied));
                text.append(HiraganaToKatakana(reading.substr(
                    replacement.reading_start,
                    replacement.reading_length)));
                copied = replacement.surface_start + replacement.surface_length;
            }
            text.append(std::wstring_view(source.text).substr(copied));
            if (text == source.text || !seen.insert(text).second) {
                return;
            }
            ConversionCandidate variant = source;
            variant.text = std::move(text);
            variant.ui_flags &= ~static_cast<std::uint32_t>(kCandidateUiKana);
            variant.ui_flags |= kCandidateUiOrthographicVariant;
            candidates.push_back(std::move(variant));
            ++added;
        };
        for (const Replacement& replacement : selected) {
            append_variant(std::span(&replacement, 1));
        }
        if (selected.size() > 1) {
            append_variant(selected);
        }
    }
}

// Completed beams of a recent Convert call. beams[p] for p < reading.size() is
// the pruned set of paths covering reading[0, p); it depends only on that
// prefix, the preceding context and the length band's search limits. The
// final position is not kept: there "this word ends the reading" applied.
struct KanaKanjiConverter::BeamCacheEntry final {
    std::wstring reading;
    std::wstring context;
    std::size_t beam_width = 0;
    std::size_t candidate_limit = 0;
    std::vector<std::vector<Path>> beams;
};

namespace {
constexpr std::size_t kBeamCacheEntries = 6;
}  // namespace

std::vector<ConversionCandidate> KanaKanjiConverter::Convert(
    std::wstring_view reading,
    std::wstring_view preceding_context,
    std::size_t maximum_ordinary_candidates,
    std::size_t short_reading_beam_width) const {
    if (std::vector<ConversionCandidate> symbols = QuoteCandidates(reading); !symbols.empty()) {
        return symbols;
    }
    std::vector<ConversionCandidate> results;
    std::vector<ConversionCandidate> single_kanji_candidates;
    std::vector<ConversionCandidate> lexical_expansion_candidates;
    if (reading.empty()) {
        return results;
    }
    if (maximum_ordinary_candidates == 0) {
        return results;
    }
    maximum_ordinary_candidates =
        (std::min)(maximum_ordinary_candidates, kMaximumAuditCandidates);

    const ContextSeed context_seed = BuildContextSeed(preceding_context, this);
    const bool continues_context = ContinuesContext(preceding_context);

    const auto exact_entries = Lookup(reading);
    const bool topic_enabled = HasTopicEmbeddings() && topic_weight_ > 0.0F;
    const bool use_exact_topic =
        topic_enabled && !preceding_context.empty() && !exact_entries.empty();
    const TopicEmbeddingTable::TopicContext exact_topic_ctx =
        use_exact_topic ? topic_embeddings_->ExtractContext(preceding_context, {})
                        : TopicEmbeddingTable::TopicContext{};
    for (std::size_t entry_index = 0; entry_index < exact_entries.size(); ++entry_index) {
        const DictionaryCandidate& candidate = exact_entries[entry_index];
        const std::int64_t connection =
            ConnectionCost(
                continues_context ? kNoContext : bos_context_class_,
                candidate.left_context) +
            ConnectionCost(candidate.right_context, bos_context_class_);
        // Reward observed frequency relative to an unseen word. Whole compounds
        // can be absent from the tokenized corpus, so absence alone must not
        // demote an exact dictionary entry against a segmented homophone.
        const std::int64_t frequency_baseline = HasLanguageModel() ? kUnknownUnigramAdjustment : 0;
        const std::int64_t exact_topic_cost =
            (use_exact_topic && exact_topic_ctx.from_preceding >= 1 && IsContentPos(candidate.pos))
                ? topic_embeddings_->CostAdjustment(exact_topic_ctx, candidate.text, topic_weight_)
                : 0;
        const std::int64_t language_model = LanguageModelAdjustment(
            context_seed.previous_two, context_seed.previous, candidate.text) -
            frequency_baseline + exact_topic_cost;
        const std::int64_t semantic =
            ObjectVerbAffinity(context_seed.object, candidate.text);
        const std::int64_t structure = -ExactMatchBonus(reading.size());
        std::array<std::int64_t, kRerankerFeatureCount> features{};
        features[kFeatureWordCost] = candidate.cost;
        features[kFeatureConnectionCost] = connection;
        features[kFeatureLanguageModel] = language_model;
        features[kFeatureSemanticCost] = semantic;
        features[kFeatureStructureCost] = structure;
        const std::uint64_t diversity_signature = AppendDiversityToken(
            kDiversityHashSeed,
            reading.size(),
            candidate.pos,
            candidate.morphology,
            candidate.forms);
        const std::uint64_t lexical_diversity_signature =
            AppendLexicalDiversityToken(
                kDiversityHashSeed,
                reading.size(),
                candidate.pos,
                candidate.text);
        std::wstring neural_structure_steps;
        AppendNeuralStructureStep(
            neural_structure_steps,
            reading.size(),
            candidate.flags,
            candidate.pos,
            candidate.morphology,
            candidate.forms,
            candidate.text);
        ConversionCandidate converted{
            candidate.text,
            static_cast<std::int64_t>(candidate.cost) + connection + language_model +
                semantic + structure,
            features,
            diversity_signature,
            candidate.pos == kPosProperNoun ? kCandidateUiProperNoun : kCandidateUiNone,
            BuildNeuralStructure(neural_structure_steps),
            lexical_diversity_signature};
        converted.exact_dictionary_match = true;
        converted.comparison_cost = converted.score + frequency_baseline;
        if (IsSingleKanji(converted.text)) {
            converted.ui_flags |= kCandidateUiSingleKanji;
            single_kanji_candidates.push_back(converted);
        }
        if (IsKanaSurface(converted.text)) {
            converted.ui_flags |= kCandidateUiKana;
        }
        // Dictionary entries after the internal exact-match reranking limit are
        // display-only single-kanji fallbacks.  They must not displace the
        // existing word and phrase candidates from the top three pages.
        if (entry_index < kExactCandidatesForReranking) {
            results.push_back(std::move(converted));
        }
    }

    if (IsReady()) {
        const std::size_t beam_width = reading.size() <= 40 && short_reading_beam_width != 0
            ? (std::min)(short_reading_beam_width, kMaximumAuditBeamWidth)
            : BeamWidthForLength(reading.size());
        const std::size_t ordinary_candidate_limit =
            CandidateLimitForLength(reading.size());
        const bool may_run_pass2 =
            topic_enabled && (reading.size() >= 8 || !preceding_context.empty());
        // Cache Pass-1 span lookups so Pass-2 skips all dictionary binary searches.
        std::vector<std::vector<DictionaryCandidate>> cached_spans;
        std::vector<bool> span_cached;
        if (may_run_pass2) {
            const std::size_t slots = reading.size() * kMaximumSegmentLength;
            cached_spans.resize(slots);
            span_cached.assign(slots, false);
        }
        const auto run_beam = [&](const TopicEmbeddingTable::TopicContext* topic_ctx,
                                  bool use_cache) -> std::vector<Path> {
        std::vector<std::vector<Path>> beams(reading.size() + 1);
        // Typing extends the previous reading, so the beams before the shared
        // prefix's end are already known. Positions [0, reused) are copied from
        // the cached search; only expansions ending at or after `reused` run.
        // The result is identical to searching from the start.
        std::size_t reused = 0;
        if (use_cache) {
            const std::scoped_lock lock(cache_mutex_);
            const BeamCacheEntry* best = nullptr;
            for (const auto& entry : beam_cache_) {
                if (entry->context != preceding_context || entry->beam_width != beam_width ||
                    entry->candidate_limit != ordinary_candidate_limit) {
                    continue;
                }
                const auto mismatch = std::ranges::mismatch(entry->reading, reading);
                const std::size_t shared =
                    static_cast<std::size_t>(mismatch.in1 - entry->reading.begin());
                const std::size_t usable =
                    (std::min)({shared, entry->reading.size(), reading.size()});
                if (usable > reused) {
                    reused = usable;
                    best = entry.get();
                }
            }
            if (best != nullptr) {
                std::copy(best->beams.begin(), best->beams.begin() + static_cast<std::ptrdiff_t>(reused),
                          beams.begin());
            }
        }
        if (reused == 0) {
            Path initial_path;
            initial_path.object = context_seed.object;
            initial_path.previous_two_token = context_seed.previous_two;
            initial_path.previous_token = context_seed.previous;
            initial_path.last_pos = ContinuationPos(continues_context, context_seed);
            beams[0].push_back(std::move(initial_path));
        }
        for (std::size_t position = 0; position < reading.size(); ++position) {
            if (beams[position].empty()) {
                continue;
            }
            // Cached beams were pruned when they were first expanded.
            if (position >= reused) {
                Prune(beams[position], beam_width);
            }
            const std::size_t last = (std::min)(reading.size(), position + kMaximumSegmentLength);
            for (std::size_t end = (std::max)(position + 1, reused); end <= last; ++end) {
                const std::wstring_view span_reading = reading.substr(position, end - position);
                const std::size_t span_slot =
                    position * kMaximumSegmentLength + (end - position - 1);
                std::vector<DictionaryCandidate> local_entries;
                const std::vector<DictionaryCandidate>* entries_ptr = nullptr;
                if (may_run_pass2 && span_cached[span_slot]) {
                    entries_ptr = &cached_spans[span_slot];
                } else {
                    auto& entries = may_run_pass2 ? cached_spans[span_slot] : local_entries;
                    entries = Lookup(span_reading);
                    if (entries.empty()) {
                        if (ShouldSynthesizeNumericSpan(reading, position, end)) {
                            DictionaryCandidate numeral{
                                std::wstring(span_reading), 1000, 0, kPosNoun, 0, 0,
                                kNoContext, kNoContext};
                            for (const DictionaryCandidate& sample : Lookup(L"いち")) {
                                if (sample.text == L"一") {
                                    numeral.pos = sample.pos;
                                    numeral.morphology = sample.morphology;
                                    numeral.forms = sample.forms;
                                    numeral.left_context = sample.left_context;
                                    numeral.right_context = sample.right_context;
                                    break;
                                }
                            }
                            entries.push_back(std::move(numeral));
                        } else if (end - position == 1 &&
                                   IsNumericSuffixSymbol(span_reading.front())) {
                            entries.push_back(
                                {std::wstring(span_reading), 1500, 0, kPosSuffix, 0, 0,
                                 kNoContext, kNoContext});
                        } else if (end - position == 1 &&
                                   IsPassThroughNumericSymbol(span_reading.front())) {
                            entries.push_back(
                                {std::wstring(span_reading), 2000, 0, kPosSymbol, 0, 0,
                                 kNoContext, kNoContext});
                        } else if (ShouldSynthesizeUnknownKatakana(span_reading)) {
                            const std::int32_t synth_cost =
                                7500 + static_cast<std::int32_t>(span_reading.size() - 3) * 4000;
                            entries.push_back(
                                {RomajiComposer::ToKatakana(span_reading), synth_cost, 0, kPosNoun, 0, 0,
                                 kNoContext, kNoContext});
                        }
                    }
                    if (IsNumericRangeProlongedMark(reading, position, end)) {
                        entries.insert(
                            entries.begin(),
                            {L"～", -2000, 0, kPosSuffix, 0, 0, kNoContext, kNoContext});
                        if (std::ranges::find(entries, L"ー", &DictionaryCandidate::text) == entries.end()) {
                            entries.push_back(
                                {L"ー", 2500, 0, kPosSuffix, 0, 0, kNoContext, kNoContext});
                        }
                    }
                    if (may_run_pass2) span_cached[span_slot] = true;
                    entries_ptr = &entries;
                }
                const auto& entries = *entries_ptr;
                const bool has_numeral_beam = position > 0 && (end - position) <= 3 &&
                    std::ranges::any_of(beams[position], [](const Path& p) {
                        return Detail(p.last_morphology) == kDetailNumeral;
                    });
                const std::size_t base_limit = CandidateLimitForSpan(reading.size(), end - position);
                const std::size_t entry_count = (std::min)(
                    entries.size(),
                    has_numeral_beam ? (std::max)(base_limit, std::size_t{32}) : base_limit);
                std::array<std::int64_t, 64> entry_topic_costs{};
                if (topic_ctx != nullptr) {
                    const std::size_t limit = (std::min)(entry_count, entry_topic_costs.size());
                    for (std::size_t i = 0; i < limit; ++i) {
                        if (IsContentPos(entries[i].pos)) {
                            entry_topic_costs[i] = topic_embeddings_->CostAdjustment(
                                *topic_ctx, entries[i].text, topic_weight_);
                        }
                    }
                }
                for (const Path& path : beams[position]) {
                    const bool allow_mid_prefix =
                        path.last_pos == kPosParticle && !path.text.empty() &&
                        IsCaseOrTopicParticleChar(path.text.back()) && end < reading.size();
                    for (std::size_t index = 0; index < entry_count; ++index) {
                        const DictionaryCandidate& entry = entries[index];
                        if (((entry.flags & kPrefixFlag) != 0 && position != 0 && !allow_mid_prefix) ||
                            ((entry.flags & kSuffixFlag) != 0 && position == 0 && !continues_context) ||
                            ((entry.flags & kGrammaticalKanaFlag) != 0 && position == 0 &&
                             !continues_context && !IsClauseInitialParticle(entry.pos, entry.text))) {
                            continue;
                        }
                        const std::int64_t penalty = path.segment_count == 0 ? 0 : kAdditionalSegmentPenalty;
                        const bool grammatical =
                            (entry.flags & kGrammaticalKanaFlag) != 0 &&
                            entry.text == reading.substr(position, end - position);
                        const std::int64_t grammatical_bonus =
                            !path.last_segment_was_grammatical && (position != 0 || continues_context)
                                ? GrammaticalKanaBonus(
                                      grammatical, path.last_pos, entry.text)
                                : 0;
                        const std::int64_t connection_cost = ConnectionCost(
                            path.segment_count == 0
                                ? (continues_context ? kNoContext : bos_context_class_)
                                : path.last_right_context,
                            entry.left_context);
                        const std::uint8_t transition_forms =
                            Detail(path.last_morphology) == kDetailParticleConjunctive &&
                                    path.conjunctive_source_forms != 0
                                ? path.conjunctive_source_forms
                                : path.last_forms;
                        if (path.last_pos == kPosAdjective &&
                            entry.text == L"て" &&
                            path.previous_token.ends_with(L"し")) {
                            continue;
                        }
                        const std::int64_t detailed_transition = DetailedTransitionCost(
                            path.last_pos, path.last_morphology, transition_forms,
                            path.previous_token,
                            entry.pos, entry.morphology, entry.text, end == reading.size(),
                            end < reading.size() ? reading[end] : L'\0');
                        const bool after_number = !path.previous_token.empty() &&
                            (IsNumericDigit(path.previous_token.back()) ||
                             IsNumericSuffixSymbol(path.previous_token.back()));
                        const bool is_kanji_suffix =
                            (entry.pos == kPosSuffix || (entry.flags & kSuffixFlag) != 0) &&
                            entry.text != span_reading &&
                            MaximumKatakanaRun(entry.text) == 0;
                        const std::int64_t suffix_after_number_bonus =
                            (after_number && is_kanji_suffix) ? -5000 : 0;
                        const std::int64_t grammar_cost =
                            -grammatical_bonus +
                            suffix_after_number_bonus +
                            TransitionCost(
                                path.last_pos,
                                entry.pos,
                                path.segment_count == 0 && !continues_context,
                                path.last_particle_hint) +
                            ContinuationStartCost(path.segment_count == 0, continues_context, entry.pos) +
                            detailed_transition +
                            (IsHonorificSuru(path.honorific_stem, entry.pos, entry.text)
                                 ? -8500
                                 : 0);
                        const std::int64_t semantic_cost =
                            ObjectVerbAffinity(path.object, entry.text);
                        const std::int64_t topic_cost =
                            (topic_ctx != nullptr && index < entry_topic_costs.size())
                                ? entry_topic_costs[index]
                                : 0;
                        const std::int64_t language_model_cost =
                            LanguageModelAdjustment(
                                path.previous_two_token,
                                path.previous_token,
                                entry.text,
                                path.previous_three_token,
                                path.previous_four_token) +
                            topic_cost;
                        const std::int64_t structure_cost =
                            penalty + ContentLengthBonus(entry.pos, end - position);
                        Path next = path;
                        next.has_invalid_inflection_split |=
                            detailed_transition >= kInvalidInflectionSplitPenalty;
                        next.text.append(entry.text);
                        const std::int64_t step_raw_cost =
                            entry.cost + connection_cost + grammar_cost +
                            semantic_cost + language_model_cost + structure_cost;
                        next.raw_score += step_raw_cost;
                        next.features[kFeatureWordCost] += entry.cost;
                        next.features[kFeatureConnectionCost] += connection_cost;
                        next.features[kFeatureGrammarCost] += grammar_cost;
                        next.features[kFeatureLanguageModel] += language_model_cost;
                        next.features[kFeatureSemanticCost] += semantic_cost;
                        next.features[kFeatureStructureCost] += structure_cost;
                        next.score = HasReranker() ? RerankerScore(next.features) : next.raw_score;
                        next.diversity_signature = AppendDiversityToken(
                            path.diversity_signature,
                            end - position,
                            entry.pos,
                            entry.morphology,
                            entry.forms);
                        next.lexical_diversity_signature =
                            AppendLexicalDiversityToken(
                                path.lexical_diversity_signature,
                                end - position,
                                entry.pos,
                                entry.text);
                        next.uses_lexical_expansion =
                            path.uses_lexical_expansion ||
                            index >= ordinary_candidate_limit;
                        const std::uint8_t previous_detail = Detail(path.last_morphology);
                        next.productive_sei_suffix =
                            entry.text == L"性" &&
                            Detail(entry.morphology) == kDetailSuffixNoun &&
                            (previous_detail == kDetailNounAdjectival ||
                             previous_detail == kDetailAdjectivalNoun);
                        AppendNeuralStructureStep(
                            next.neural_structure_steps,
                            end - position,
                            entry.flags,
                            entry.pos,
                            entry.morphology,
                            entry.forms,
                            entry.text);
                        ++next.segment_count;
                        next.last_segment_was_grammatical = grammatical;
                        next.last_pos = entry.pos;
                        next.last_particle_hint = ParticleHint(entry.pos, entry.text);
                        next.last_morphology = entry.morphology;
                        next.last_forms = entry.forms;
                        next.conjunctive_source_forms =
                            Detail(entry.morphology) == kDetailParticleConjunctive &&
                                    (path.last_pos == kPosVerb ||
                                     path.last_pos == kPosAdjective)
                                ? path.last_forms
                                : 0;
                        next.last_right_context = entry.right_context;
                        if (entry.pos == kPosNoun || entry.pos == kPosProperNoun) {
                            next.last_noun = entry.text;
                        } else if (IsContentPos(entry.pos)) {
                            next.last_noun.clear();
                        }
                        if (next.last_particle_hint == kParticleHintObject) {
                            next.object = path.last_noun;
                        } else if (entry.pos == kPosVerb || entry.pos == kPosAdjective ||
                                   entry.pos == kPosInterjection) {
                            next.object.clear();
                        }
                        const bool honorific_suru = IsHonorificSuru(
                            path.honorific_stem, entry.pos, entry.text);
                        next.honorific_stem = IsHonorificPrefix(entry.pos, entry.text) ||
                                              (path.honorific_stem &&
                                               CanContinueHonorificStem(
                                                   entry.pos,
                                                   entry.morphology,
                                                   entry.forms) &&
                                               !honorific_suru);
                        next.previous_two_token = path.previous_token;
                        next.previous_token = entry.text;
                        if (phrase_count_ != 0) {
                            next.previous_four_token = path.previous_three_token;
                            next.previous_three_token = path.previous_two_token;
                        }
                        beams[end].push_back(std::move(next));
                    }
                }
                if (beams[end].size() >
                    (beam_width + kLexicalExpansionReservePaths) * 4) {
                    Prune(beams[end], beam_width);
                }
            }
        }
        if (use_cache) {
            auto entry = std::make_shared<BeamCacheEntry>();
            entry->reading = std::wstring(reading);
            entry->context = std::wstring(preceding_context);
            entry->beam_width = beam_width;
            entry->candidate_limit = ordinary_candidate_limit;
            entry->beams.assign(std::make_move_iterator(beams.begin()),
                                std::make_move_iterator(beams.end() - 1));
            beams.erase(beams.begin(), beams.end() - 1);
            const std::scoped_lock lock(cache_mutex_);
            std::erase_if(beam_cache_, [&entry](const auto& cached) {
                return cached->reading == entry->reading && cached->context == entry->context &&
                       cached->beam_width == entry->beam_width;
            });
            beam_cache_.insert(beam_cache_.begin(), std::move(entry));
            if (beam_cache_.size() > kBeamCacheEntries) beam_cache_.pop_back();
        }
        for (Path& path : beams.back()) {
            const std::int64_t end_connection =
                ConnectionCost(path.last_right_context, bos_context_class_);
            path.raw_score += end_connection;
            path.features[kFeatureConnectionCost] += end_connection;
            path.score = HasReranker() ? RerankerScore(path.features) : path.raw_score;
        }
        Prune(beams.back(), beam_width, true);
        return std::move(beams.back());
        };

        std::vector<Path> final_paths = run_beam(nullptr, true);
        if (may_run_pass2 && !final_paths.empty()) {
            const auto topic_ctx =
                topic_embeddings_->ExtractContext(preceding_context, final_paths.front().text);
            if (topic_ctx.count >= 2 || topic_ctx.from_preceding >= 1) {
                final_paths = run_beam(&topic_ctx, false);
            }
        }
        for (const Path& path : final_paths) {
            if (path.segment_count > 1) {
                ConversionCandidate converted{
                    path.text,
                    path.raw_score,
                    path.features,
                    path.diversity_signature,
                    kCandidateUiNone,
                    BuildNeuralStructure(path.neural_structure_steps),
                    path.lexical_diversity_signature,
                    path.uses_lexical_expansion};
                converted.productive_sei_suffix = path.productive_sei_suffix;
                converted.has_invalid_inflection_split = path.has_invalid_inflection_split;
                converted.comparison_cost = path.raw_score;
                if (IsKanaSurface(converted.text)) {
                    converted.ui_flags |= kCandidateUiKana;
                }
                results.push_back(std::move(converted));
            }
        }
    }

    if (HasNeuralReranker()) {
        const auto apply_installed_linear = [this](ConversionCandidate& candidate) {
            candidate.score = ScaleNeuralScore(LinearNeuralScore(candidate.reranker_features));
        };
        std::ranges::for_each(results, apply_installed_linear);
        std::ranges::for_each(single_kanji_candidates, apply_installed_linear);
    } else if (HasReranker()) {
        for (ConversionCandidate& candidate : results) {
            candidate.score = RerankerScore(candidate.reranker_features);
        }
        for (ConversionCandidate& candidate : single_kanji_candidates) {
            candidate.score = RerankerScore(candidate.reranker_features);
        }
    }

    std::ranges::sort(results, [](const ConversionCandidate& left, const ConversionCandidate& right) {
        if (left.score != right.score) {
            return left.score < right.score;
        }
        if (left.text == right.text &&
            left.uses_lexical_expansion != right.uses_lexical_expansion) {
            return !left.uses_lexical_expansion;
        }
        return left.text < right.text;
    });
    std::unordered_set<std::wstring> baseline_surfaces;
    std::vector<ConversionCandidate> baseline_results;
    baseline_results.reserve(results.size());
    for (ConversionCandidate& candidate : results) {
        if (baseline_surfaces.insert(candidate.text).second) {
            baseline_results.push_back(std::move(candidate));
        }
    }
    results = std::move(baseline_results);
    const bool fallback_already_present =
        std::ranges::find(results, reading, &ConversionCandidate::text) != results.end();
    const std::size_t target_count =
        fallback_already_present ? maximum_ordinary_candidates : maximum_ordinary_candidates - 1;
    // Preserve top lexical-expansion paths that fall outside the ordinary cap so
    // crowded readings keep homophone compound paths reachable after reranking.
    if (results.size() > target_count) {
        for (std::size_t i = target_count; i < results.size(); ++i) {
            if (results[i].uses_lexical_expansion) {
                lexical_expansion_candidates.push_back(results[i]);
            }
        }
        RetainWithDiversityReserve(
            lexical_expansion_candidates,
            kLexicalExpansionReservePaths);
    }
    // Keep top exact dictionary matches reachable for reranking even when a
    // wider beam fills earlier linear slots with multi-token homophone splits.
    if (results.size() > target_count) {
        constexpr std::size_t kExactMatchReserve = 2;
        std::size_t kept_exact = 0;
        for (std::size_t i = 0; i < target_count && i < results.size(); ++i) {
            if (results[i].exact_dictionary_match) ++kept_exact;
        }
        std::vector<ConversionCandidate> promoted_exact;
        for (std::size_t i = target_count;
             i < results.size() && kept_exact + promoted_exact.size() < kExactMatchReserve;
             ++i) {
            if (results[i].exact_dictionary_match) {
                promoted_exact.push_back(std::move(results[i]));
                results[i].text.clear();
            }
        }
        if (!promoted_exact.empty()) {
            std::erase_if(results, [](const ConversionCandidate& c) { return c.text.empty(); });
            RetainWithStructuralDiversityReserve(
                results,
                target_count > promoted_exact.size() ? target_count - promoted_exact.size() : 0);
            for (ConversionCandidate& exact : promoted_exact) {
                results.push_back(std::move(exact));
            }
        } else {
            RetainWithStructuralDiversityReserve(results, target_count);
        }
    }
    auto fallback = std::ranges::find(results, reading, &ConversionCandidate::text);
    if (fallback == results.end()) {
        if (results.size() >= maximum_ordinary_candidates) {
            results.resize(maximum_ordinary_candidates - 1);
        }
        results.push_back({
            std::wstring(reading),
            (std::numeric_limits<std::int64_t>::max)(),
            {},
            0,
            kCandidateUiKana});
    } else if (results.size() > maximum_ordinary_candidates) {
        const std::size_t fallback_index = static_cast<std::size_t>(fallback - results.begin());
        if (fallback_index < maximum_ordinary_candidates) {
            results.resize(maximum_ordinary_candidates);
        } else {
            results.resize(maximum_ordinary_candidates - 1);
            results.push_back({
                std::wstring(reading),
                (std::numeric_limits<std::int64_t>::max)(),
                {},
                0,
                kCandidateUiKana});
        }
    }

    if (HasNeuralReranker()) {
        ApplyNeuralReranker(reading, preceding_context, results);
        std::ranges::sort(
            results,
            [](const ConversionCandidate& left, const ConversionCandidate& right) {
                if (left.score != right.score) return left.score < right.score;
                return left.text < right.text;
            });
        if (HasTransformerReranker() &&
            (reading.size() >= 3 || (reading.size() >= 2 && !preceding_context.empty())) &&
            results.size() >= 2) {
            const float alpha = transformer_blend_override_ >= 0.0F
                ? transformer_blend_override_
                : transformer_reranker_.BlendAlpha();
            if (alpha > 0.0F) {
                constexpr std::size_t kTopK = 4;
                std::vector<std::size_t> top_idx;
                top_idx.reserve(kTopK);
                for (std::size_t i = 0; i < results.size() && top_idx.size() < kTopK; ++i) {
                    if (results[i].score != (std::numeric_limits<std::int64_t>::max)()) {
                        top_idx.push_back(i);
                    }
                }
                if (top_idx.size() >= 2) {
                    double mean1 = 0.0;
                    for (std::size_t idx : top_idx) {
                        mean1 += static_cast<double>(results[idx].score);
                    }
                    mean1 /= static_cast<double>(top_idx.size());
                    double var1 = 0.0;
                    for (std::size_t idx : top_idx) {
                        const double d = static_cast<double>(results[idx].score) - mean1;
                        var1 += d * d;
                    }
                    const double std1 = std::sqrt(var1 / static_cast<double>(top_idx.size()));
                    std::vector<double> z1(top_idx.size(), 0.0);
                    if (std1 > 1e-6) {
                        for (std::size_t i = 0; i < top_idx.size(); ++i) {
                            z1[i] = -(static_cast<double>(results[top_idx[i]].score) - mean1) / std1;
                        }
                    }
                    // Uncertainty gate: skip Transformer when Stage-1 is already overwhelmingly confident.
                    const double max_margin = preceding_context.empty() ? 1.25 : 1.60;
                    if ((z1[0] - z1[1]) < max_margin) {
                        std::vector<double> t_raw(top_idx.size(), 0.0);
                        double mean2 = 0.0;
                        for (std::size_t i = 0; i < top_idx.size(); ++i) {
                            t_raw[i] = static_cast<double>(
                                transformer_reranker_.Score(preceding_context, results[top_idx[i]].text));
                            mean2 += t_raw[i];
                        }
                        mean2 /= static_cast<double>(top_idx.size());
                        double var2 = 0.0;
                        for (double v : t_raw) {
                            const double d = v - mean2;
                            var2 += d * d;
                        }
                        const double std2 = std::sqrt(var2 / static_cast<double>(top_idx.size()));

                        std::vector<std::pair<std::size_t, double>> scored;
                        scored.reserve(top_idx.size());
                        for (std::size_t i = 0; i < top_idx.size(); ++i) {
                            const double z2 = std2 > 1e-6 ? (t_raw[i] - mean2) / std2 : 0.0;
                            scored.emplace_back(top_idx[i], z1[i] + static_cast<double>(alpha) * z2);
                        }
                        std::ranges::sort(scored, [](const auto& a, const auto& b) {
                            return a.second > b.second;
                        });
                        // Preserve Stage-1's high-penalty katakana override guard
                        // (e.g., で見る vs デミル) when Stage-1 protected a non-katakana winner.
                        const auto& stage1_top = results[top_idx[0]];
                        const auto& stage2_top = results[scored[0].first];
                        const bool blocked_katakana_override =
                            scored[0].first != top_idx[0] &&
                            MaximumKatakanaRun(stage1_top.text) == 0 &&
                            MaximumKatakanaRun(stage2_top.text) > 0 &&
                            stage1_top.comparison_cost.has_value() &&
                            stage2_top.comparison_cost.has_value() &&
                            *stage2_top.comparison_cost > *stage1_top.comparison_cost + 5000 &&
                            KanjiRatio(stage2_top.text) < KanjiRatio(stage1_top.text);
                        if (!blocked_katakana_override) {
                            std::vector<std::int64_t> original_scores;
                            original_scores.reserve(top_idx.size());
                            for (std::size_t idx : top_idx) {
                                original_scores.push_back(results[idx].score);
                            }
                            for (std::size_t rank = 0; rank < scored.size(); ++rank) {
                                results[scored[rank].first].score = original_scores[rank];
                            }
                            std::ranges::sort(
                                results,
                                [](const ConversionCandidate& left, const ConversionCandidate& right) {
                                    if (left.score != right.score) return left.score < right.score;
                                    return left.text < right.text;
                                });
                        }
                    }
                }
            }
        }
        ApplyNeuralReranker(reading, preceding_context, single_kanji_candidates);
        ApplyNeuralReranker(
            reading,
            preceding_context,
            lexical_expansion_candidates);
        std::ranges::sort(
            lexical_expansion_candidates,
            [](const ConversionCandidate& left, const ConversionCandidate& right) {
                if (left.score != right.score) return left.score < right.score;
                return left.text < right.text;
            });
    }

    // The neural model can prefer an unchanged kana tail even when a nearby
    // dictionary analysis contains the productive adjectival-noun + 性 form.
    // Use the shared lexical cost as a guard so unrelated せい homophones are
    // never promoted by this rule.
    if (!results.empty()) {
        auto current_winner = std::ranges::min_element(
            results, {}, &ConversionCandidate::score);
        auto productive_suffix = results.end();
        for (auto candidate = results.begin(); candidate != results.end(); ++candidate) {
            if (!candidate->productive_sei_suffix || !candidate->comparison_cost.has_value()) {
                continue;
            }
            if (productive_suffix == results.end() ||
                *candidate->comparison_cost < *productive_suffix->comparison_cost) {
                productive_suffix = candidate;
            }
        }
        if (productive_suffix != results.end() &&
            current_winner->comparison_cost.has_value() &&
            *productive_suffix->comparison_cost <=
                *current_winner->comparison_cost + kProductiveSuffixComparisonSlack) {
            productive_suffix->score = current_winner->score ==
                    (std::numeric_limits<std::int64_t>::min)()
                ? current_winner->score
                : current_winner->score - 1;
        }
    }
    std::ranges::sort(
        results,
        [](const ConversionCandidate& left, const ConversionCandidate& right) {
            if (left.score != right.score) return left.score < right.score;
            return left.text < right.text;
        });

    // If the preceding text on the same line ends with an unfinished word stem
    // (e.g. すご + く → すごく, 凄 + く → 凄く), keep the kana continuation at #1
    // instead of converting the trailing syllable into an unrelated kanji (区).
    if (!results.empty() && results.front().text != reading &&
        PrecedingContextCompletesKanaWord(preceding_context, reading, results.front().text)) {
        auto kana_it = std::ranges::find(results, reading, &ConversionCandidate::text);
        if (kana_it != results.end()) {
            const std::int64_t top_score = results.front().score;
            kana_it->score = top_score == (std::numeric_limits<std::int64_t>::min)()
                                 ? top_score
                                 : top_score - 1;
            std::rotate(results.begin(), kana_it, std::next(kana_it));
        }
    }

    // Orthographic variants improve reachability without changing the installed
    // ordering.  Keep them after every ordinary candidate so the existing Top 1
    // and candidate sequence remain byte-for-byte stable.
    AppendNumericOrthographicVariants(results);
    InsertDynamicDateTimeCandidates(reading, results);
    AppendKatakanaOrthographicVariants(reading, results);
    std::unordered_set<std::wstring> ordinary_surfaces;
    ordinary_surfaces.reserve(results.size() + lexical_expansion_candidates.size());
    for (const ConversionCandidate& candidate : results) {
        ordinary_surfaces.insert(candidate.text);
    }
    for (ConversionCandidate& candidate : lexical_expansion_candidates) {
        if (ordinary_surfaces.insert(candidate.text).second) {
            results.push_back(std::move(candidate));
        }
    }

    std::ranges::sort(
        single_kanji_candidates,
        [](const ConversionCandidate& left, const ConversionCandidate& right) {
            if (left.score != right.score) {
                return left.score < right.score;
            }
            return left.text < right.text;
        });
    std::unordered_set<std::wstring> output_surfaces;
    output_surfaces.reserve(results.size() + single_kanji_candidates.size());
    for (const ConversionCandidate& candidate : results) {
        output_surfaces.insert(candidate.text);
    }
    std::size_t appended_single_kanji = 0;
    for (ConversionCandidate& candidate : single_kanji_candidates) {
        if (!output_surfaces.insert(candidate.text).second) {
            continue;
        }
        results.push_back(std::move(candidate));
        if (++appended_single_kanji >= kMaximumAdditionalSingleKanjiCandidates) {
            break;
        }
    }
    OrderSingleKanjiByCommonness(results);
    // Trailing expressive long vowels can also be written with fullwidth tildes.
    if (reading.size() > 1 && reading.back() == L'ー') {
        const auto stem_end = reading.find_last_not_of(L'ー');
        if (stem_end != std::wstring_view::npos) {
            const auto stem = reading.substr(0, stem_end + 1);
            const std::wstring waves(reading.size() - stem.size(), L'～');
            std::vector<std::wstring> surfaces{std::wstring(stem) + waves};
            if (stem == L"こんにちは") surfaces.push_back(L"こんにちわ" + waves);
            if (stem == L"こんばんは") surfaces.push_back(L"こんばんわ" + waves);
            if (!results.empty() && results.front().text.ends_with(L"ー")) {
                const auto& first = results.front().text;
                const auto end = first.find_last_not_of(L'ー');
                if (end != std::wstring::npos) {
                    surfaces.push_back(first.substr(0, end + 1) +
                        std::wstring(first.size() - end - 1, L'～'));
                }
            }
            if (!results.empty() && !results.front().exact_dictionary_match && stem.size() <= 16) {
                const auto stem_candidates = Convert(stem, preceding_context, 8);
                if (!stem_candidates.empty() && stem_candidates.front().text != stem) {
                    surfaces.push_back(stem_candidates.front().text + waves);
                }
            }
            std::size_t position = (std::min)(results.size(), std::size_t{1});
            for (auto& surface : surfaces) {
                if (!output_surfaces.insert(surface).second) continue;
                ConversionCandidate variant;
                variant.text = std::move(surface);
                variant.score = results.empty() ? 0 : results.front().score;
                variant.ui_flags = kCandidateUiOrthographicVariant;
                results.insert(results.begin() + position++, std::move(variant));
            }
        }
    }
    // Offer the fullwidth tilde for standalone prolonged sound mark(s) (ー -> ～, ーー -> ～～).
    if (!reading.empty() &&
        std::ranges::all_of(reading, [](wchar_t ch) { return ch == L'ー'; })) {
        const std::wstring waves(reading.size(), L'～');
        if (!output_surfaces.contains(waves)) {
            ConversionCandidate wave;
            wave.text = waves;
            wave.score = results.empty() ? 0 : results.back().score;
            wave.ui_flags = kCandidateUiSymbol;
            results.push_back(std::move(wave));
        }
    }
    AddArrowCandidates(reading, results);
    AddReadingSymbolCandidates(reading, results);
    if (user_dictionary_ != nullptr) {
        user_dictionary_->InjectExactCandidates(reading, results);
    }
    return results;
}

void KanaKanjiConverter::ClearCaches() const {
    const std::scoped_lock lock(cache_mutex_);
    lookup_cache_.clear();
    beam_cache_.clear();
    clause_cache_.clear();
    prediction_cache_.clear();
    continuation_cache_.clear();
    correction_cache_.clear();
    romaji_correction_cache_.clear();
    corrected_prediction_cache_.clear();
}

std::vector<ConversionCandidate> KanaKanjiConverter::PredictCommonPhrases(
    std::wstring_view prefix, std::size_t maximum_candidates) const {
    if (!settings_.prediction) return {};
    if (prefix.size() < 2 || prefix.size() > 10) return {};
    if (!std::ranges::all_of(prefix, [](wchar_t ch) {
            return (ch >= L'ぁ' && ch <= L'ゖ') || ch == L'ー';
        })) {
        return {};
    }
    return CommonPhrasePredictionsFor(prefix, maximum_candidates);
}

std::vector<ConversionCandidate> KanaKanjiConverter::Predict(
    std::wstring_view prefix, std::size_t maximum_candidates) const {
    auto results = PredictDictionary(prefix, maximum_candidates, false);
    if (user_dictionary_ != nullptr && !prefix.empty() && maximum_candidates > 0) {
        auto user_predictions = user_dictionary_->PredictPrefix(
            prefix, (std::min)(maximum_candidates, std::size_t{4}));
        if (!user_predictions.empty()) {
            std::unordered_set<std::wstring> seen;
            for (const auto& candidate : user_predictions) {
                seen.insert(candidate.text);
            }
            std::erase_if(results, [&seen](const ConversionCandidate& candidate) {
                return seen.contains(candidate.text);
            });
            results.insert(results.begin(), user_predictions.begin(), user_predictions.end());
            if (results.size() > maximum_candidates) {
                results.resize(maximum_candidates);
            }
        }
    }
    return results;
}

std::vector<ConversionCandidate> KanaKanjiConverter::PredictProperNames(
    std::wstring_view prefix, std::size_t maximum_candidates) const {
    if (prefix.size() < 3) {
        return {};
    }
    return PredictDictionary(prefix, (std::min)(maximum_candidates, std::size_t{4}), true);
}

std::vector<ConversionCandidate> KanaKanjiConverter::PredictDictionary(
    std::wstring_view prefix, std::size_t maximum_candidates, bool proper_names_only) const {
    if (!IsReady() || prefix.size() < 2 || maximum_candidates == 0) {
        return {};
    }
    const std::wstring cache_key = proper_names_only
        ? L"\x1f" + std::wstring(prefix) : std::wstring(prefix);
    {
        const std::scoped_lock lock(cache_mutex_);
        const auto cached = prediction_cache_.find(cache_key);
        if (cached != prediction_cache_.end()) {
            std::vector<ConversionCandidate> result = cached->second;
            if (result.size() > maximum_candidates) {
                result.resize(maximum_candidates);
            }
            return result;
        }
    }

    const std::string key = ToUtf8(prefix);
    if (key.empty()) {
        return {};
    }
    std::uint32_t lower = 0;
    std::uint32_t upper = group_count_;
    while (lower < upper) {
        const std::uint32_t middle = lower + (upper - lower) / 2;
        std::uint32_t offset = 0;
        std::uint16_t reading_size = 0;
        if (!ReadValue(
                data_, size_, dictionary_header_size_ + sizeof(std::uint32_t) * middle,
                offset) ||
            !ReadValue(data_, size_, offset, reading_size) ||
            offset + 4 + reading_size > size_) {
            return {};
        }
        const std::string_view stored(
            reinterpret_cast<const char*>(data_ + offset + 4), reading_size);
        if (stored < key) {
            lower = middle + 1;
        } else {
            upper = middle;
        }
    }

    std::vector<ConversionCandidate> results;
    std::size_t scanned = 0;
    for (std::uint32_t index = lower;
         index < group_count_ && scanned < kMaximumPredictionGroups;
         ++index, ++scanned) {
        std::uint32_t offset = 0;
        std::uint16_t reading_size = 0;
        if (!ReadValue(
                data_, size_, dictionary_header_size_ + sizeof(std::uint32_t) * index,
                offset) ||
            !ReadValue(data_, size_, offset, reading_size) ||
            offset + 4 + reading_size > size_) {
            break;
        }
        const std::string_view stored(
            reinterpret_cast<const char*>(data_ + offset + 4), reading_size);
        if (!stored.starts_with(key)) {
            break;
        }
        const std::wstring full_reading = FromUtf8(stored.data(), stored.size());
        if (full_reading.empty()) {
            continue;
        }
        const auto entries = Lookup(full_reading);
        std::size_t accepted = 0;
        for (const DictionaryCandidate& entry : entries) {
            if (!IsContentPos(entry.pos) ||
                (entry.flags & (kPrefixFlag | kSuffixFlag)) != 0 ||
                (proper_names_only ? (entry.pos != kPosProperNoun ||
                                      (entry.flags & kWikidataFlag) == 0)
                                   : (entry.flags & kWikidataFlag) != 0)) {
                continue;
            }
            const std::int64_t completion_penalty =
                250 * static_cast<std::int64_t>(full_reading.size() - prefix.size());
            const std::int64_t proper_name_bonus =
                entry.pos == kPosProperNoun && full_reading.size() >= 4 ? 6000 : 0;
            results.push_back(
                {entry.text,
                 static_cast<std::int64_t>(entry.cost) + completion_penalty -
                     proper_name_bonus,
                 {},
                 0,
                 kCandidateUiPrediction |
                     (entry.pos == kPosProperNoun ? kCandidateUiProperNoun : kCandidateUiNone)});
            if (++accepted == 4) {
                break;
            }
        }
    }
    std::ranges::sort(results, [](const ConversionCandidate& left, const ConversionCandidate& right) {
        if (left.score != right.score) {
            return left.score < right.score;
        }
        return left.text < right.text;
    });
    std::unordered_set<std::wstring> seen;
    std::erase_if(results, [&seen](const ConversionCandidate& candidate) {
        return !seen.insert(candidate.text).second;
    });
    if (results.size() > kMaximumCandidates) {
        results.resize(kMaximumCandidates);
    }
    {
        const std::scoped_lock lock(cache_mutex_);
        if (prediction_cache_.size() >= kMaximumPredictionCacheEntries) {
            prediction_cache_.clear();
        }
        prediction_cache_.insert_or_assign(cache_key, results);
    }
    if (results.size() > maximum_candidates) {
        results.resize(maximum_candidates);
    }
    return results;
}

std::vector<ConversionCandidate> KanaKanjiConverter::PredictCorrected(
    std::wstring_view reading, std::wstring_view romaji, bool finalize) const {
    if (!settings_.correction || !settings_.prediction) return {};
    if (!IsReady() || reading.size() < 5 || reading.size() > kMaximumSegmentLength ||
        romaji.size() > 64) return {};
    const bool kana_input = std::ranges::all_of(reading, [](wchar_t character) {
        return (character >= L'ぁ' && character <= L'ゖ') || character == L'ー';
    });
    RomajiComposer composer;
    if (!romaji.empty()) {
        for (const auto character : romaji) composer.Push(character);
        if (!composer.CanCorrectRomaji(finalize) ||
            (finalize ? composer.FinalizedHiragana() : composer.CurrentText()) != reading) return {};
    } else if (!kana_input) {
        return {};
    }
    const std::wstring cache_key = std::wstring(finalize ? L"F" : L"T") +
        std::wstring(reading) + L"\x1f" + std::wstring(romaji);
    {
        const std::scoped_lock lock(cache_mutex_);
        const auto cached = corrected_prediction_cache_.find(cache_key);
        if (cached != corrected_prediction_cache_.end()) return cached->second;
    }
    // With physical keys available, preserve the one-key limit and QWERTY
    // distances. Kana-only callers use the existing one-kana error model.
    const auto spellings = romaji.empty() ? KanaCorrectionReadings(reading) :
        RomajiComposer::CorrectionReadings(composer.CorrectionInput(), finalize);
    std::vector<std::pair<std::wstring, std::int64_t>> prefixes;
    for (const auto& spelling : spellings) {
        if (spelling.first.size() >= 4 && spelling.first.size() < kMaximumSegmentLength) {
            prefixes.push_back(spelling);
        }
    }
    std::ranges::sort(prefixes, [](const auto& left, const auto& right) {
        if (left.second != right.second) return left.second < right.second;
        if (left.first.size() != right.first.size()) return left.first.size() > right.first.size();
        return left.first < right.first;
    });
    const auto reading_at = [&](std::uint32_t index) -> std::string_view {
        std::uint32_t offset = 0;
        std::uint16_t length = 0;
        if (!ReadValue(data_, size_, dictionary_header_size_ + sizeof(std::uint32_t) * index, offset) ||
            !ReadValue(data_, size_, offset, length) || offset + 4 + length > size_) return {};
        return {reinterpret_cast<const char*>(data_ + offset + 4), length};
    };
    // Binary search each spelling; visit only small prefix ranges, with a
    // shared bound. Never scan the dictionary or run Convert per alternative.
    std::unordered_map<std::wstring, std::int64_t> completions;
    std::size_t visited = 0;
    for (const auto& [prefix, penalty] : prefixes) {
        if (visited >= kMaximumCorrectedPredictionGroups) break;
        const auto key = ToUtf8(prefix);
        std::uint32_t lower = 0;
        std::uint32_t upper = group_count_;
        while (lower < upper) {
            const auto middle = lower + (upper - lower) / 2;
            if (reading_at(middle) < key) lower = middle + 1;
            else upper = middle;
        }
        for (std::size_t count = 0; lower < group_count_ &&
             count < kMaximumCorrectedGroupsPerPrefix && visited < kMaximumCorrectedPredictionGroups;
             ++lower, ++count) {
            const auto stored = reading_at(lower);
            if (!stored.starts_with(key)) break;
            ++visited;
            auto full_reading = FromUtf8(stored.data(), stored.size());
            if (full_reading.size() <= prefix.size() || full_reading.size() > kMaximumSegmentLength ||
                full_reading.starts_with(reading)) continue;
            const auto cost = penalty + 250 * static_cast<std::int64_t>(full_reading.size() - prefix.size());
            const auto [entry, inserted] = completions.try_emplace(std::move(full_reading), cost);
            if (!inserted) entry->second = (std::min)(entry->second, cost);
        }
    }
    std::vector<ConversionCandidate> candidates;
    for (const auto& [full_reading, penalty] : completions) {
        for (const auto& entry : Lookup(full_reading, false)) {
            if (!IsContentPos(entry.pos) ||
                (entry.flags & (kPrefixFlag | kSuffixFlag | kGrammaticalKanaFlag)) != 0) continue;
            ConversionCandidate candidate{entry.text,
                static_cast<std::int64_t>(entry.cost) + penalty + LanguageModelAdjustment({}, {}, entry.text) -
                    (entry.pos == kPosProperNoun ? 6000 : 0)};
            candidate.ui_flags = kCandidateUiCorrection | kCandidateUiPrediction |
                (entry.pos == kPosProperNoun ? kCandidateUiProperNoun : kCandidateUiNone);
            candidate.corrected_reading = full_reading;
            candidates.push_back(std::move(candidate));
        }
    }
    std::ranges::sort(candidates, [](const auto& left, const auto& right) {
        if (left.score != right.score) return left.score < right.score;
        if (left.text != right.text) return left.text < right.text;
        return left.corrected_reading < right.corrected_reading;
    });
    // Keep both names and ordinary words reachable instead of filling the pool
    // with homophones of one corrected reading. Suggest displays at most two.
    std::vector<ConversionCandidate> names, words;
    std::unordered_set<std::wstring> seen;
    std::unordered_map<std::wstring, std::size_t> reading_counts;
    for (auto& candidate : candidates) {
        if (!seen.insert(candidate.text).second || reading_counts[candidate.corrected_reading] >= 2) continue;
        ++reading_counts[candidate.corrected_reading];
        auto& pool = HasCandidateUiFlag(candidate.ui_flags, kCandidateUiProperNoun) ? names : words;
        if (pool.size() < 4) pool.push_back(std::move(candidate));
    }
    std::vector<ConversionCandidate> result;
    for (std::size_t index = 0; index < 4 && result.size() < 4; ++index) {
        for (auto* pool : {&names, &words}) {
            if (index < pool->size() && result.size() < 4) result.push_back(std::move((*pool)[index]));
        }
    }
    {
        const std::scoped_lock lock(cache_mutex_);
        if (corrected_prediction_cache_.size() >= kMaximumPredictionCacheEntries) corrected_prediction_cache_.clear();
        corrected_prediction_cache_.insert_or_assign(cache_key, result);
    }
    return result;
}

std::wstring_view KanaKanjiConverter::SuggestionReading(std::wstring_view reading) noexcept {
    // Keep in sync with IsClauseBoundary and IsSymbolBoundary.
    constexpr std::wstring_view delimiters =
        L"、。，．,.！？!?「」『』（）()[]［］【】〈〉《》〔〕：:・…‥；;\r\n";
    const auto end = reading.find_last_not_of(delimiters);
    if (end == std::wstring_view::npos) return {};
    const auto boundary = reading.find_last_of(delimiters, end);
    const auto start = boundary == std::wstring_view::npos ? 0 : boundary + 1;
    return reading.substr(start, end - start + 1);
}

std::vector<ConversionCandidate> KanaKanjiConverter::Suggest(
    std::wstring_view reading, std::vector<ConversionCandidate> ordinary,
    std::wstring_view romaji, bool finalize_romaji, std::wstring_view preceding_context) const {
    const auto phrase = SuggestionReading(reading);
    if (phrase.empty()) return ordinary;
    if (phrase.size() != reading.size()) {
        const auto offset = static_cast<std::size_t>(phrase.data() - reading.data());
        const std::wstring prefix(reading.substr(0, offset));
        const std::wstring suffix(reading.substr(offset + phrase.size()));
        // Validate the complete key sequence before using its phrase portion.
        RomajiComposer full_composer;
        full_composer.SetSettings(settings_);
        if (romaji.size() <= 256) {
            for (const auto character : romaji) full_composer.Push(character);
        }
        const bool matching_romaji = !romaji.empty() && romaji.size() <= 256 &&
            (finalize_romaji ? full_composer.FinalizedHiragana() : full_composer.CurrentText()) == reading;
        const auto phrase_romaji = matching_romaji ? SuggestionReading(romaji) : std::wstring_view{};
        // The prefix ends in (and may contain) punctuation, which Convert()
        // rejects. Use the full-input segmentation, as ConversionSession::Begin
        // would display it, so the prefix is not left as kana.
        const auto prefix_segments = SegmentReading(prefix, preceding_context);
        std::size_t covered = 0;
        for (const ReadingSegment& segment : prefix_segments) {
            if (segment.start != covered) break;
            covered += segment.length;
        }
        std::wstring converted_prefix;
        if (covered != prefix.size()) {
            converted_prefix = prefix;  // Never drop reading text the segments miss.
        } else {
            for (const ReadingSegment& segment : prefix_segments) {
                if (!segment.text.empty()) {
                    converted_prefix.append(segment.text);
                    continue;
                }
                const std::wstring_view segment_reading =
                    std::wstring_view(prefix).substr(segment.start, segment.length);
                const auto candidates = Convert(
                    segment_reading, std::wstring(preceding_context) + converted_prefix);
                converted_prefix.append(
                    candidates.empty() ? segment_reading : std::wstring_view(candidates.front().text));
            }
        }
        const std::wstring context = std::wstring(preceding_context) + converted_prefix;
        auto phrase_candidates = Suggest(phrase, Convert(phrase, context), phrase_romaji,
                                         finalize_romaji || !suffix.empty(), context);
        std::unordered_set<std::wstring> seen;
        for (auto& candidate : phrase_candidates) {
            candidate.text = converted_prefix + candidate.text + suffix;
            if (!candidate.corrected_reading.empty()) {
                candidate.corrected_reading = prefix + candidate.corrected_reading + suffix;
            }
            seen.insert(candidate.text);
        }
        for (auto& candidate : ordinary) {
            if (seen.insert(candidate.text).second) {
                phrase_candidates.push_back(std::move(candidate));
            } else if (!HasCandidateUiFlag(candidate.ui_flags, kCandidateUiCorrection)) {
                // A full-reading match owns its surface and metadata even when
                // the phrase-only repair happens to produce the same text.
                const auto duplicate = std::ranges::find(phrase_candidates, candidate.text, &ConversionCandidate::text);
                if (HasCandidateUiFlag(duplicate->ui_flags, kCandidateUiCorrection)) *duplicate = std::move(candidate);
            }
        }
        std::stable_partition(phrase_candidates.begin(), phrase_candidates.end(), [](const auto& candidate) {
            return !HasCandidateUiFlag(candidate.ui_flags, kCandidateUiCorrection);
        });
        return phrase_candidates;
    }
    const bool kana_input = reading.size() >= 3 && reading.size() <= kMaximumSegmentLength &&
        std::ranges::all_of(reading, [](wchar_t character) {
            return (character >= L'ぁ' && character <= L'ゖ') || character == L'ー';
        });
    RomajiComposer composer;
    if (romaji.size() <= 64) {
        for (const auto character : romaji) composer.Push(character);
    }
    // A stale key sequence must never add corrections to a different composition.
    const bool romaji_input = composer.CanCorrectRomaji(finalize_romaji) &&
        (finalize_romaji ? composer.FinalizedHiragana() : composer.CurrentText()) == reading;
    if (!kana_input && !romaji_input) {
        // Still offer curated common phrase predictions for 2-char hiragana prefixes
        // (e.g., あり -> ありがとうございます, よろ -> よろしくお願いします) right after #1/#2.
        if (settings_.prediction && reading.size() == 2 &&
            std::ranges::all_of(reading, [](wchar_t ch) {
                return (ch >= L'ぁ' && ch <= L'ゖ') || ch == L'ー';
            })) {
            auto phrases = CommonPhrasePredictionsFor(reading, 2);
            if (!phrases.empty()) {
                std::unordered_set<std::wstring> seen_short;
                for (const auto& candidate : ordinary) seen_short.insert(candidate.text);
                std::size_t insert_pos = (std::min)(ordinary.size(), std::size_t{2});
                for (auto& phrase_cand : phrases) {
                    if (seen_short.insert(phrase_cand.text).second) {
                        ordinary.insert(ordinary.begin() + static_cast<std::ptrdiff_t>(insert_pos++),
                                        std::move(phrase_cand));
                    }
                }
            }
        }
        return ordinary;
    }
    // BuildSegment may already contain corrections. Rebuild the combined pool
    // once, outside ordinary learning/reranking.
    std::erase_if(ordinary, [](const ConversionCandidate& candidate) {
        return HasCandidateUiFlag(candidate.ui_flags, kCandidateUiCorrection);
    });
    std::unordered_set<std::wstring> seen;
    for (const auto& candidate : ordinary) seen.insert(candidate.text);
    auto phrases = kana_input && settings_.prediction ? CommonPhrasePredictionsFor(reading, 2) : std::vector<ConversionCandidate>{};
    auto names = kana_input && settings_.prediction ? PredictProperNames(reading) : std::vector<ConversionCandidate>{};
    auto words = kana_input && settings_.prediction ? Predict(reading) : std::vector<ConversionCandidate>{};
    std::vector<ConversionCandidate> predictions;
    for (auto& phrase_cand : phrases) {
        if (seen.insert(phrase_cand.text).second) {
            predictions.push_back(std::move(phrase_cand));
        }
    }
    // Reserve one opportunity for each pool before taking a second name/word.
    for (std::size_t index = 0; index < (std::max)(names.size(), words.size()); ++index) {
        for (auto* pool : {&names, &words}) {
            if (index < pool->size() && seen.insert((*pool)[index].text).second) {
                predictions.push_back(std::move((*pool)[index]));
            }
            if (predictions.size() >= 4) break;
        }
        if (predictions.size() >= 4) break;
    }
    auto corrections = Correct(reading);
    if (romaji_input) {
        auto romaji_corrections = CorrectRomaji(romaji, finalize_romaji);
        corrections.insert(corrections.end(), std::make_move_iterator(romaji_corrections.begin()),
                           std::make_move_iterator(romaji_corrections.end()));
        std::ranges::sort(corrections, [](const ConversionCandidate& left, const ConversionCandidate& right) {
            if (left.score != right.score) return left.score < right.score;
            if (left.text != right.text) return left.text < right.text;
            return left.corrected_reading < right.corrected_reading;
        });
    }
    std::unordered_map<std::wstring, std::size_t> correction_readings;
    std::erase_if(corrections, [&](const ConversionCandidate& candidate) {
        if (seen.contains(candidate.text) || correction_readings[candidate.corrected_reading] >= 2) return true;
        seen.insert(candidate.text);
        ++correction_readings[candidate.corrected_reading];
        return false;
    });
    if (corrections.size() > kMaximumCorrectionCandidates) corrections.resize(kMaximumCorrectionCandidates);
    ordinary = MergeCorrections(reading, std::move(ordinary), std::move(corrections), preceding_context);
    auto corrected_predictions = PredictCorrected(reading, romaji, finalize_romaji);
    std::erase_if(corrected_predictions, [&](const ConversionCandidate& candidate) {
        return !seen.insert(candidate.text).second;
    });
    if (corrected_predictions.size() > 2) corrected_predictions.resize(2);
    std::vector<ConversionCandidate> result;
    result.reserve(ordinary.size() + predictions.size() + corrected_predictions.size());
    const auto take = [&](auto& source, std::size_t begin, std::size_t end) {
        for (std::size_t index = begin; index < end; ++index) {
            result.push_back(std::move(source[index]));
        }
    };
    const auto ordinary_head = (std::min)(ordinary.size(), phrases.empty() ? std::size_t{4} : std::size_t{2});
    const auto prediction_head = (std::min)(predictions.size(), std::size_t{2});
    take(ordinary, 0, ordinary_head);
    take(predictions, 0, prediction_head);
    take(ordinary, ordinary_head, ordinary.size());
    take(predictions, prediction_head, predictions.size());
    result.insert(result.end(),
                  std::make_move_iterator(corrected_predictions.begin()),
                  std::make_move_iterator(corrected_predictions.end()));
    // Completion of an edited reading must not bypass unchanged candidates
    // either. Preserve each group's order, including context-ranked repairs.
    std::stable_partition(result.begin(), result.end(), [](const auto& candidate) {
        return !HasCandidateUiFlag(candidate.ui_flags, kCandidateUiCorrection);
    });
    return result;
}

std::vector<ConversionCandidate> KanaKanjiConverter::MergeCorrections(
    std::wstring_view /*reading*/, std::vector<ConversionCandidate> ordinary,
    std::vector<ConversionCandidate> corrections, std::wstring_view preceding_context) const {
    if (corrections.empty()) return ordinary;
    const auto context = BuildContextSeed(preceding_context, this);
    const auto correction_cost = [&](const ConversionCandidate& candidate) {
        auto cost = candidate.comparison_cost.value_or(candidate.score);
        if (!context.Empty()) {
            cost += LanguageModelAdjustment(context.previous_two, context.previous, candidate.text) -
                    LanguageModelAdjustment({}, {}, candidate.text) +
                    ObjectVerbAffinity(context.object, candidate.text);
        }
        return cost;
    };
    std::stable_sort(corrections.begin(), corrections.end(), [&](const auto& left, const auto& right) {
        return correction_cost(left) < correction_cost(right);
    });
    std::unordered_set<std::wstring> seen;
    for (const auto& candidate : ordinary) seen.insert(candidate.text);
    std::erase_if(corrections, [&](const auto& candidate) { return !seen.insert(candidate.text).second; });
    // The user's unchanged reading takes priority over every inferred edit,
    // independently of dictionary, neural, learning, or context score scales.
    ordinary.insert(ordinary.end(), std::make_move_iterator(corrections.begin()),
                    std::make_move_iterator(corrections.end()));
    return ordinary;
}

std::vector<ConversionCandidate> KanaKanjiConverter::Correct(
    std::wstring_view reading, std::size_t maximum_candidates) const {
    if (!settings_.correction) return {};
    // Explicit conversion only: bounded one-edit lookups, never a dictionary scan
    // or a full conversion for every spelling. Keep short ambiguous input intact.
    if (!IsReady() || reading.size() < 4 || reading.size() > kMaximumSegmentLength ||
        maximum_candidates == 0 || !std::ranges::all_of(reading, [](wchar_t character) {
            return (character >= L'ぁ' && character <= L'ゖ') || character == L'ー';
        })) {
        return {};
    }
    maximum_candidates = (std::min)(maximum_candidates, kMaximumCorrectionCandidates);
    const std::wstring input(reading);
    {
        const std::scoped_lock lock(cache_mutex_);
        const auto cached = correction_cache_.find(input);
        if (cached != correction_cache_.end()) {
            auto result = cached->second;
            if (result.size() > maximum_candidates) result.resize(maximum_candidates);
            return result;
        }
    }

    const auto spellings = KanaCorrectionReadings(reading);
    auto results = RankCorrections(reading, spellings);
    {
        const std::scoped_lock lock(cache_mutex_);
        if (correction_cache_.size() >= kMaximumPredictionCacheEntries) correction_cache_.clear();
        correction_cache_.insert_or_assign(input, results);
    }
    if (results.size() > maximum_candidates) results.resize(maximum_candidates);
    return results;
}

std::vector<ConversionCandidate> KanaKanjiConverter::CorrectRomaji(
    std::wstring_view input, bool finalize, std::size_t maximum_candidates) const {
    if (!settings_.correction) return {};
    if (!IsReady() || maximum_candidates == 0 || input.size() < 5 || input.size() > 64) return {};
    RomajiComposer composer;
    for (const auto character : input) composer.Push(character);
    if (!composer.CanCorrectRomaji(finalize)) return {};
    const std::wstring key = (finalize ? L"F" : L"T") + composer.CorrectionInput();
    maximum_candidates = (std::min)(maximum_candidates, kMaximumCorrectionCandidates);
    {
        const std::scoped_lock lock(cache_mutex_);
        const auto cached = romaji_correction_cache_.find(key);
        if (cached != romaji_correction_cache_.end()) {
            auto result = cached->second;
            if (result.size() > maximum_candidates) result.resize(maximum_candidates);
            return result;
        }
    }
    const auto reading = finalize ? composer.FinalizedHiragana() : composer.CurrentText();
    auto results = RankCorrections(reading, RomajiComposer::CorrectionReadings(composer.CorrectionInput(), finalize));
    {
        const std::scoped_lock lock(cache_mutex_);
        if (romaji_correction_cache_.size() >= kMaximumPredictionCacheEntries) romaji_correction_cache_.clear();
        romaji_correction_cache_.insert_or_assign(key, results);
    }
    if (results.size() > maximum_candidates) results.resize(maximum_candidates);
    return results;
}

std::vector<ConversionCandidate> KanaKanjiConverter::RankCorrections(
    std::wstring_view reading, const std::unordered_map<std::wstring, std::int64_t>& spellings) const {
    std::unordered_set<std::wstring> exact_surfaces;
    for (const auto& entry : Lookup(reading, false)) exact_surfaces.insert(entry.text);
    std::vector<ConversionCandidate> results;
    for (const auto& [spelling, penalty] : spellings) {
        // Thousands of misses must not evict the normal typing lookup cache.
        for (const auto& entry : Lookup(spelling, false)) {
            if (!IsContentPos(entry.pos) ||
                (entry.flags & (kPrefixFlag | kSuffixFlag | kGrammaticalKanaFlag)) != 0 ||
                exact_surfaces.contains(entry.text)) {
                continue;
            }
            // Use the same proper-name preference as prefix prediction and a
            // unigram prior: raw lexical cost alone favors rare homophones.
            const std::int64_t proper_name_bonus =
                entry.pos == kPosProperNoun && spelling.size() >= 4 ? 6000 : 0;
            ConversionCandidate candidate{
                entry.text, static_cast<std::int64_t>(entry.cost) + penalty - proper_name_bonus +
                    LanguageModelAdjustment({}, {}, entry.text)};
            candidate.ui_flags = kCandidateUiCorrection |
                (entry.pos == kPosProperNoun ? kCandidateUiProperNoun : kCandidateUiNone);
            candidate.corrected_reading = spelling;
            // Use the same costs as an unedited whole-word candidate. The
            // proper-name pool bonus is not evidence that the input was wrong.
            candidate.comparison_cost = static_cast<std::int64_t>(entry.cost) + penalty +
                ConnectionCost(bos_context_class_, entry.left_context) +
                ConnectionCost(entry.right_context, bos_context_class_) - ExactMatchBonus(spelling.size()) +
                LanguageModelAdjustment({}, {}, entry.text);
            results.push_back(std::move(candidate));
        }
    }
    std::ranges::sort(results, [](const ConversionCandidate& left, const ConversionCandidate& right) {
        if (left.score != right.score) return left.score < right.score;
        if (left.text != right.text) return left.text < right.text;
        return left.corrected_reading < right.corrected_reading;
    });
    std::unordered_set<std::wstring> seen;
    std::unordered_map<std::wstring, std::size_t> reading_counts;
    std::erase_if(results, [&](const ConversionCandidate& candidate) {
        // Leave room for other corrected readings, not four rare homophones.
        if (seen.contains(candidate.text) || reading_counts[candidate.corrected_reading] >= 2) {
            return true;
        }
        seen.insert(candidate.text);
        ++reading_counts[candidate.corrected_reading];
        return false;
    });
    if (results.size() > kMaximumCorrectionCandidates) results.resize(kMaximumCorrectionCandidates);
    return results;
}

std::vector<ConversionCandidate> KanaKanjiConverter::PredictContinuation(
    std::wstring_view reading, std::size_t maximum_candidates) const {
    if (!HasLanguageModel() || reading.size() < 2 || maximum_candidates == 0) {
        return {};
    }
    const std::wstring cache_key(reading);
    {
        const std::scoped_lock lock(cache_mutex_);
        const auto cached = continuation_cache_.find(cache_key);
        if (cached != continuation_cache_.end()) {
            std::vector<ConversionCandidate> result = cached->second;
            if (result.size() > maximum_candidates) {
                result.resize(maximum_candidates);
            }
            return result;
        }
    }

    std::wstring converted_context;
    for (const ReadingSegment& segment : SegmentReading(reading)) {
        if (segment.text.empty()) {
            return {};
        }
        converted_context.append(segment.text);
    }
    if (converted_context.empty() || IsClauseBoundary(converted_context.back())) {
        return {};
    }

    struct ContinuationState final {
        std::wstring suffix;
        std::wstring previous;
        std::wstring current;
        std::int64_t score = 0;
    };
    const auto continuations = [this](
                                   std::string_view prefix,
                                   std::uint32_t first,
                                   std::uint32_t count,
                                   std::size_t maximum) {
        std::vector<std::pair<std::wstring, std::int16_t>> result;
        const std::size_t record_header =
            (language_model_version_ == kBackoffLanguageModelVersion &&
             first < unigram_count_ + bigram_count_)
                ? 6
                : 4;
        std::uint32_t lower = 0;
        std::uint32_t upper = count;
        while (lower < upper) {
            const std::uint32_t middle = lower + (upper - lower) / 2;
            std::uint32_t offset = 0;
            std::uint16_t key_size = 0;
            if (!ReadValue(
                    language_model_data_,
                    language_model_size_,
                    kLanguageModelHeaderSize +
                        sizeof(std::uint32_t) * (first + middle),
                    offset) ||
                !ReadValue(language_model_data_, language_model_size_, offset, key_size) ||
                offset + record_header + key_size > language_model_size_) {
                return result;
            }
            const std::string_view stored(
                reinterpret_cast<const char*>(language_model_data_ + offset + record_header),
                key_size);
            if (stored < prefix) {
                lower = middle + 1;
            } else {
                upper = middle;
            }
        }
        for (std::uint32_t index = lower;
             index < count && result.size() < maximum;
             ++index) {
            std::uint32_t offset = 0;
            std::uint16_t key_size = 0;
            std::int16_t adjustment = 0;
            if (!ReadValue(
                    language_model_data_,
                    language_model_size_,
                    kLanguageModelHeaderSize +
                        sizeof(std::uint32_t) * (first + index),
                    offset) ||
                !ReadValue(language_model_data_, language_model_size_, offset, key_size) ||
                !ReadValue(language_model_data_, language_model_size_, offset + 2, adjustment) ||
                offset + record_header + key_size > language_model_size_) {
                break;
            }
            const std::string_view stored(
                reinterpret_cast<const char*>(language_model_data_ + offset + record_header),
                key_size);
            if (!stored.starts_with(prefix)) {
                break;
            }
            const std::string_view tail = stored.substr(prefix.size());
            std::wstring next = FromUtf8(tail.data(), tail.size());
            const bool numeric = !next.empty() &&
                std::ranges::all_of(next, [](wchar_t character) {
                    return std::iswdigit(character) != 0;
                });
            if (!next.empty() && !numeric && next.size() <= 16 &&
                !IsClauseBoundary(next.front())) {
                result.emplace_back(std::move(next), adjustment);
            }
        }
        std::ranges::sort(result, [](const auto& left, const auto& right) {
            return left.second != right.second ? left.second < right.second
                                               : left.first < right.first;
        });
        return result;
    };

    std::vector<ContinuationState> frontier;
    const std::size_t context_start =
        converted_context.size() > 12 ? converted_context.size() - 12 : 0;
    for (std::size_t start = context_start;
         start + 1 < converted_context.size();
         ++start) {
        for (std::size_t split = start + 1;
             split < converted_context.size();
             ++split) {
            std::wstring_view first = std::wstring_view(converted_context).substr(
                start, split - start);
            std::wstring_view second =
                std::wstring_view(converted_context).substr(split);
            std::string prefix = ToUtf8(first);
            prefix.push_back('\x1f');
            prefix.append(ToUtf8(second));
            prefix.push_back('\x1f');
            for (auto& [next, adjustment] : continuations(
                     prefix,
                     unigram_count_ + bigram_count_,
                     trigram_count_,
                     8)) {
                UNREFERENCED_PARAMETER(adjustment);
                frontier.push_back(
                    {next,
                     std::wstring(second),
                     next,
                     LanguageModelAdjustment(first, second, next)});
            }
        }
    }
    for (std::size_t start = context_start; start < converted_context.size(); ++start) {
        const std::wstring_view previous =
            std::wstring_view(converted_context).substr(start);
        std::string prefix = ToUtf8(previous);
        prefix.push_back('\x1f');
        for (auto& [next, adjustment] :
             continuations(prefix, unigram_count_, bigram_count_, 8)) {
            UNREFERENCED_PARAMETER(adjustment);
            frontier.push_back(
                {next,
                 std::wstring(previous),
                 next,
                 LanguageModelAdjustment({}, previous, next)});
        }
    }

    std::vector<ConversionCandidate> results;
    for (int depth = 0; depth < 3 && !frontier.empty(); ++depth) {
        std::ranges::sort(frontier, [](const ContinuationState& left, const ContinuationState& right) {
            return left.score != right.score ? left.score < right.score
                                             : left.suffix < right.suffix;
        });
        if (frontier.size() > 32) {
            frontier.resize(32);
        }
        std::vector<ContinuationState> next_frontier;
        for (const ContinuationState& state : frontier) {
            results.push_back({
                converted_context + state.suffix,
                state.score,
                {},
                0,
                kCandidateUiPrediction});
            if (depth == 2) {
                continue;
            }
            std::string prefix = ToUtf8(state.previous);
            prefix.push_back('\x1f');
            prefix.append(ToUtf8(state.current));
            prefix.push_back('\x1f');
            for (auto& [next, adjustment] : continuations(
                     prefix,
                     unigram_count_ + bigram_count_,
                     trigram_count_,
                     4)) {
                UNREFERENCED_PARAMETER(adjustment);
                next_frontier.push_back(
                    {state.suffix + next,
                     state.current,
                     next,
                     state.score + LanguageModelAdjustment(
                                       state.previous, state.current, next)});
            }
        }
        frontier = std::move(next_frontier);
    }
    std::ranges::sort(results, [](const ConversionCandidate& left, const ConversionCandidate& right) {
        if (left.score != right.score) {
            return left.score < right.score;
        }
        return left.text < right.text;
    });
    std::unordered_set<std::wstring> seen;
    std::erase_if(results, [&seen](const ConversionCandidate& candidate) {
        return !seen.insert(candidate.text).second;
    });
    if (results.size() > kMaximumCandidates) {
        results.resize(kMaximumCandidates);
    }
    {
        const std::scoped_lock lock(cache_mutex_);
        if (continuation_cache_.size() >= kMaximumPredictionCacheEntries) {
            continuation_cache_.clear();
        }
        continuation_cache_.insert_or_assign(cache_key, results);
    }
    if (results.size() > maximum_candidates) {
        results.resize(maximum_candidates);
    }
    return results;
}

constexpr std::int64_t kNextWordTokenCost = 5000;
constexpr std::int64_t kNextWordMaxFirstStepScore = -3750;
constexpr std::int64_t kNextWordMaxNextStepScore = -3400;
constexpr std::int64_t kNextWordMaxFinalScore = 950;
constexpr std::int64_t kNextWordMaxScoreGap = 1150;
constexpr std::size_t kNextWordMaxScan = 1024;

[[nodiscard]] bool IsNextWordKanjiChar(wchar_t ch) noexcept {
    return (ch >= L'一' && ch <= L'鿿') || ch == L'々';
}

[[nodiscard]] bool IsNextWordKatakanaChar(wchar_t ch) noexcept {
    return ch >= L'ァ' && ch <= L'ヺ';
}

[[nodiscard]] bool EndsWithSentenceEnding(std::wstring_view text) noexcept {
    if (text.empty()) return true;
    const wchar_t last = text.back();
    const auto cp = static_cast<std::uint32_t>(last);
    // On Windows (UTF-16), supplementary emoji end with surrogate code units (0xD800..0xDFFF).
    if ((cp >= 0xD800U && cp <= 0xDFFFU) || (cp >= 0x2600U && cp <= 0x27BFU) || cp == 0xFE0FU) {
        return true;
    }
    constexpr std::wstring_view closing_symbols = L"」』）)】》”’…‥〜～♪☆★";
    if (closing_symbols.find(last) != std::wstring_view::npos) {
        return true;
    }

    static constexpr std::wstring_view kPoliteEndings[] = {
        L"です", L"ます", L"でした", L"ました", L"ません", L"ましょう",
        L"ください", L"下さい", L"くださいませ", L"なさい", L"ませ",
        L"ございます", L"ございました", L"いたします", L"いたしました", L"致します", L"致しました",
    };
    for (const std::wstring_view ending : kPoliteEndings) {
        if (text.ends_with(ending)) return true;
    }

    static constexpr std::wstring_view kPoliteStems[] = {
        L"です", L"ます", L"でした", L"ました", L"ません", L"ましょう", L"ください", L"下さい",
    };
    static constexpr std::wstring_view kFinalParticles[] = {
        L"よね", L"よな", L"かな", L"かも", L"ね", L"よ", L"か", L"わ", L"な", L"の", L"ぞ", L"ぜ",
    };
    for (const std::wstring_view particle : kFinalParticles) {
        if (text.size() > particle.size() && text.ends_with(particle)) {
            const std::wstring_view stem = text.substr(0, text.size() - particle.size());
            for (const std::wstring_view polite : kPoliteStems) {
                if (stem.ends_with(polite)) return true;
            }
        }
    }

    static constexpr std::wstring_view kStandaloneClosings[] = {
        L"こんにちは", L"こんばんは", L"さようなら", L"さよなら", L"ただいま", L"おやすみ", L"バイバイ",
    };
    for (const std::wstring_view closing : kStandaloneClosings) {
        if (text.ends_with(closing)) return true;
    }

    static constexpr std::wstring_view kCasualEndings[] = {
        L"だよね", L"だよな", L"だね", L"だよ", L"だな", L"だわ", L"だぞ", L"だぜ", L"だか",
        L"よね", L"よな", L"かな", L"かも",
        L"たかな", L"たかも", L"たね", L"たよ", L"たか",
        L"ないかな", L"ないかも", L"ないね", L"ないよ", L"ないか",
        L"ているね", L"ているよ", L"てるね", L"てるよ", L"てね", L"てよ",
        L"ちゃうね", L"ちゃうよ",
        L"んだよ", L"んだね", L"んだ", L"のか", L"のね", L"のよ", L"んね",
        L"でしょう", L"でしょ", L"だろう", L"だろ", L"じゃん", L"っけ", L"ってば",
        L"かった",
    };
    for (const std::wstring_view ending : kCasualEndings) {
        if (text.size() >= ending.size() + 1 && text.ends_with(ending)) return true;
    }

    if (text.size() >= 3) {
        if ((text.ends_with(L"した") && text != L"あした") ||
            text.ends_with(L"った") || text.ends_with(L"んだ")) {
            return true;
        }
        static constexpr std::wstring_view kKanjiPastEndings[] = {
            L"べた", L"いた", L"えた", L"きた", L"みた", L"れた", L"せた",
            L"げた", L"けた", L"めた", L"てた", L"でた", L"ねた",
        };
        const wchar_t before_two = text[text.size() - 3];
        if (IsNextWordKanjiChar(before_two)) {
            for (const std::wstring_view ending : kKanjiPastEndings) {
                if (text.ends_with(ending)) return true;
            }
        }
        if (last == L'だ') {
            const wchar_t prev = text[text.size() - 2];
            if (IsNextWordKanjiChar(prev) || IsNextWordKatakanaChar(prev) || prev == L'ん') {
                return true;
            }
        }
    }

    if (text.size() >= 2) {
        constexpr std::wstring_view single_final_particles = L"よねわぞぜ";
        if (single_final_particles.find(last) != std::wstring_view::npos) {
            return true;
        }
    }
    return false;
}

[[nodiscard]] bool EndsCompleteNextWordSuggestion(
    std::wstring_view last_token, std::wstring_view suggestion) noexcept {
    if (suggestion.empty() || last_token.empty()) return false;
    constexpr std::wstring_view leading_fragments = L"ぁぃぅぇぉゃゅょゎっーァィゥェォャュョッ";
    if (leading_fragments.find(suggestion.front()) != std::wstring_view::npos) return false;
    const wchar_t last = last_token.back();
    if (IsNextWordKanjiChar(last) || (IsNextWordKatakanaChar(last) && last != L'ッ') ||
        (last >= L'A' && last <= L'Z') || (last >= L'a' && last <= L'z')) {
        return true;
    }
    constexpr std::wstring_view u_row = L"うくすつぬふむゆるぐずづぶぷ";
    if (u_row.find(last) != std::wstring_view::npos) return true;
    static constexpr std::wstring_view closers[] = {
        L"た", L"だ", L"ね", L"よ", L"か", L"な", L"の", L"ん", L"たい", L"ない", L"て", L"で",
        L"に", L"を", L"は", L"が", L"と", L"も", L"へ", L"から", L"まで", L"より", L"けど",
        L"けれど", L"たら", L"なら", L"ば", L"わ", L"ぞ", L"や", L"ので", L"のに", L"ため",
        L"です"};
    return std::ranges::find(closers, last_token) != std::end(closers);
}

std::vector<ConversionCandidate> KanaKanjiConverter::PredictNext(
    std::wstring_view committed_text, std::size_t maximum_candidates) const {
    if (!HasLanguageModel() || committed_text.empty() || maximum_candidates == 0) {
        return {};
    }
    const wchar_t tail_char = committed_text.back();
    if (tail_char == L'。' || tail_char == L'！' || tail_char == L'？' ||
        tail_char == L'!' || tail_char == L'?' || tail_char == L'．' ||
        tail_char == L'\n' || tail_char == L'\r' || tail_char == L' ' ||
        tail_char == L'　' || tail_char == L'\t' || IsClauseBoundary(tail_char)) {
        return {};
    }

    // Limit to the trailing clause (up to 12 chars after the last punctuation).
    std::size_t clause_start = committed_text.size();
    while (clause_start > 0 && !IsClauseBoundary(committed_text[clause_start - 1]) &&
           committed_text[clause_start - 1] != L' ' &&
           committed_text[clause_start - 1] != L'　' &&
           committed_text[clause_start - 1] != L'\n' &&
           committed_text[clause_start - 1] != L'\r') {
        --clause_start;
    }
    const std::wstring_view clause = committed_text.substr(clause_start);
    if (clause.empty() || EndsWithSentenceEnding(clause)) {
        return {};
    }
    const std::wstring_view context =
        clause.size() > 12 ? clause.substr(clause.size() - 12) : clause;

    const auto continuations = [this](
                                   std::string_view prefix,
                                   std::uint32_t first,
                                   std::uint32_t count,
                                   std::size_t maximum,
                                   std::wstring_view lm_first,
                                   std::wstring_view lm_second) {
        std::vector<std::pair<std::wstring, std::int64_t>> result;
        const std::size_t record_header =
            (language_model_version_ == kBackoffLanguageModelVersion &&
             first < unigram_count_ + bigram_count_)
                ? 6
                : 4;
        std::uint32_t lower = 0;
        std::uint32_t upper = count;
        while (lower < upper) {
            const std::uint32_t middle = lower + (upper - lower) / 2;
            std::uint32_t offset = 0;
            std::uint16_t key_size = 0;
            if (!ReadValue(
                    language_model_data_,
                    language_model_size_,
                    kLanguageModelHeaderSize +
                        sizeof(std::uint32_t) * (first + middle),
                    offset) ||
                !ReadValue(language_model_data_, language_model_size_, offset, key_size) ||
                offset + record_header + key_size > language_model_size_) {
                return result;
            }
            const std::string_view stored(
                reinterpret_cast<const char*>(language_model_data_ + offset + record_header),
                key_size);
            if (stored < prefix) {
                lower = middle + 1;
            } else {
                upper = middle;
            }
        }
        std::size_t scanned = 0;
        for (std::uint32_t index = lower;
             index < count && scanned < kNextWordMaxScan;
             ++index, ++scanned) {
            std::uint32_t offset = 0;
            std::uint16_t key_size = 0;
            std::int16_t adjustment = 0;
            if (!ReadValue(
                    language_model_data_,
                    language_model_size_,
                    kLanguageModelHeaderSize +
                        sizeof(std::uint32_t) * (first + index),
                    offset) ||
                !ReadValue(language_model_data_, language_model_size_, offset, key_size) ||
                !ReadValue(language_model_data_, language_model_size_, offset + 2, adjustment) ||
                offset + record_header + key_size > language_model_size_) {
                break;
            }
            UNREFERENCED_PARAMETER(adjustment);
            const std::string_view stored(
                reinterpret_cast<const char*>(language_model_data_ + offset + record_header),
                key_size);
            if (!stored.starts_with(prefix)) {
                break;
            }
            const std::string_view tail = stored.substr(prefix.size());
            std::wstring next = FromUtf8(tail.data(), tail.size());
            const bool numeric = !next.empty() &&
                std::ranges::all_of(next, [](wchar_t character) {
                    return std::iswdigit(character) != 0;
                });
            if (!next.empty() && !numeric && next.size() <= 12 &&
                !IsClauseBoundary(next.front())) {
                const std::int64_t step_score = LanguageModelAdjustment(lm_first, lm_second, next);
                result.emplace_back(std::move(next), step_score);
            }
        }
        std::ranges::sort(result, [](const auto& left, const auto& right) {
            return left.second != right.second ? left.second < right.second
                                               : left.first < right.first;
        });
        if (result.size() > maximum) {
            result.resize(maximum);
        }
        return result;
    };

    struct NextState final {
        std::wstring text;
        std::wstring previous;
        std::wstring current;
        std::int64_t score = 0;
    };
    std::vector<NextState> frontier;
    for (std::size_t start = 0; start + 1 < context.size(); ++start) {
        for (std::size_t split = start + 1; split < context.size(); ++split) {
            const std::wstring_view first = context.substr(start, split - start);
            const std::wstring_view second = context.substr(split);
            std::string prefix = ToUtf8(first);
            prefix.push_back('\x1f');
            prefix.append(ToUtf8(second));
            prefix.push_back('\x1f');
            for (auto& [next, step_score] : continuations(
                     prefix, unigram_count_ + bigram_count_, trigram_count_, 8, first, second)) {
                if (step_score > kNextWordMaxFirstStepScore) continue;
                frontier.push_back({next, std::wstring(second), next, step_score});
            }
        }
        if (!frontier.empty()) {
            break;
        }
    }
    for (std::size_t start = 0; start + 2 <= context.size(); ++start) {
        const std::wstring_view previous = context.substr(start);
        std::string prefix = ToUtf8(previous);
        prefix.push_back('\x1f');
        for (auto& [next, step_score] :
             continuations(prefix, unigram_count_, bigram_count_, 8, {}, previous)) {
            if (step_score > kNextWordMaxFirstStepScore) continue;
            frontier.push_back({next, std::wstring(previous), next, step_score});
        }
        if (!frontier.empty()) {
            break;
        }
    }

    std::vector<ConversionCandidate> results;
    for (int depth = 0; depth < 3 && !frontier.empty(); ++depth) {
        std::ranges::sort(frontier, [](const NextState& left, const NextState& right) {
            return left.score != right.score ? left.score < right.score
                                             : left.text < right.text;
        });
        if (frontier.size() > 16) {
            frontier.resize(16);
        }
        std::vector<NextState> next_frontier;
        for (const NextState& state : frontier) {
            const std::int64_t final_score =
                state.score + kNextWordTokenCost * (depth + 1);
            if (EndsCompleteNextWordSuggestion(state.current, state.text) &&
                final_score <= kNextWordMaxFinalScore) {
                results.push_back({state.text, final_score, {}, 0, kCandidateUiPrediction});
            }
            if (depth == 2) {
                continue;
            }
            std::string prefix = ToUtf8(state.previous);
            prefix.push_back('\x1f');
            prefix.append(ToUtf8(state.current));
            prefix.push_back('\x1f');
            for (auto& [next, delta] : continuations(
                     prefix,
                     unigram_count_ + bigram_count_,
                     trigram_count_,
                     4,
                     state.previous,
                     state.current)) {
                if (delta > kNextWordMaxNextStepScore || state.text.size() + next.size() > 12) {
                    continue;
                }
                next_frontier.push_back(
                    {state.text + next, state.current, next, state.score + delta});
            }
        }
        frontier = std::move(next_frontier);
    }

    std::ranges::sort(results, [](const ConversionCandidate& left, const ConversionCandidate& right) {
        return left.score != right.score ? left.score < right.score
                                         : left.text < right.text;
    });
    std::unordered_set<std::wstring> seen;
    std::erase_if(results, [&seen](const ConversionCandidate& candidate) {
        return !seen.insert(candidate.text).second;
    });
    if (!results.empty()) {
        const std::int64_t cutoff = results.front().score + kNextWordMaxScoreGap;
        std::erase_if(results, [cutoff](const ConversionCandidate& candidate) {
            return candidate.score > cutoff;
        });
    }
    if (results.size() > maximum_candidates) {
        results.resize(maximum_candidates);
    }
    return results;
}

std::vector<ReadingSegment> KanaKanjiConverter::SegmentReading(
    std::wstring_view reading, std::wstring_view preceding_context) const {
    if (reading.empty()) {
        return {};
    }

    std::vector<ReadingSegment> result;
    std::size_t clause_start = 0;
    // Clause punctuation resets the context; a symbol such as 」 or ・ does
    // not, so 「…」を keeps the quoted words as the particle's context.
    std::wstring context(preceding_context);
    const auto append_clause = [this, reading, &context, &result](
                                   std::size_t start, std::size_t end) {
        if (start >= end) {
            return;
        }
        const std::wstring_view clause_reading = reading.substr(start, end - start);
        std::wstring key = context;
        key.push_back(L'\x1f');
        key.append(clause_reading);
        std::vector<ReadingSegment> clause;
        bool cached = false;
        {
            const std::scoped_lock lock(cache_mutex_);
            if (const auto found = clause_cache_.find(key); found != clause_cache_.end()) {
                clause = found->second;
                cached = true;
            }
        }
        if (!cached) {
            clause = SegmentReadingClause(clause_reading, context);
            const std::scoped_lock lock(cache_mutex_);
            if (clause_cache_.size() >= kMaximumClauseCacheEntries) clause_cache_.clear();
            clause_cache_.insert_or_assign(std::move(key), clause);
        }
        for (ReadingSegment& segment : clause) {
            segment.start += start;
            context.append(segment.text.empty()
                ? reading.substr(segment.start, segment.length)
                : std::wstring_view(segment.text));
            result.push_back(std::move(segment));
        }
    };

    for (std::size_t position = 0; position < reading.size(); ++position) {
        const bool symbol = IsSymbolBoundary(reading[position]);
        if (!symbol && !IsClauseBoundary(reading[position])) {
            continue;
        }
        append_clause(clause_start, position);
        if (symbol) {
            context.push_back(reading[position]);
        } else {
            context.clear();
        }
        // An empty text means the clause was not analyzed (whole-reading
        // fallback). Appending punctuation there would make the punctuation
        // the segment's preferred surface and drop the clause from display.
        if (!symbol && !result.empty() && !result.back().text.empty() &&
            result.back().start + result.back().length == position) {
            ++result.back().length;
            result.back().text.push_back(reading[position]);
        } else {
            result.push_back({position, 1, std::wstring(1, reading[position])});
        }
        clause_start = position + 1;
    }
    append_clause(clause_start, reading.size());
    return result;
}

std::vector<ReadingSegment> KanaKanjiConverter::SegmentReadingClause(
    std::wstring_view reading, std::wstring_view preceding_context) const {
    if (reading.empty()) {
        return {};
    }

    const auto whole_reading = [reading]() {
        return std::vector<ReadingSegment>{{0, reading.size(), {}}};
    };
    if (!IsReady()) {
        return whole_reading();
    }

    struct Token final {
        std::size_t start = 0;
        std::size_t end = 0;
        std::uint8_t flags = 0;
        std::uint8_t pos = kPosOther;
        std::uint8_t morphology = 0;
        std::uint8_t forms = 0;
        std::uint8_t left_context = kNoContext;
        std::uint8_t right_context = kNoContext;
        std::wstring text;

        bool operator==(const Token&) const = default;
    };
    struct SegmentationPath final {
        std::wstring text;
        std::int64_t score = 0;
        std::int64_t raw_score = 0;
        std::vector<Token> tokens;
        bool last_segment_was_grammatical = false;
        std::uint8_t last_pos = kPosOther;
        std::uint8_t last_particle_hint = kParticleHintNone;
        std::uint8_t last_morphology = 0;
        std::uint8_t last_forms = 0;
        std::uint8_t conjunctive_source_forms = 0;
        std::uint8_t last_right_context = kNoContext;
        std::wstring last_noun;
        std::wstring object;
        bool honorific_stem = false;
        std::wstring previous_two_token;
        std::wstring previous_token;
        std::wstring previous_three_token;
        std::wstring previous_four_token;
        std::array<std::int64_t, kRerankerFeatureCount> features{};
        std::uint64_t diversity_signature = kDiversityHashSeed;
        std::uint64_t lexical_diversity_signature = kDiversityHashSeed;
        bool uses_lexical_expansion = false;
        std::wstring neural_structure_steps;
        bool has_invalid_inflection_split = false;
    };

    const std::size_t beam_width = BeamWidthForLength(reading.size());
    const std::size_t ordinary_candidate_limit = CandidateLimitForLength(reading.size());
    const auto prune = [](std::vector<SegmentationPath>& paths, std::size_t limit, bool final_position = false) {
        std::ranges::sort(paths, [](const SegmentationPath& left, const SegmentationPath& right) {
            if (left.text == right.text &&
                left.uses_lexical_expansion != right.uses_lexical_expansion) {
                return !left.uses_lexical_expansion;
            }
            if (left.score != right.score) {
                return left.score < right.score;
            }
            return left.text < right.text;
        });
        if (final_position) {
            std::unordered_set<std::wstring> seen;
            std::erase_if(paths, [&seen](const SegmentationPath& path) {
                return !seen.insert(path.text).second;
            });
        } else {
            std::unordered_set<std::wstring> seen;
            std::erase_if(paths, [&seen](const SegmentationPath& path) {
                const bool predicate_stem =
                    (path.last_pos == kPosVerb || path.last_pos == kPosAdjective) &&
                    (HasForm(path.last_forms, kFormContinuative) ||
                     HasForm(path.last_forms, kFormIrrealis));
                const unsigned state =
                    (predicate_stem ? 1U : 0U) | (path.honorific_stem ? 2U : 0U);
                std::wstring key = path.text;
                if (state != 0U) {
                    key.push_back(static_cast<wchar_t>(L'\x1c' + state));
                }
                return !seen.insert(std::move(key)).second;
            });
        }
        std::vector<SegmentationPath> baseline;
        std::vector<SegmentationPath> lexical_expansion;
        baseline.reserve(paths.size());
        lexical_expansion.reserve(kLexicalExpansionReservePaths);
        for (SegmentationPath& path : paths) {
            (path.uses_lexical_expansion ? lexical_expansion : baseline)
                .push_back(std::move(path));
        }
        RetainWithStructuralDiversityReserve(baseline, limit);
        RetainWithDiversityReserve(lexical_expansion, kLexicalExpansionReservePaths);
        paths = std::move(baseline);
        for (SegmentationPath& path : lexical_expansion) {
            paths.push_back(std::move(path));
        }
        std::ranges::sort(paths, [](const SegmentationPath& left, const SegmentationPath& right) {
            if (left.score != right.score) {
                return left.score < right.score;
            }
            return left.text < right.text;
        });
    };

    const ContextSeed context_seed = BuildContextSeed(preceding_context, this);
    const bool continues_context = ContinuesContext(preceding_context);
    std::vector<std::vector<SegmentationPath>> beams(reading.size() + 1);
    SegmentationPath initial_path;
    initial_path.object = context_seed.object;
    initial_path.previous_two_token = context_seed.previous_two;
    initial_path.previous_token = context_seed.previous;
    initial_path.last_pos = ContinuationPos(continues_context, context_seed);
    beams[0].push_back(std::move(initial_path));
    for (std::size_t position = 0; position < reading.size(); ++position) {
        if (beams[position].empty()) {
            continue;
        }
        prune(beams[position], beam_width);
        const std::size_t last = (std::min)(reading.size(), position + kMaximumSegmentLength);
        for (std::size_t end = position + 1; end <= last; ++end) {
            const std::wstring_view span_reading = reading.substr(position, end - position);
            auto entries = Lookup(span_reading);
            if (entries.empty()) {
                if (ShouldSynthesizeNumericSpan(reading, position, end)) {
                    DictionaryCandidate numeral{
                        std::wstring(span_reading), 1000, 0, kPosNoun, 0, 0,
                        kNoContext, kNoContext};
                    for (const DictionaryCandidate& sample : Lookup(L"いち")) {
                        if (sample.text == L"一") {
                            numeral.pos = sample.pos;
                            numeral.morphology = sample.morphology;
                            numeral.forms = sample.forms;
                            numeral.left_context = sample.left_context;
                            numeral.right_context = sample.right_context;
                            break;
                        }
                    }
                    entries.push_back(std::move(numeral));
                } else if (end - position == 1 &&
                           IsNumericSuffixSymbol(span_reading.front())) {
                    entries.push_back(
                        {std::wstring(span_reading), 1500, 0, kPosSuffix, 0, 0,
                         kNoContext, kNoContext});
                } else if (end - position == 1 &&
                           IsPassThroughNumericSymbol(span_reading.front())) {
                    entries.push_back(
                        {std::wstring(span_reading), 2000, 0, kPosSymbol, 0, 0,
                         kNoContext, kNoContext});
                } else if (ShouldSynthesizeUnknownKatakana(span_reading)) {
                    const std::int32_t synth_cost =
                        7500 + static_cast<std::int32_t>(span_reading.size() - 3) * 4000;
                    entries.push_back(
                        {RomajiComposer::ToKatakana(span_reading), synth_cost, 0, kPosNoun, 0, 0,
                         kNoContext, kNoContext});
                }
            }
            if (IsNumericRangeProlongedMark(reading, position, end)) {
                entries.insert(
                    entries.begin(),
                    {L"～", -2000, 0, kPosSuffix, 0, 0, kNoContext, kNoContext});
                if (std::ranges::find(entries, L"ー", &DictionaryCandidate::text) == entries.end()) {
                    entries.push_back(
                        {L"ー", 2500, 0, kPosSuffix, 0, 0, kNoContext, kNoContext});
                }
            }
            const bool has_numeral_beam = position > 0 && (end - position) <= 3 &&
                std::ranges::any_of(beams[position], [](const SegmentationPath& p) {
                    return Detail(p.last_morphology) == kDetailNumeral;
                });
            const std::size_t base_limit = CandidateLimitForSpan(reading.size(), end - position);
            const std::size_t entry_count = (std::min)(
                entries.size(),
                has_numeral_beam ? (std::max)(base_limit, std::size_t{32}) : base_limit);
            for (const SegmentationPath& path : beams[position]) {
                const bool allow_mid_prefix =
                    path.last_pos == kPosParticle && !path.text.empty() &&
                    IsCaseOrTopicParticleChar(path.text.back()) && end < reading.size();
                for (std::size_t index = 0; index < entry_count; ++index) {
                    const DictionaryCandidate& entry = entries[index];
                    const bool whole_exact = position == 0 && end == reading.size();
                    if (((entry.flags & kPrefixFlag) != 0 && position != 0 && !allow_mid_prefix) ||
                        (!whole_exact && (entry.flags & kSuffixFlag) != 0 && position == 0 && !continues_context) ||
                        (!whole_exact && (entry.flags & kGrammaticalKanaFlag) != 0 && position == 0 &&
                         !continues_context && !IsClauseInitialParticle(entry.pos, entry.text))) {
                        continue;
                    }
                    SegmentationPath next = path;
                    const std::int64_t penalty = next.tokens.empty() ? 0 : kAdditionalSegmentPenalty;
                    const bool grammatical =
                        (entry.flags & kGrammaticalKanaFlag) != 0 &&
                        entry.text == reading.substr(position, end - position);
                    const std::int64_t grammatical_bonus =
                        !next.last_segment_was_grammatical && (position != 0 || continues_context)
                            ? GrammaticalKanaBonus(
                                  grammatical, next.last_pos, entry.text)
                            : 0;
                    const std::int64_t structure_cost =
                        whole_exact
                            ? -ExactMatchBonus(reading.size())
                            : (penalty + ContentLengthBonus(entry.pos, end - position));
                    const std::int64_t connection_cost = ConnectionCost(
                        next.tokens.empty() ? (continues_context ? kNoContext : bos_context_class_)
                                            : next.last_right_context,
                        entry.left_context);
                    const bool after_number = !path.previous_token.empty() &&
                        (IsNumericDigit(path.previous_token.back()) ||
                         IsNumericSuffixSymbol(path.previous_token.back()));
                    const bool is_kanji_suffix =
                        (entry.pos == kPosSuffix || (entry.flags & kSuffixFlag) != 0) &&
                        entry.text != span_reading &&
                        MaximumKatakanaRun(entry.text) == 0;
                    const std::int64_t suffix_after_number_bonus =
                        (!whole_exact && after_number && is_kanji_suffix) ? -5000 : 0;
                    std::int64_t grammar_cost = whole_exact ? 0 : (-grammatical_bonus + suffix_after_number_bonus + TransitionCost(
                        next.last_pos,
                        entry.pos,
                        next.tokens.empty() && !continues_context,
                        next.last_particle_hint));
                    if (!whole_exact &&
                        next.last_pos == kPosAdjective &&
                        entry.text == L"て" &&
                        path.previous_token.ends_with(L"し")) {
                        continue;
                    }
                    if (!whole_exact) {
                        grammar_cost += ContinuationStartCost(next.tokens.empty(), continues_context, entry.pos);
                        const std::uint8_t transition_forms =
                            Detail(next.last_morphology) == kDetailParticleConjunctive &&
                                    next.conjunctive_source_forms != 0
                                ? next.conjunctive_source_forms
                                : next.last_forms;
                        const auto detailed_transition = DetailedTransitionCost(
                            next.last_pos,
                            next.last_morphology,
                            transition_forms,
                            path.previous_token,
                            entry.pos,
                            entry.morphology,
                            entry.text, end == reading.size(),
                            end < reading.size() ? reading[end] : L'\0');
                        grammar_cost += detailed_transition;
                        next.has_invalid_inflection_split |=
                            detailed_transition >= kInvalidInflectionSplitPenalty;
                    }
                    const bool honorific_suru = !whole_exact && IsHonorificSuru(
                        next.honorific_stem, entry.pos, entry.text);
                    if (honorific_suru) {
                        grammar_cost -= 8500;
                    }
                    const std::int64_t semantic_cost =
                        ObjectVerbAffinity(next.object, entry.text);
                    const std::int64_t frequency_baseline =
                        (whole_exact && HasLanguageModel()) ? kUnknownUnigramAdjustment : 0;
                    const std::int64_t language_model_cost = LanguageModelAdjustment(
                        path.previous_two_token,
                        path.previous_token,
                        entry.text,
                        path.previous_three_token,
                        path.previous_four_token) - frequency_baseline;
                    next.text.append(entry.text);
                    const std::int64_t step_raw_cost =
                        entry.cost + connection_cost + grammar_cost +
                        semantic_cost + language_model_cost + structure_cost;
                    next.raw_score += step_raw_cost;
                    next.features[kFeatureWordCost] += entry.cost;
                    next.features[kFeatureConnectionCost] += connection_cost;
                    next.features[kFeatureGrammarCost] += grammar_cost;
                    next.features[kFeatureLanguageModel] += language_model_cost;
                    next.features[kFeatureSemanticCost] += semantic_cost;
                    next.features[kFeatureStructureCost] += structure_cost;
                    next.score = HasReranker() ? RerankerScore(next.features) : next.raw_score;
                    next.diversity_signature = AppendDiversityToken(
                        path.diversity_signature,
                        end - position,
                        entry.pos,
                        entry.morphology,
                        entry.forms);
                    next.lexical_diversity_signature = AppendLexicalDiversityToken(
                        path.lexical_diversity_signature,
                        end - position,
                        entry.pos,
                        entry.text);
                    next.uses_lexical_expansion =
                        path.uses_lexical_expansion || index >= ordinary_candidate_limit;
                    next.tokens.push_back(
                        {position, end, entry.flags, entry.pos, entry.morphology, entry.forms,
                         entry.left_context, entry.right_context, entry.text});
                    AppendNeuralStructureStep(
                        next.neural_structure_steps,
                        end - position,
                        entry.flags,
                        entry.pos,
                        entry.morphology,
                        entry.forms,
                        entry.text);
                    next.last_segment_was_grammatical = grammatical;
                    next.last_pos = entry.pos;
                    next.last_particle_hint = ParticleHint(entry.pos, entry.text);
                    next.last_morphology = entry.morphology;
                    next.last_forms = entry.forms;
                    next.conjunctive_source_forms =
                        Detail(entry.morphology) == kDetailParticleConjunctive &&
                                (path.last_pos == kPosVerb ||
                                 path.last_pos == kPosAdjective)
                            ? path.last_forms
                            : 0;
                    next.last_right_context = entry.right_context;
                    if (entry.pos == kPosNoun || entry.pos == kPosProperNoun) {
                        next.last_noun = entry.text;
                    } else if (IsContentPos(entry.pos)) {
                        next.last_noun.clear();
                    }
                    if (next.last_particle_hint == kParticleHintObject) {
                        next.object = path.last_noun;
                    } else if (entry.pos == kPosVerb || entry.pos == kPosAdjective ||
                               entry.pos == kPosInterjection) {
                        next.object.clear();
                    }
                    next.honorific_stem = IsHonorificPrefix(entry.pos, entry.text) ||
                                          (path.honorific_stem &&
                                           CanContinueHonorificStem(
                                               entry.pos,
                                               entry.morphology,
                                               entry.forms) &&
                                           !honorific_suru);
                    next.previous_two_token = path.previous_token;
                    next.previous_token = entry.text;
                    if (phrase_count_ != 0) {
                        next.previous_four_token = path.previous_three_token;
                        next.previous_three_token = path.previous_two_token;
                    }
                    beams[end].push_back(std::move(next));
                }
            }
            if (beams[end].size() > (beam_width + kLexicalExpansionReservePaths) * 4) {
                prune(beams[end], beam_width);
            }
        }
    }

    if (beams.back().empty()) {
        return whole_reading();
    }
    for (SegmentationPath& path : beams.back()) {
        const std::int64_t end_connection =
            ConnectionCost(path.last_right_context, bos_context_class_);
        path.raw_score += end_connection;
        path.features[kFeatureConnectionCost] += end_connection;
        path.score = HasReranker() ? RerankerScore(path.features) : path.raw_score;
    }
    prune(beams.back(), kMaximumCandidates, true);
    if (beams.back().size() > kMaximumCandidates) {
        beams.back().resize(kMaximumCandidates);
    }

    if (HasNeuralReranker()) {
        std::vector<std::wstring> neural_surfaces;
        std::vector<std::wstring> neural_structures;
        std::vector<NeuralCandidateView> views;
        neural_surfaces.reserve(beams.back().size());
        neural_structures.reserve(beams.back().size());
        views.reserve(beams.back().size());
        for (const SegmentationPath& path : beams.back()) {
            neural_surfaces.push_back(path.text);
            neural_structures.push_back(BuildNeuralStructure(path.neural_structure_steps));
        }
        for (std::size_t index = 0; index < beams.back().size(); ++index) {
            views.push_back({
                neural_surfaces[index],
                beams.back()[index].features,
                neural_structures[index],
                beams.back()[index].has_invalid_inflection_split});
        }
        const std::vector<NeuralRerankerScores> neural_scores =
            ScoreNeuralGroup(reading, preceding_context, views);
        const bool use_neural = ShouldUseNeuralReranker(
            reading, preceding_context, neural_surfaces, neural_scores, neural_structures);
        for (std::size_t index = 0; index < beams.back().size(); ++index) {
            beams.back()[index].score = ScaleNeuralScore(
                use_neural ? neural_scores[index].neural : neural_scores[index].linear);
        }
        std::ranges::sort(beams.back(), [](const SegmentationPath& left, const SegmentationPath& right) {
            if (left.score != right.score) return left.score < right.score;
            return left.text < right.text;
        });
    }
    if (HasTransformerReranker() &&
        (reading.size() >= 3 || (reading.size() >= 2 && !preceding_context.empty())) &&
        beams.back().size() >= 2) {
        const float alpha = transformer_blend_override_ >= 0.0F
            ? transformer_blend_override_
            : transformer_reranker_.BlendAlpha();
        if (alpha > 0.0F) {
            const std::size_t top_k = (std::min)(beams.back().size(), std::size_t{4});
            double mean1 = 0.0;
            for (std::size_t i = 0; i < top_k; ++i) {
                mean1 += static_cast<double>(beams.back()[i].score);
            }
            mean1 /= static_cast<double>(top_k);
            double var1 = 0.0;
            for (std::size_t i = 0; i < top_k; ++i) {
                const double d = static_cast<double>(beams.back()[i].score) - mean1;
                var1 += d * d;
            }
            const double std1 = std::sqrt(var1 / static_cast<double>(top_k));
            std::vector<double> z1(top_k, 0.0);
            if (std1 > 1e-6) {
                for (std::size_t i = 0; i < top_k; ++i) {
                    z1[i] = -(static_cast<double>(beams.back()[i].score) - mean1) / std1;
                }
            }
            const double max_margin = preceding_context.empty() ? 1.25 : 1.60;
            if ((z1[0] - z1[1]) < max_margin) {
                std::vector<double> t_raw(top_k, 0.0);
                double mean2 = 0.0;
                for (std::size_t i = 0; i < top_k; ++i) {
                    t_raw[i] = static_cast<double>(
                        transformer_reranker_.Score(preceding_context, beams.back()[i].text));
                    mean2 += t_raw[i];
                }
                mean2 /= static_cast<double>(top_k);
                double var2 = 0.0;
                for (double v : t_raw) {
                    const double d = v - mean2;
                    var2 += d * d;
                }
                const double std2 = std::sqrt(var2 / static_cast<double>(top_k));

                std::vector<std::pair<std::size_t, double>> scored;
                scored.reserve(top_k);
                for (std::size_t i = 0; i < top_k; ++i) {
                    const double z2 = std2 > 1e-6 ? (t_raw[i] - mean2) / std2 : 0.0;
                    scored.emplace_back(i, z1[i] + static_cast<double>(alpha) * z2);
                }
                std::ranges::sort(scored, [](const auto& a, const auto& b) {
                    return a.second > b.second;
                });
                std::vector<std::int64_t> original_scores;
                original_scores.reserve(top_k);
                for (std::size_t i = 0; i < top_k; ++i) {
                    original_scores.push_back(beams.back()[i].score);
                }
                for (std::size_t rank = 0; rank < top_k; ++rank) {
                    beams.back()[scored[rank].first].score = original_scores[rank];
                }
                std::ranges::sort(beams.back(), [](const SegmentationPath& left, const SegmentationPath& right) {
                    if (left.score != right.score) return left.score < right.score;
                    return left.text < right.text;
                });
            }
        }
    }
    if (beams.back().empty() || beams.back().front().tokens.empty()) {
        return whole_reading();
    }
    if (beams.back().front().text != reading &&
        PrecedingContextCompletesKanaWord(
            preceding_context, reading, beams.back().front().text)) {
        return {{0, reading.size(), std::wstring(reading)}};
    }

    std::vector<ReadingSegment> segments;
    const std::vector<Token>& tokens = beams.back().front().tokens;
    std::size_t group_start = tokens.front().start;
    std::wstring group_text;
    bool boundary_after_grammar = false;
    std::uint8_t previous_pos = kPosOther;
    std::uint8_t previous_forms = 0;
    bool honorific_stem = false;
    for (const Token& token : tokens) {
        const bool grammatical = IsGrammaticalPos(token.pos);
        const bool suffix = token.pos == kPosSuffix || (token.flags & kSuffixFlag) != 0;
        const bool dependent_inflection =
            Detail(token.morphology) == kDetailAdjectiveDependent &&
            (previous_pos == kPosVerb || previous_pos == kPosAdjective) &&
            HasForm(previous_forms, kFormIrrealis);
        const bool honorific_suru = IsHonorificSuru(
            honorific_stem, token.pos, token.text);
        const bool content_boundary = !dependent_inflection &&
            !honorific_suru &&
            (previous_pos == kPosVerb || previous_pos == kPosAdjective) &&
            IsContentPos(token.pos);
        if ((boundary_after_grammar && !grammatical && !suffix) || content_boundary) {
            segments.push_back({group_start, token.start - group_start, std::move(group_text)});
            group_start = token.start;
            group_text.clear();
            boundary_after_grammar = false;
        }
        group_text.append(token.text);
        if (grammatical) {
            boundary_after_grammar = true;
        }
        previous_pos = token.pos;
        previous_forms = token.forms;
        honorific_stem = IsHonorificPrefix(token.pos, token.text) ||
                         (honorific_stem &&
                          CanContinueHonorificStem(
                              token.pos, token.morphology, token.forms) &&
                          !honorific_suru);
    }
    segments.push_back({group_start, reading.size() - group_start, std::move(group_text)});

    // On long multi-segment clauses, the full-clause beam can prune local
    // homophone/katakana winners (e.g., 画像を登用し -> 画像を盗用し, もー区が -> モークが,
    // 官板脇の -> 甲板脇の). Refine each segment with its exact converted left
    // context and right-boundary LM continuity.
    if (segments.size() >= 3 && reading.size() >= 14) {
        std::wstring left_context(preceding_context);
        for (std::size_t si = 0; si < segments.size(); ++si) {
            const std::wstring_view seg_reading =
                reading.substr(segments[si].start, segments[si].length);
            if (seg_reading.size() >= 2 && seg_reading.size() <= 16) {
                const auto local = Convert(seg_reading, left_context, 8, 24);
                if (!local.empty() && local.front().text != segments[si].text) {
                    const auto& best = local.front();
                    const bool degrades_to_kana =
                        best.text == seg_reading && segments[si].text != seg_reading;
                    const bool replaces_intentional_hiragana =
                        segments[si].text == seg_reading;
                    if (!degrades_to_kana && !replaces_intentional_hiragana) {
                        const auto cur_it = std::ranges::find(
                            local, segments[si].text, &ConversionCandidate::text);
                        bool accept = (cur_it == local.end());
                        if (!accept && seg_reading.size() >= 4) {
                            const std::int64_t margin =
                                HasNeuralReranker() ? 1500 : 2500;
                            if (best.score + margin < cur_it->score) {
                                accept = true;
                            }
                        }
                        if (accept) {
                            segments[si].text = best.text;
                        }
                    }
                }
            }
            left_context.append(segments[si].text);
            if (left_context.size() > 32) {
                left_context.erase(0, left_context.size() - 32);
            }
        }
    }
    for (ReadingSegment& segment : segments) {
        if (const auto arabic = ArabicNumeralVariant(segment.text);
            arabic.has_value() && ShouldPromoteArabicNumeralToTop1(segment.text, *arabic)) {
            segment.text = *arabic;
        }
    }
    return segments;
}

std::vector<KanaKanjiConverter::DictionaryCandidate> KanaKanjiConverter::Lookup(
    std::wstring_view reading, bool use_cache) const {
    std::vector<DictionaryCandidate> results;
    if (!IsReady()) {
        return results;
    }
    const std::wstring cache_key(reading);
    if (use_cache) {
        const std::scoped_lock lock(cache_mutex_);
        const auto cached = lookup_cache_.find(cache_key);
        if (cached != lookup_cache_.end()) {
            return cached->second;
        }
    }
    const auto cache_results = [this, &cache_key, use_cache](
                                   const std::vector<DictionaryCandidate>& value) {
        if (!use_cache) return;
        const std::scoped_lock lock(cache_mutex_);
        if (lookup_cache_.size() >= kMaximumLookupCacheEntries) {
            lookup_cache_.clear();
        }
        lookup_cache_.insert_or_assign(cache_key, value);
    };
    const std::string key = ToUtf8(reading);
    if (key.empty()) {
        return results;
    }

    std::uint32_t lower = 0;
    std::uint32_t upper = group_count_;
    std::size_t found_offset = 0;
    while (lower < upper) {
        const std::uint32_t middle = lower + (upper - lower) / 2;
        std::uint32_t group_offset = 0;
        if (!ReadValue(
                data_, size_, dictionary_header_size_ + sizeof(std::uint32_t) * middle,
                group_offset)) {
            return {};
        }
        std::uint16_t reading_size = 0;
        if (!ReadValue(data_, size_, group_offset, reading_size) ||
            group_offset + 4 + reading_size > size_) {
            return {};
        }
        const auto* stored_key = reinterpret_cast<const char*>(data_ + group_offset + 4);
        const std::string_view stored(stored_key, reading_size);
        const int comparison = stored.compare(key);
        if (comparison < 0) {
            lower = middle + 1;
        } else if (comparison > 0) {
            upper = middle;
        } else {
            found_offset = group_offset;
            break;
        }
    }
    if (found_offset != 0) {
        std::uint16_t reading_size = 0;
        std::uint16_t candidate_count = 0;
        if (!ReadValue(data_, size_, found_offset, reading_size) ||
            !ReadValue(data_, size_, found_offset + 2, candidate_count)) {
            return {};
        }
        std::size_t position = found_offset + 4 + reading_size;
        results.reserve(candidate_count);
        for (std::uint16_t index = 0; index < candidate_count; ++index) {
            std::int32_t cost = 0;
            std::uint16_t surface_size = 0;
            std::uint8_t flags = 0;
            std::uint8_t pos = 0;
            std::uint8_t morphology = 0;
            std::uint8_t forms = 0;
            std::uint8_t left_context = kNoContext;
            std::uint8_t right_context = kNoContext;
            const std::size_t fixed_size =
                dictionary_version_ == kFormatVersion ? 12 : 10;
            if (!ReadValue(data_, size_, position, cost) ||
                !ReadValue(data_, size_, position + 4, surface_size) ||
                !ReadValue(data_, size_, position + 6, flags) ||
                !ReadValue(data_, size_, position + 7, pos) || pos > kMaximumPos ||
                !ReadValue(data_, size_, position + 8, morphology) ||
                !ReadValue(data_, size_, position + 9, forms) ||
                (dictionary_version_ == kFormatVersion &&
                 (!ReadValue(data_, size_, position + 10, left_context) ||
                  !ReadValue(data_, size_, position + 11, right_context) ||
                  left_context >= connection_class_count_ ||
                  right_context >= connection_class_count_)) ||
                position + fixed_size + surface_size > size_) {
                return {};
            }
            const auto* surface = reinterpret_cast<const char*>(data_ + position + fixed_size);
            std::wstring text = FromUtf8(surface, surface_size);
            // Ligature kana (ゟ, ヿ) from older dictionaries; the generator now drops them.
            if (!text.empty() && text.find_first_of(L"ゟヿ") == std::wstring::npos &&
                !IsReadingTooShort(reading, text, pos)) {
                results.push_back(
                    {std::move(text), cost, flags, pos, morphology, forms,
                     left_context, right_context});
            }
            position += fixed_size + surface_size;
        }
    }
    if (user_dictionary_ != nullptr) {
        const auto user_matches = user_dictionary_->LookupExact(reading);
        for (const auto& entry : user_matches) {
            const bool already_present = std::ranges::any_of(
                results, [&](const DictionaryCandidate& existing) {
                    return existing.text == entry.surface;
                });
            if (already_present) {
                continue;
            }
            const std::uint8_t pos =
                entry.pos == L"固有名詞" ? kPosProperNoun : kPosNoun;
            results.push_back({entry.surface, 1500, 0, pos, 0, 0, kNoContext, kNoContext});
        }
    }
    cache_results(results);
    return results;
}

std::int64_t KanaKanjiConverter::ConnectionCost(
    std::uint8_t previous_right, std::uint8_t current_left) const noexcept {
    if (!HasConnectionCosts() || previous_right >= connection_class_count_ ||
        current_left >= connection_class_count_) {
        return 0;
    }
    const std::size_t index =
        static_cast<std::size_t>(previous_right) * connection_class_count_ + current_left;
    std::int16_t cost = 0;
    if (!ReadValue(data_, size_, connection_offset_ + index * sizeof(cost), cost)) {
        return 0;
    }
    return static_cast<std::int64_t>(cost) * kConnectionCostScalePercent / 100;
}

std::int64_t KanaKanjiConverter::RerankerScore(
    const std::array<std::int64_t, kRerankerFeatureCount>& features) const noexcept {
    if (!HasReranker()) {
        std::int64_t score = 0;
        for (const std::int64_t feature : features) score += feature;
        return score;
    }
    std::int64_t weighted = 0;
    for (std::size_t index = 0; index < features.size(); ++index) {
        weighted += features[index] * reranker_weights_[index];
    }
    return weighted / kRerankerWeightScale;
}

float KanaKanjiConverter::LinearNeuralScore(
    const std::array<std::int64_t, kRerankerFeatureCount>& features) const noexcept {
    if (!HasNeuralReranker()) {
        return static_cast<float>(RerankerScore(features));
    }
    float installed_score = 0.0F;
    for (std::size_t index = 0; index < features.size(); ++index) {
        installed_score += static_cast<float>(features[index]) * neural_linear_weights_[index];
    }
    return installed_score / neural_base_scale_;
}

KanaKanjiConverter::NeuralRerankerScores KanaKanjiConverter::NeuralScores(
    std::wstring_view reading,
    std::wstring_view preceding_context,
    std::wstring_view surface,
    const std::array<std::int64_t, kRerankerFeatureCount>& features,
    std::wstring_view structure,
    bool has_invalid_inflection_split) const {
    if (!HasNeuralReranker()) {
        const float fallback = static_cast<float>(RerankerScore(features));
        return {fallback, fallback};
    }

    std::array<float, kNeuralNumericFeatureCount> numerical{};
    float base_score = 0.0F;
    float installed_score = 0.0F;
    for (std::size_t index = 0; index < features.size(); ++index) {
        numerical[index] = static_cast<float>(features[index]);
        base_score += numerical[index];
        installed_score += numerical[index] * neural_linear_weights_[index];
    }
    numerical[6] = base_score;
    numerical[7] = static_cast<float>((std::min)(UnicodeLength(reading), std::size_t{48})) / 24.0F;
    numerical[8] = static_cast<float>((std::min)(UnicodeLength(surface), std::size_t{48})) / 24.0F;
    numerical[9] = surface == reading ? 1.0F : 0.0F;
    numerical[10] = KanjiRatio(surface);

    std::array<float, kNeuralInputSize> input{};
    for (std::size_t index = 0; index < numerical.size(); ++index) {
        input[index] = std::clamp(
            (numerical[index] - neural_numerical_mean_[index]) /
                neural_numerical_std_[index],
            -8.0F,
            8.0F);
    }
    std::array<float, kNeuralHashDimension> hashed{};
    AddHashedNgrams(hashed, 'r', reading);
    AddHashedNgrams(hashed, 'c', surface);
    const std::wstring_view neural_context = NeuralContextSuffix(preceding_context);
    if (neural_reranker_version_ >= kContextNeuralRerankerVersion &&
        !neural_context.empty()) {
        AddHashedNgrams(hashed, 'p', neural_context);
    }
    if (neural_reranker_version_ >= kStructuralNeuralRerankerVersion &&
        !structure.empty()) {
        AddHashedNgrams(hashed, 'm', structure);
    }
    std::ranges::copy(hashed, input.begin() + kNeuralNumericFeatureCount);

    float residual = 0.0F;
    for (std::size_t hidden_index = 0; hidden_index < kNeuralHiddenSize; ++hidden_index) {
        float activation = neural_first_bias_[hidden_index];
        for (std::size_t input_index = 0; input_index < input.size(); ++input_index) {
            const std::size_t weight_index = input_index * kNeuralHiddenSize + hidden_index;
            activation += input[input_index] *
                static_cast<float>(neural_first_weights_[weight_index]) * neural_first_scale_;
        }
        residual += std::tanh(activation) *
            static_cast<float>(neural_output_weights_[hidden_index]) * neural_output_scale_;
    }
    const float linear = installed_score / neural_base_scale_;
    // A residual may demote an explicitly invalid split, but must not cancel
    // its grammatical penalty. Do not add another penalty or remove candidates.
    if (has_invalid_inflection_split) residual = (std::max)(0.0F, residual);
    return {linear, linear + residual};
}

std::vector<KanaKanjiConverter::NeuralRerankerScores> KanaKanjiConverter::ScoreNeuralGroup(
    std::wstring_view reading,
    std::wstring_view preceding_context,
    std::span<const NeuralCandidateView> candidates) const {
    std::vector<NeuralRerankerScores> results;
    results.reserve(candidates.size());
    if (candidates.empty()) return results;

    if (!HasNeuralReranker() ||
        neural_reranker_version_ < kMultiDomainNeuralRerankerVersion) {
        for (const NeuralCandidateView& candidate : candidates) {
            results.push_back(NeuralScores(
                reading,
                preceding_context,
                candidate.surface,
                candidate.features,
                candidate.structure,
                candidate.has_invalid_inflection_split));
        }
        return results;
    }

    const std::size_t count = candidates.size();
    const std::size_t numeric_count = neural_numeric_count_;
    const std::size_t hash_dim = neural_hash_dimension_;
    const std::size_t hidden_size = neural_hidden_size_;
    const std::size_t input_size = numeric_count + hash_dim;

    std::vector<float> linear_scores(count, 0.0F);
    std::vector<std::size_t> surface_lengths(count, 0);
    std::array<std::int64_t, kRerankerFeatureCount> min_features;
    min_features.fill((std::numeric_limits<std::int64_t>::max)());
    for (std::size_t index = 0; index < count; ++index) {
        linear_scores[index] = LinearNeuralScore(candidates[index].features);
        surface_lengths[index] = UnicodeLength(candidates[index].surface);
        for (std::size_t f = 0; f < kRerankerFeatureCount; ++f) {
            min_features[f] = (std::min)(min_features[f], candidates[index].features[f]);
        }
    }

    std::vector<std::size_t> order(count);
    for (std::size_t index = 0; index < count; ++index) order[index] = index;
    std::ranges::sort(order, [&](std::size_t left, std::size_t right) {
        if (linear_scores[left] != linear_scores[right]) {
            return linear_scores[left] < linear_scores[right];
        }
        return candidates[left].surface < candidates[right].surface;
    });
    const std::size_t linear_winner = order.front();
    const float min_linear = linear_scores[linear_winner];
    const std::size_t linear_winner_len = surface_lengths[linear_winner];
    std::vector<float> linear_rank_norm(count, 0.0F);
    if (count > 1) {
        const float denom = static_cast<float>(count - 1);
        for (std::size_t rank = 0; rank < count; ++rank) {
            linear_rank_norm[order[rank]] = static_cast<float>(rank) / denom;
        }
    }

    const float reading_len_feat =
        static_cast<float>((std::min)(UnicodeLength(reading), std::size_t{48})) / 24.0F;
    const std::wstring_view neural_context = NeuralContextSuffix(preceding_context);
    const std::vector<std::string> context_chars =
        neural_context.empty() ? std::vector<std::string>{} : Utf8Characters(neural_context);

    std::vector<float> shared_hashed(hash_dim, 0.0F);
    AddHashedNgramsIndependent(shared_hashed, 'r', reading);
    if (!neural_context.empty()) {
        AddHashedNgramsIndependent(shared_hashed, 'p', neural_context);
    }

    std::vector<float> input(input_size, 0.0F);
    std::vector<float> hidden(hidden_size, 0.0F);
    std::array<float, kNeuralV7NumericFeatureCount> numerical{};

    for (std::size_t index = 0; index < count; ++index) {
        const NeuralCandidateView& candidate = candidates[index];
        float base_score = 0.0F;
        for (std::size_t f = 0; f < kRerankerFeatureCount; ++f) {
            numerical[f] = static_cast<float>(candidate.features[f]);
            base_score += numerical[f];
            numerical[11 + f] = static_cast<float>(candidate.features[f] - min_features[f]);
        }
        numerical[6] = base_score;
        numerical[7] = reading_len_feat;
        numerical[8] =
            static_cast<float>((std::min)(surface_lengths[index], std::size_t{48})) / 24.0F;
        numerical[9] = candidate.surface == reading ? 1.0F : 0.0F;
        numerical[10] = KanjiRatio(candidate.surface);
        numerical[17] = linear_scores[index] - min_linear;
        numerical[18] = KatakanaRatio(candidate.surface);
        numerical[19] = HiraganaRatio(candidate.surface);
        numerical[20] =
            (static_cast<float>(surface_lengths[index]) -
             static_cast<float>(linear_winner_len)) / 12.0F;
        numerical[21] = linear_rank_norm[index];

        for (std::size_t i = 0; i < numeric_count; ++i) {
            input[i] = std::clamp(
                (numerical[i] - neural_v7_numerical_mean_[i]) /
                    neural_v7_numerical_std_[i],
                -8.0F,
                8.0F);
        }
        std::span<float> hashed_span(input.data() + numeric_count, hash_dim);
        std::copy(shared_hashed.begin(), shared_hashed.end(), hashed_span.begin());
        AddHashedNgramsIndependent(hashed_span, 'c', candidate.surface);
        if (!candidate.structure.empty()) {
            AddHashedNgramsIndependent(hashed_span, 'm', candidate.structure);
        }
        if (!context_chars.empty()) {
            AddCrossBoundaryHashes(hashed_span, context_chars, candidate.surface);
        }

        std::copy(
            neural_v7_first_bias_.begin(), neural_v7_first_bias_.end(), hidden.begin());
        for (std::size_t input_index = 0; input_index < input_size; ++input_index) {
            const float value = input[input_index];
            if (value == 0.0F) continue;
            const float scaled = value * neural_first_scale_;
            const std::int8_t* row =
                neural_v7_first_weights_.data() + input_index * hidden_size;
            for (std::size_t h = 0; h < hidden_size; ++h) {
                hidden[h] += scaled * static_cast<float>(row[h]);
            }
        }
        float residual = 0.0F;
        for (std::size_t h = 0; h < hidden_size; ++h) {
            residual += std::tanh(hidden[h]) *
                static_cast<float>(neural_v7_output_weights_[h]) * neural_output_scale_;
        }
        if (candidate.has_invalid_inflection_split) {
            residual = (std::max)(0.0F, residual);
        }
        const float linear = linear_scores[index];
        results.push_back({linear, linear + residual});
    }
    // Keep explicitly invalid splits behind every valid candidate that already
    // beat them under the linear score, even when the residual demotes those
    // valid alternatives relative to the top candidate.
    for (std::size_t index = 0; index < count; ++index) {
        if (!candidates[index].has_invalid_inflection_split) continue;
        float floor_score = results[index].neural;
        for (std::size_t other = 0; other < count; ++other) {
            if (candidates[other].has_invalid_inflection_split) continue;
            if (results[other].linear < results[index].linear) {
                const float required = results[other].neural + 1e-4F;
                if (required > floor_score) floor_score = required;
            }
        }
        results[index].neural = floor_score;
    }
    return results;
}

bool KanaKanjiConverter::ShouldUseNeuralReranker(
    std::wstring_view reading,
    std::wstring_view preceding_context,
    std::span<const std::wstring> surfaces,
    std::span<const NeuralRerankerScores> scores,
    std::span<const std::wstring> structures) const {
    if (surfaces.empty() || surfaces.size() != scores.size()) return false;
    const auto better = [&surfaces, &scores](
                            std::size_t left, std::size_t right, bool neural) {
        const float left_value = neural ? scores[left].neural : scores[left].linear;
        const float right_value = neural ? scores[right].neural : scores[right].linear;
        return left_value != right_value
            ? left_value < right_value
            : surfaces[left] < surfaces[right];
    };
    std::size_t linear_winner = 0;
    std::size_t neural_winner = 0;
    for (std::size_t index = 1; index < scores.size(); ++index) {
        if (better(index, linear_winner, false)) linear_winner = index;
        if (better(index, neural_winner, true)) neural_winner = index;
    }
    if (linear_winner == neural_winner) return true;
    // Sparse training data can prefer unrelated homophones over a productive
    // prefix + noun compound. Preserve the core winner for this structure,
    // while allowing the model to choose between equally licensed compounds.
    const auto nominal_compound = [](std::wstring_view structure) {
        // BuildNeuralStructure: four summary fields, then six groups of
        // (field marker, first token, second token). POS is group 1, detail 2.
        if (structure.size() != 22 || structure[0] != 0xe002) return false;
        return structure[7] == 0xef01 && structure[8] == 0xe140 + kPosPrefix &&
               structure[9] == 0xe140 + kPosNoun && structure[10] == 0xef02 &&
               IsNominalDetail(static_cast<std::uint8_t>(structure[12] - 0xe180));
    };
    if (structures.size() == surfaces.size() &&
        nominal_compound(structures[linear_winner]) &&
        !nominal_compound(structures[neural_winner])) return false;
    const bool protect_linear_kana =
        (neural_gate_flags_ & kNeuralGateProtectLinearKana) != 0 &&
        surfaces[linear_winner] == reading;
    if (protect_linear_kana) return false;
    // The neural reranker's KatakanaRatio feature can override common short
    // non-katakana words/verbs with 1-2 character katakana homophones (e.g.,
    // 減るかも -> ヘルかも, 減る -> ヘル, 寝る -> ネル, 掘る -> ホル), or force
    // a high-penalty katakana rewrite (e.g., 態度な -> タイド名). Preserve
    // the core linear winner in those cases.
    if (MaximumKatakanaRun(surfaces[linear_winner]) == 0) {
        const std::size_t neural_katakana_run = MaximumKatakanaRun(surfaces[neural_winner]);
        const float katakana_linear_penalty =
            scores[neural_winner].linear - scores[linear_winner].linear;
        if ((neural_katakana_run > 0 && neural_katakana_run <= 2) ||
            (neural_katakana_run >= 3 && katakana_linear_penalty > 0.50F &&
             KanjiRatio(surfaces[neural_winner]) < KanjiRatio(surfaces[linear_winner]))) {
            return false;
        }
    }

    const float neural_gain =
        scores[linear_winner].neural - scores[neural_winner].neural;
    const float linear_penalty =
        scores[neural_winner].linear - scores[linear_winner].linear;
    if ((neural_gate_flags_ & kNeuralGateLearnedCandidateGroup) == 0) {
        return neural_gain >= neural_gate_minimum_gain_ &&
            linear_penalty <= neural_gate_maximum_penalty_;
    }

    const auto winner_margin = [&scores](std::size_t winner, bool neural) {
        float second = std::numeric_limits<float>::infinity();
        for (std::size_t index = 0; index < scores.size(); ++index) {
            if (index == winner) continue;
            const float value = neural ? scores[index].neural : scores[index].linear;
            second = (std::min)(second, value);
        }
        if (!std::isfinite(second)) return 0.0F;
        const float first = neural ? scores[winner].neural : scores[winner].linear;
        return (std::max)(0.0F, second - first);
    };
    const std::wstring_view context = NeuralContextSuffix(preceding_context);
    std::array<float, kNeuralGateFeatureCount> features{
        (std::max)(0.0F, neural_gain),
        (std::max)(0.0F, linear_penalty),
        winner_margin(neural_winner, true),
        winner_margin(linear_winner, false),
        static_cast<float>((std::min)(surfaces.size(), std::size_t{24})) / 24.0F,
        static_cast<float>((std::min)(UnicodeLength(reading), std::size_t{48})) / 24.0F,
        static_cast<float>((std::min)(UnicodeLength(context), std::size_t{16})) / 16.0F,
        static_cast<float>(
            (std::min)(UnicodeLength(surfaces[linear_winner]), std::size_t{48})) / 24.0F,
        static_cast<float>(
            (std::min)(UnicodeLength(surfaces[neural_winner]), std::size_t{48})) / 24.0F,
        surfaces[linear_winner] == reading ? 1.0F : 0.0F,
        surfaces[neural_winner] == reading ? 1.0F : 0.0F,
        KanjiRatio(surfaces[neural_winner]) - KanjiRatio(surfaces[linear_winner]),
    };
    float confidence = neural_gate_bias_;
    for (std::size_t index = 0; index < features.size(); ++index) {
        confidence +=
            (features[index] - neural_gate_mean_[index]) /
            neural_gate_std_[index] * neural_gate_weights_[index];
    }
    return confidence >= neural_gate_threshold_;
}

void KanaKanjiConverter::ApplyNeuralReranker(
    std::wstring_view reading,
    std::wstring_view preceding_context,
    std::vector<ConversionCandidate>& candidates) const {
    if (candidates.empty()) return;
    std::vector<std::wstring> surfaces;
    std::vector<std::wstring> structures;
    std::vector<NeuralCandidateView> views;
    std::vector<std::size_t> candidate_indices;
    surfaces.reserve(candidates.size());
    structures.reserve(candidates.size());
    views.reserve(candidates.size());
    candidate_indices.reserve(candidates.size());
    for (std::size_t index = 0; index < candidates.size(); ++index) {
        const ConversionCandidate& candidate = candidates[index];
        if (candidate.score == (std::numeric_limits<std::int64_t>::max)()) continue;
        surfaces.push_back(candidate.text);
        structures.push_back(candidate.neural_structure);
        views.push_back({
            candidate.text,
            candidate.reranker_features,
            candidate.neural_structure,
            candidate.has_invalid_inflection_split});
        candidate_indices.push_back(index);
    }
    if (views.empty()) return;
    const std::vector<NeuralRerankerScores> scores =
        ScoreNeuralGroup(reading, preceding_context, views);
    const bool use_neural = ShouldUseNeuralReranker(
        reading, preceding_context, surfaces, scores, structures);
    std::size_t protected_linear_winner = scores.size();
    if (!use_neural &&
        (neural_gate_flags_ & kNeuralGateProtectWinnerAndRerankTail) != 0) {
        protected_linear_winner = 0;
        for (std::size_t index = 1; index < scores.size(); ++index) {
            if (scores[index].linear < scores[protected_linear_winner].linear ||
                (scores[index].linear == scores[protected_linear_winner].linear &&
                 surfaces[index] < surfaces[protected_linear_winner])) {
                protected_linear_winner = index;
            }
        }
    }
    std::int64_t minimum_tail_score = (std::numeric_limits<std::int64_t>::max)();
    for (std::size_t index = 0; index < candidate_indices.size(); ++index) {
        const bool rerank_tail = protected_linear_winner < scores.size();
        const std::int64_t score = ScaleNeuralScore(
            use_neural || rerank_tail ? scores[index].neural : scores[index].linear);
        candidates[candidate_indices[index]].score = score;
        if (rerank_tail && index != protected_linear_winner) {
            minimum_tail_score = (std::min)(minimum_tail_score, score);
        }
    }
    if (protected_linear_winner < scores.size()) {
        const std::int64_t protected_score =
            minimum_tail_score == (std::numeric_limits<std::int64_t>::min)()
            ? minimum_tail_score
            : minimum_tail_score - 1;
        candidates[candidate_indices[protected_linear_winner]].score = protected_score;
        if (minimum_tail_score == (std::numeric_limits<std::int64_t>::min)()) {
            for (std::size_t index = 0; index < candidate_indices.size(); ++index) {
                if (index == protected_linear_winner) continue;
                std::int64_t& score = candidates[candidate_indices[index]].score;
                if (score == minimum_tail_score) ++score;
            }
        }
    }
}

std::optional<std::pair<std::int64_t, std::int64_t>> KanaKanjiConverter::LookupLanguageModelEntry(
    std::string_view key, std::uint32_t first, std::uint32_t count, bool has_backoff) const noexcept {
    const std::size_t record_header = has_backoff ? 6 : 4;
    std::uint32_t lower = 0;
    std::uint32_t upper = count;
    while (lower < upper) {
        const std::uint32_t middle = lower + (upper - lower) / 2;
        std::uint32_t offset = 0;
        if (!ReadValue(
                language_model_data_,
                language_model_size_,
                kLanguageModelHeaderSize + sizeof(std::uint32_t) * (first + middle),
                offset)) {
            return std::nullopt;
        }
        std::uint16_t key_size = 0;
        std::int16_t adjustment = 0;
        std::int16_t backoff = 0;
        if (!ReadValue(language_model_data_, language_model_size_, offset, key_size) ||
            !ReadValue(language_model_data_, language_model_size_, offset + 2, adjustment) ||
            (has_backoff &&
             !ReadValue(language_model_data_, language_model_size_, offset + 4, backoff)) ||
            offset + record_header + key_size > language_model_size_) {
            return std::nullopt;
        }
        const auto* stored_data =
            reinterpret_cast<const char*>(language_model_data_ + offset + record_header);
        const int comparison = std::string_view(stored_data, key_size).compare(key);
        if (comparison < 0) {
            lower = middle + 1;
        } else if (comparison > 0) {
            upper = middle;
        } else {
            return std::pair<std::int64_t, std::int64_t>{
                static_cast<std::int64_t>(adjustment),
                static_cast<std::int64_t>(backoff)};
        }
    }
    return std::nullopt;
}

void KanaKanjiConverter::TokenizeContextTail(
    std::wstring_view context,
    std::wstring& previous_two,
    std::wstring& previous) const {
    previous_two.clear();
    previous.clear();
    if (!HasLanguageModel() || unigram_count_ < 1000) {
        return;
    }
    // Strip trailing whitespace and non-word punctuation (e.g. closing quotes).
    while (!context.empty() &&
           (std::iswspace(context.back()) != 0 ||
            ContextScriptOf(context.back()) == ContextScript::Other)) {
        context.remove_suffix(1);
    }
    if (context.empty()) {
        return;
    }
    // Keep only the contiguous Japanese/alphanumeric chunk after the last punctuation/space.
    std::size_t chunk_start = context.size();
    while (chunk_start > 0 &&
           ContextScriptOf(context[chunk_start - 1]) != ContextScript::Other &&
           std::iswspace(context[chunk_start - 1]) == 0) {
        --chunk_start;
    }
    std::wstring_view tail = context.substr(chunk_start);
    constexpr std::size_t kMaxContextTokenizeChars = 24;
    if (tail.size() > kMaxContextTokenizeChars) {
        tail.remove_prefix(tail.size() - kMaxContextTokenizeChars);
    }
    const std::size_t n = tail.size();
    constexpr std::int64_t kInf = (std::numeric_limits<std::int64_t>::max)() / 4;
    std::vector<std::int64_t> best_cost(n + 1, kInf);
    std::vector<std::size_t> best_prev(n + 1, 0);
    best_cost[0] = 0;
    constexpr std::size_t kMaxTokenLen = 12;
    for (std::size_t pos = 0; pos < n; ++pos) {
        if (best_cost[pos] >= kInf) continue;
        const std::size_t max_end = (std::min)(n, pos + kMaxTokenLen);
        bool matched_any = false;
        for (std::size_t end = pos + 1; end <= max_end; ++end) {
            const std::string utf8 = ToUtf8(tail.substr(pos, end - pos));
            if (utf8.empty()) continue;
            const auto unigram = LookupLanguageModelEntry(
                utf8, 0, unigram_count_, language_model_version_ == kBackoffLanguageModelVersion);
            if (!unigram.has_value()) continue;
            matched_any = true;
            // Shift unigram cost into positive range + per-token penalty so known multi-char
            // UniDic tokens (e.g. 欧州 + 選手, 残留 + 日本) beat single-character splits.
            const std::int64_t token_cost = (unigram->first + 2000) + 2200;
            const std::int64_t candidate = best_cost[pos] + token_cost;
            if (candidate < best_cost[end]) {
                best_cost[end] = candidate;
                best_prev[end] = pos;
            }
        }
        // Always keep an OOV single-character fallback so DP never dead-ends.
        const std::int64_t oov_cost = best_cost[pos] + (matched_any ? 8500 : 6500);
        if (oov_cost < best_cost[pos + 1]) {
            best_cost[pos + 1] = oov_cost;
            best_prev[pos + 1] = pos;
        }
    }
    std::vector<std::wstring> tokens;
    for (std::size_t cur = n; cur > 0;) {
        const std::size_t start = best_prev[cur];
        tokens.emplace_back(tail.substr(start, cur - start));
        cur = start;
    }
    if (!tokens.empty()) {
        previous = std::move(tokens[0]);
    }
    if (tokens.size() >= 2) {
        previous_two = std::move(tokens[1]);
    }
}

bool KanaKanjiConverter::PrecedingContextCompletesKanaWord(
    std::wstring_view preceding_context,
    std::wstring_view reading,
    std::wstring_view competing_surface) const {
    if (preceding_context.empty() || reading.empty() || reading.size() > 4) {
        return false;
    }
    const auto is_hiragana = [](wchar_t ch) noexcept {
        return (ch >= L'ぁ' && ch <= L'ゖ') || ch == L'ー';
    };
    if (!std::ranges::all_of(reading, is_hiragana)) {
        return false;
    }
    if (std::iswspace(preceding_context.back()) != 0 ||
        ContextScriptOf(preceding_context.back()) == ContextScript::Other) {
        return false;
    }
    const ContextSeed seed = BuildContextSeed(preceding_context, this);
    if (seed.ends_with_particle) {
        return false;
    }

    std::size_t chunk_start = preceding_context.size();
    while (chunk_start > 0 &&
           ContextScriptOf(preceding_context[chunk_start - 1]) != ContextScript::Other &&
           std::iswspace(preceding_context[chunk_start - 1]) == 0) {
        --chunk_start;
    }
    const std::wstring_view tail = preceding_context.substr(chunk_start);
    if (tail.empty()) {
        return false;
    }

    const auto is_single_particle = [](wchar_t ch) noexcept {
        switch (ch) {
        case L'は':
        case L'が':
        case L'を':
        case L'に':
        case L'で':
        case L'と':
        case L'も':
        case L'の':
        case L'へ':
        case L'や':
        case L'か':
            return true;
        default:
            return false;
        }
    };

    constexpr std::size_t kMaxSuffixLen = 6;
    const std::size_t min_start = tail.size() > kMaxSuffixLen ? tail.size() - kMaxSuffixLen : 0;
    std::vector<std::size_t> candidate_starts;
    candidate_starts.reserve(kMaxSuffixLen);
    if (min_start == 0) {
        candidate_starts.push_back(0);
    }
    for (std::size_t pos = (std::max)(std::size_t{1}, min_start); pos < tail.size(); ++pos) {
        if (ContextScriptOf(tail[pos - 1]) != ContextScriptOf(tail[pos]) ||
            is_single_particle(tail[pos - 1])) {
            candidate_starts.push_back(pos);
        }
    }

    const bool has_lm = HasLanguageModel() && unigram_count_ > 0;
    const bool has_backoff = language_model_version_ == kBackoffLanguageModelVersion;

    for (const std::size_t start : candidate_starts) {
        const std::wstring_view suffix = tail.substr(start);
        if (suffix.empty()) {
            continue;
        }
        if (suffix.size() == 1 && is_single_particle(suffix.front())) {
            continue;
        }
        if (!competing_surface.empty() && competing_surface != reading && has_lm) {
            std::wstring competing_combined;
            competing_combined.reserve(suffix.size() + competing_surface.size());
            competing_combined.append(suffix);
            competing_combined.append(competing_surface);
            const std::string competing_utf8 = ToUtf8(competing_combined);
            if (!competing_utf8.empty() &&
                LookupLanguageModelEntry(competing_utf8, 0, unigram_count_, has_backoff).has_value()) {
                continue;
            }
        }

        std::wstring combined;
        combined.reserve(suffix.size() + reading.size());
        combined.append(suffix);
        combined.append(reading);

        if (has_lm) {
            const std::string combined_utf8 = ToUtf8(combined);
            if (!combined_utf8.empty() &&
                LookupLanguageModelEntry(combined_utf8, 0, unigram_count_, has_backoff).has_value()) {
                return true;
            }
        }
        if (std::ranges::all_of(suffix, is_hiragana) &&
            (suffix.size() >= 2 || combined.size() >= 3) &&
            !Lookup(combined).empty()) {
            return true;
        }
    }
    return false;
}

std::int64_t KanaKanjiConverter::LanguageModelAdjustment(
    std::wstring_view previous_two,
    std::wstring_view previous,
    std::wstring_view current,
    std::wstring_view previous_three,
    std::wstring_view previous_four) const {
    if (!HasLanguageModel() || current.empty()) {
        return 0;
    }

    std::wstring cache_key;
    // Keep v2 cache keys and lookups unchanged. Extra history is available only
    // from dictionary-tokenized input; preceding-context seeding stays bounded.
    const bool use_phrase_history = phrase_count_ != 0 && !previous_three.empty();
    cache_key.reserve(previous_two.size() + previous.size() + current.size() + 2 +
        (use_phrase_history ? previous_four.size() + previous_three.size() + 2 : 0));
    if (use_phrase_history) {
        cache_key.append(previous_four);
        cache_key.push_back(L'\x1f');
        cache_key.append(previous_three);
        cache_key.push_back(L'\x1f');
    }
    cache_key.append(previous_two);
    cache_key.push_back(L'\x1f');
    cache_key.append(previous);
    cache_key.push_back(L'\x1f');
    cache_key.append(current);
    {
        const std::scoped_lock lock(cache_mutex_);
        const auto cached = language_model_cache_.find(cache_key);
        if (cached != language_model_cache_.end()) {
            return cached->second;
        }
    }

    const bool has_backoff = language_model_version_ == kBackoffLanguageModelVersion;
    const auto lookup = [this](std::string_view key, std::uint32_t first, std::uint32_t count,
                               bool record_has_backoff = false)
        -> std::optional<std::pair<std::int64_t, std::int64_t>> {
        return LookupLanguageModelEntry(key, first, count, record_has_backoff);
    };

    const std::string current_key = ToUtf8(current);
    const auto unigram_entry = lookup(current_key, 0, unigram_count_, has_backoff);
    std::int64_t result = unigram_entry.has_value()
                              ? unigram_entry->first
                              : kUnknownUnigramAdjustment;
    std::optional<std::int64_t> association;
    if (phrase_count_ != 0 && !previous_three.empty() &&
        !previous_two.empty() && !previous.empty()) {
        std::string phrase;
        if (!previous_four.empty()) {
            phrase = ToUtf8(previous_four);
            phrase.push_back('\x1f');
        }
        const std::size_t four_token_start = phrase.size();
        phrase.append(ToUtf8(previous_three));
        phrase.push_back('\x1f');
        phrase.append(ToUtf8(previous_two));
        phrase.push_back('\x1f');
        phrase.append(ToUtf8(previous));
        phrase.push_back('\x1f');
        phrase.append(current_key);
        const std::uint32_t phrase_first = unigram_count_ + bigram_count_ + trigram_count_;
        if (phrase.size() <= kMaximumLanguageModelPhraseKeySize) {
            if (const auto hit = lookup(phrase, phrase_first, phrase_count_, false); hit.has_value()) {
                association = hit->first;
            }
        }
        if (!association.has_value() && four_token_start != 0 &&
            phrase.size() - four_token_start <= kMaximumLanguageModelPhraseKeySize) {
            if (const auto hit = lookup(
                    std::string_view(phrase).substr(four_token_start),
                    phrase_first, phrase_count_, false);
                hit.has_value()) {
                association = hit->first;
            }
        }
    }
    const std::string previous_key = !previous.empty() ? ToUtf8(previous) : std::string{};
    const std::string previous_two_key = !previous_two.empty() ? ToUtf8(previous_two) : std::string{};
    // A phrase replaces the shorter association at this token. Never add the
    // same corpus evidence again as an extra phrase bonus.
    if (!association.has_value() && !previous_two_key.empty() && !previous_key.empty()) {
        std::string trigram = previous_two_key;
        trigram.push_back('\x1f');
        trigram.append(previous_key);
        trigram.push_back('\x1f');
        trigram.append(current_key);
        if (const auto hit = lookup(trigram, unigram_count_ + bigram_count_, trigram_count_, false);
            hit.has_value()) {
            association = hit->first;
        }
    }
    if (!association.has_value() && !previous_key.empty()) {
        std::string bigram = previous_key;
        bigram.push_back('\x1f');
        bigram.append(current_key);
        if (const auto hit = lookup(bigram, unigram_count_, bigram_count_, has_backoff);
            hit.has_value()) {
            std::int64_t value = hit->first;
            if (has_backoff && language_model_bow_scale_ != 0 && !previous_two_key.empty()) {
                std::string history_bigram = previous_two_key;
                history_bigram.push_back('\x1f');
                history_bigram.append(previous_key);
                if (const auto bow = lookup(history_bigram, unigram_count_, bigram_count_, true);
                    bow.has_value()) {
                    value += (bow->second * static_cast<std::int64_t>(language_model_bow_scale_)) / 100;
                }
            }
            association = value;
        } else if (has_backoff && language_model_bow_scale_ != 0) {
            if (const auto bow = lookup(previous_key, 0, unigram_count_, true); bow.has_value()) {
                association = (bow->second * static_cast<std::int64_t>(language_model_bow_scale_)) / 100;
            }
        }
    }
    if (association.has_value()) {
        result += *association;
    }
    // Offset Tatoeba's emotional/sailing bias so everyday 公開 + する/を/の wins in neutral contexts,
    // while strong negative/emotional contexts like 後悔しない remain intact.
    if (previous == L"公開" &&
        (current == L"し" || current == L"する" || current == L"を" ||
         current == L"の" || current == L"に" || current == L"が" ||
         current == L"は")) {
        result -= 2400;
    }
    {
        const std::scoped_lock lock(cache_mutex_);
        if (language_model_cache_.size() >= kMaximumLanguageModelCacheEntries) {
            language_model_cache_.clear();
        }
        language_model_cache_.insert_or_assign(std::move(cache_key), result);
    }
    return result;
}

bool KanaKanjiConverter::Validate() const {
    if (data_ == nullptr || size_ < kLegacyHeaderSize) {
        return false;
    }
    if (std::memcmp(data_, kMagic.data(), kMagic.size()) != 0) {
        return false;
    }
    std::uint32_t version = 0;
    std::uint32_t group_count = 0;
    if (!ReadValue(data_, size_, 8, version) || !ReadValue(data_, size_, 12, group_count) ||
        (version != kLegacyFormatVersion && version != kFormatVersion) || group_count == 0) {
        return false;
    }
    const std::size_t header_size =
        version == kFormatVersion ? kHeaderSize : kLegacyHeaderSize;
    if (size_ < header_size ||
        group_count > (size_ - header_size) / sizeof(std::uint32_t)) {
        return false;
    }

    std::uint32_t connection_offset = static_cast<std::uint32_t>(size_);
    if (version == kFormatVersion) {
        std::uint16_t class_count = 0;
        std::uint8_t bos_class = kNoContext;
        if (!ReadValue(data_, size_, 16, connection_offset) ||
            !ReadValue(data_, size_, 20, class_count) ||
            !ReadValue(data_, size_, 22, bos_class) || class_count == 0 ||
            bos_class >= class_count || connection_offset >= size_) {
            return false;
        }
        const std::uint64_t matrix_size =
            static_cast<std::uint64_t>(class_count) * class_count * sizeof(std::int16_t);
        if (matrix_size != size_ - connection_offset) {
            return false;
        }
    }

    std::uint32_t previous_offset = 0;
    for (std::uint32_t index = 0; index < group_count; ++index) {
        std::uint32_t offset = 0;
        if (!ReadValue(data_, size_, header_size + sizeof(std::uint32_t) * index, offset) ||
            offset < header_size + sizeof(std::uint32_t) * group_count ||
            offset >= connection_offset ||
            (index != 0 && offset <= previous_offset)) {
            return false;
        }
        previous_offset = offset;
    }
    return true;
}

bool KanaKanjiConverter::ValidateLanguageModel() const {
    if (language_model_data_ == nullptr || language_model_size_ < kLanguageModelHeaderSize ||
        std::memcmp(
            language_model_data_,
            kLanguageModelMagic.data(),
            kLanguageModelMagic.size()) != 0) {
        return false;
    }
    std::uint32_t version = 0;
    std::uint32_t unigram_count = 0;
    std::uint32_t bigram_count = 0;
    std::uint32_t trigram_count = 0;
    std::uint32_t phrase_count = 0;
    if (!ReadValue(language_model_data_, language_model_size_, 8, version) ||
        !ReadValue(language_model_data_, language_model_size_, 12, unigram_count) ||
        !ReadValue(language_model_data_, language_model_size_, 16, bigram_count) ||
        !ReadValue(language_model_data_, language_model_size_, 20, trigram_count) ||
        (version != kLanguageModelVersion && version != kPhraseLanguageModelVersion &&
         version != kBackoffLanguageModelVersion) ||
        (version == kPhraseLanguageModelVersion &&
         (!ReadValue(language_model_data_, language_model_size_, 24, phrase_count) ||
          phrase_count > kMaximumLanguageModelPhrases))) {
        return false;
    }
    const std::uint64_t total =
        static_cast<std::uint64_t>(unigram_count) + bigram_count + trigram_count + phrase_count;
    if (unigram_count == 0 || total > (std::numeric_limits<std::uint32_t>::max)() || total >
            (language_model_size_ - kLanguageModelHeaderSize) / sizeof(std::uint32_t)) {
        return false;
    }
    const std::size_t total_count = static_cast<std::size_t>(total);
    const std::size_t payload_start =
        kLanguageModelHeaderSize + total_count * sizeof(std::uint32_t);
    const std::size_t backoff_end =
        version == kBackoffLanguageModelVersion
            ? static_cast<std::size_t>(unigram_count) + bigram_count
            : 0;
    std::uint32_t previous_offset = 0;
    std::string_view previous_phrase;
    for (std::size_t index = 0; index < total_count; ++index) {
        const std::size_t record_header = index < backoff_end ? 6 : 4;
        std::uint32_t offset = 0;
        if (!ReadValue(
                language_model_data_,
                language_model_size_,
                kLanguageModelHeaderSize + sizeof(std::uint32_t) * index,
                offset) ||
            offset < payload_start ||
            static_cast<std::uint64_t>(offset) + record_header > language_model_size_ ||
            (index != 0 && offset <= previous_offset)) {
            return false;
        }
        std::uint16_t key_size = 0;
        if (!ReadValue(language_model_data_, language_model_size_, offset, key_size) ||
            static_cast<std::uint64_t>(offset) + record_header + key_size > language_model_size_) {
            return false;
        }
        if (index >= total_count - phrase_count) {
            const std::string_view phrase(
                reinterpret_cast<const char*>(language_model_data_ + offset + 4), key_size);
            const auto separators = std::ranges::count(phrase, '\x1f');
            if (phrase.empty() || phrase.size() > kMaximumLanguageModelPhraseKeySize ||
                (separators != 3 && separators != 4) ||
                phrase.front() == '\x1f' || phrase.back() == '\x1f' ||
                phrase.find("\x1f\x1f") != std::string_view::npos ||
                (!previous_phrase.empty() && phrase <= previous_phrase)) {
                return false;
            }
            previous_phrase = phrase;
        }
        previous_offset = offset;
    }
    return true;
}

bool KanaKanjiConverter::ValidateReranker() const {
    if (reranker_data_ == nullptr ||
        reranker_size_ !=
            kRerankerHeaderSize + kRerankerFeatureCount * sizeof(std::int16_t) ||
        std::memcmp(reranker_data_, kRerankerMagic.data(), kRerankerMagic.size()) != 0) {
        return false;
    }
    std::uint32_t version = 0;
    std::uint32_t feature_count = 0;
    return ReadValue(reranker_data_, reranker_size_, 8, version) &&
           ReadValue(reranker_data_, reranker_size_, 12, feature_count) &&
           version == kRerankerVersion && feature_count == kRerankerFeatureCount;
}

}  // namespace commonime
