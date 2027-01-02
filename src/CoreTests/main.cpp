#include "ConversionSession.h"
#include "KanaKanjiConverter.h"
#include "RomajiComposer.h"
#include "UserDictionary.h"
#include "../ImeTsf/CandidateWindow.h"
#include "../ImeTsf/ImeTheme.h"
#include "../ImeTsf/InputSuggestionTimer.h"
#include "../ImeTsf/ModeIndicatorWindow.h"

#include <Windows.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <initializer_list>
#include <limits>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

int failures = 0;

std::string ToUtf8(std::wstring_view text);

void ExpectEqual(std::wstring_view name, std::wstring_view expected, std::wstring_view actual) {
    if (expected == actual) {
        return;
    }
    std::cerr << "FAIL " << ToUtf8(name) << ": expected [" << ToUtf8(expected)
              << "] actual [" << ToUtf8(actual) << "]\n";
    ++failures;
}

void ExpectTrue(std::wstring_view name, bool value) {
    if (value) {
        return;
    }
    std::wcerr << L"FAIL " << name << L": expected true\n";
    ++failures;
}

commonime::RomajiComposer Compose(std::wstring_view input) {
    commonime::RomajiComposer composer;
    for (const wchar_t character : input) {
        composer.Push(character);
    }
    return composer;
}

std::string ToUtf8(std::wstring_view text) {
    const int required = WideCharToMultiByte(
        CP_UTF8,
        WC_ERR_INVALID_CHARS,
        text.data(),
        static_cast<int>(text.size()),
        nullptr,
        0,
        nullptr,
        nullptr);
    std::string output(static_cast<std::size_t>(required), '\0');
    WideCharToMultiByte(
        CP_UTF8,
        WC_ERR_INVALID_CHARS,
        text.data(),
        static_cast<int>(text.size()),
        output.data(),
        required,
        nullptr,
        nullptr);
    return output;
}

template <typename T>
void AppendValue(std::vector<std::byte>& output, const T& value) {
    const std::size_t old_size = output.size();
    output.resize(old_size + sizeof(T));
    std::memcpy(output.data() + old_size, &value, sizeof(T));
}

template <typename T>
void WriteValue(std::vector<std::byte>& output, std::size_t offset, const T& value) {
    std::memcpy(output.data() + offset, &value, sizeof(T));
}

struct TestCandidate final {
    std::wstring text;
    std::int32_t cost;
    std::uint8_t flags = 0;
    std::uint8_t pos = 0;
    std::uint8_t morphology = 0;
    std::uint8_t forms = 0;
    std::uint8_t left_context = 0;
    std::uint8_t right_context = 0;
};

struct TestGroup final {
    std::wstring reading;
    std::vector<TestCandidate> candidates;
};

std::vector<std::byte> BuildDictionary(std::vector<TestGroup> groups) {
    std::ranges::sort(groups, [](const TestGroup& left, const TestGroup& right) {
        return ToUtf8(left.reading) < ToUtf8(right.reading);
    });
    const char magic[] = "CIDIC001";
    std::vector<std::byte> output;
    output.resize(8);
    std::memcpy(output.data(), magic, 8);
    AppendValue(output, std::uint32_t{5});
    AppendValue(output, static_cast<std::uint32_t>(groups.size()));
    const std::size_t offsets_position = output.size();
    output.resize(output.size() + groups.size() * sizeof(std::uint32_t));

    for (std::size_t group_index = 0; group_index < groups.size(); ++group_index) {
        WriteValue(output, offsets_position + group_index * sizeof(std::uint32_t),
                   static_cast<std::uint32_t>(output.size()));
        const std::string reading = ToUtf8(groups[group_index].reading);
        AppendValue(output, static_cast<std::uint16_t>(reading.size()));
        AppendValue(output, static_cast<std::uint16_t>(groups[group_index].candidates.size()));
        const std::size_t reading_position = output.size();
        output.resize(reading_position + reading.size());
        std::memcpy(output.data() + reading_position, reading.data(), reading.size());
        for (const TestCandidate& candidate : groups[group_index].candidates) {
            const std::string text = ToUtf8(candidate.text);
            AppendValue(output, candidate.cost);
            AppendValue(output, static_cast<std::uint16_t>(text.size()));
            AppendValue(output, candidate.flags);
            AppendValue(output, candidate.pos);
            AppendValue(output, candidate.morphology);
            AppendValue(output, candidate.forms);
            const std::size_t text_position = output.size();
            output.resize(text_position + text.size());
            std::memcpy(output.data() + text_position, text.data(), text.size());
        }
    }
    return output;
}

std::vector<std::byte> BuildConnectedDictionary(
    std::vector<TestGroup> groups,
    std::uint8_t class_count,
    std::uint8_t bos_class,
    const std::vector<std::int16_t>& connection_costs) {
    std::ranges::sort(groups, [](const TestGroup& left, const TestGroup& right) {
        return ToUtf8(left.reading) < ToUtf8(right.reading);
    });
    const char magic[] = "CIDIC001";
    std::vector<std::byte> output(8);
    std::memcpy(output.data(), magic, 8);
    AppendValue(output, std::uint32_t{6});
    AppendValue(output, static_cast<std::uint32_t>(groups.size()));
    const std::size_t connection_offset_position = output.size();
    AppendValue(output, std::uint32_t{0});
    AppendValue(output, static_cast<std::uint16_t>(class_count));
    AppendValue(output, bos_class);
    AppendValue(output, std::uint8_t{0});
    const std::size_t offsets_position = output.size();
    output.resize(output.size() + groups.size() * sizeof(std::uint32_t));

    for (std::size_t group_index = 0; group_index < groups.size(); ++group_index) {
        WriteValue(output, offsets_position + group_index * sizeof(std::uint32_t),
                   static_cast<std::uint32_t>(output.size()));
        const std::string reading = ToUtf8(groups[group_index].reading);
        AppendValue(output, static_cast<std::uint16_t>(reading.size()));
        AppendValue(output, static_cast<std::uint16_t>(groups[group_index].candidates.size()));
        const std::size_t reading_position = output.size();
        output.resize(reading_position + reading.size());
        std::memcpy(output.data() + reading_position, reading.data(), reading.size());
        for (const TestCandidate& candidate : groups[group_index].candidates) {
            const std::string text = ToUtf8(candidate.text);
            AppendValue(output, candidate.cost);
            AppendValue(output, static_cast<std::uint16_t>(text.size()));
            AppendValue(output, candidate.flags);
            AppendValue(output, candidate.pos);
            AppendValue(output, candidate.morphology);
            AppendValue(output, candidate.forms);
            AppendValue(output, candidate.left_context);
            AppendValue(output, candidate.right_context);
            const std::size_t text_position = output.size();
            output.resize(text_position + text.size());
            std::memcpy(output.data() + text_position, text.data(), text.size());
        }
    }
    WriteValue(output, connection_offset_position, static_cast<std::uint32_t>(output.size()));
    for (const std::int16_t cost : connection_costs) {
        AppendValue(output, cost);
    }
    return output;
}

struct TestNgram final {
    std::wstring key;
    std::int16_t adjustment;
};

std::vector<std::byte> BuildLanguageModel(
    std::vector<TestNgram> unigrams,
    std::vector<TestNgram> bigrams,
    std::vector<TestNgram> trigrams,
    std::vector<TestNgram> phrases = {}) {
    const auto order = [](const TestNgram& left, const TestNgram& right) {
        return ToUtf8(left.key) < ToUtf8(right.key);
    };
    std::ranges::sort(unigrams, order);
    std::ranges::sort(bigrams, order);
    std::ranges::sort(trigrams, order);
    std::ranges::sort(phrases, order);
    const char magic[] = "CILM0001";
    std::vector<std::byte> output(8);
    std::memcpy(output.data(), magic, 8);
    AppendValue(output, std::uint32_t{phrases.empty() ? 2U : 3U});
    AppendValue(output, static_cast<std::uint32_t>(unigrams.size()));
    AppendValue(output, static_cast<std::uint32_t>(bigrams.size()));
    AppendValue(output, static_cast<std::uint32_t>(trigrams.size()));
    AppendValue(output, static_cast<std::uint32_t>(phrases.size()));
    const std::size_t offsets_position = output.size();
    output.resize(
        output.size() + (unigrams.size() + bigrams.size() + trigrams.size() + phrases.size()) *
                            sizeof(std::uint32_t));
    std::size_t index = 0;
    const auto append = [&](const TestNgram& ngram) {
        WriteValue(
            output,
            offsets_position + index++ * sizeof(std::uint32_t),
            static_cast<std::uint32_t>(output.size()));
        const std::string key = ToUtf8(ngram.key);
        AppendValue(output, static_cast<std::uint16_t>(key.size()));
        AppendValue(output, ngram.adjustment);
        const std::size_t position = output.size();
        output.resize(position + key.size());
        std::memcpy(output.data() + position, key.data(), key.size());
    };
    for (const TestNgram& ngram : unigrams) append(ngram);
    for (const TestNgram& ngram : bigrams) append(ngram);
    for (const TestNgram& ngram : trigrams) append(ngram);
    for (const TestNgram& ngram : phrases) append(ngram);
    return output;
}

struct TestBackoffNgram final {
    std::wstring key;
    std::int16_t adjustment;
    std::int16_t backoff;
};

std::vector<std::byte> BuildBackoffLanguageModel(
    std::vector<TestBackoffNgram> unigrams,
    std::vector<TestBackoffNgram> bigrams,
    std::vector<TestNgram> trigrams,
    std::uint32_t bow_scale_percent = 100) {
    const auto order_b = [](const TestBackoffNgram& left, const TestBackoffNgram& right) {
        return ToUtf8(left.key) < ToUtf8(right.key);
    };
    const auto order_n = [](const TestNgram& left, const TestNgram& right) {
        return ToUtf8(left.key) < ToUtf8(right.key);
    };
    std::ranges::sort(unigrams, order_b);
    std::ranges::sort(bigrams, order_b);
    std::ranges::sort(trigrams, order_n);
    const char magic[] = "CILM0001";
    std::vector<std::byte> output(8);
    std::memcpy(output.data(), magic, 8);
    AppendValue(output, std::uint32_t{4U});
    AppendValue(output, static_cast<std::uint32_t>(unigrams.size()));
    AppendValue(output, static_cast<std::uint32_t>(bigrams.size()));
    AppendValue(output, static_cast<std::uint32_t>(trigrams.size()));
    AppendValue(output, bow_scale_percent);
    const std::size_t offsets_position = output.size();
    output.resize(
        output.size() + (unigrams.size() + bigrams.size() + trigrams.size()) *
                            sizeof(std::uint32_t));
    std::size_t index = 0;
    const auto append_b = [&](const TestBackoffNgram& ngram) {
        WriteValue(
            output,
            offsets_position + index++ * sizeof(std::uint32_t),
            static_cast<std::uint32_t>(output.size()));
        const std::string key = ToUtf8(ngram.key);
        AppendValue(output, static_cast<std::uint16_t>(key.size()));
        AppendValue(output, ngram.adjustment);
        AppendValue(output, ngram.backoff);
        const std::size_t position = output.size();
        output.resize(position + key.size());
        std::memcpy(output.data() + position, key.data(), key.size());
    };
    const auto append_n = [&](const TestNgram& ngram) {
        WriteValue(
            output,
            offsets_position + index++ * sizeof(std::uint32_t),
            static_cast<std::uint32_t>(output.size()));
        const std::string key = ToUtf8(ngram.key);
        AppendValue(output, static_cast<std::uint16_t>(key.size()));
        AppendValue(output, ngram.adjustment);
        const std::size_t position = output.size();
        output.resize(position + key.size());
        std::memcpy(output.data() + position, key.data(), key.size());
    };
    for (const TestBackoffNgram& ngram : unigrams) append_b(ngram);
    for (const TestBackoffNgram& ngram : bigrams) append_b(ngram);
    for (const TestNgram& ngram : trigrams) append_n(ngram);
    return output;
}

std::vector<std::byte> BuildReranker(
    const std::array<std::int16_t, commonime::kRerankerFeatureCount>& weights) {
    const char magic[] = "CIRANK01";
    std::vector<std::byte> output(8);
    std::memcpy(output.data(), magic, 8);
    AppendValue(output, std::uint32_t{1});
    AppendValue(output, static_cast<std::uint32_t>(weights.size()));
    for (const std::int16_t weight : weights) AppendValue(output, weight);
    return output;
}

std::vector<std::byte> BuildNeuralReranker(std::uint32_t version = 6, bool boost_candidates = false) {
    const char* magic =
        version == 2 ? "CINN0002" :
        version == 3 ? "CINN0003" :
        version == 4 ? "CINN0004" :
        version == 5 ? "CINN0005" :
        version == 6 ? "CINN0006" : "CINN0007";
    const std::size_t numeric_count =
        version == 7 ? commonime::kNeuralV7NumericFeatureCount : commonime::kNeuralNumericFeatureCount;
    const std::size_t hash_dim =
        version == 7 ? commonime::kNeuralV7HashDimension : commonime::kNeuralHashDimension;
    const std::size_t hidden_size =
        version == 7 ? commonime::kNeuralV7HiddenSize : commonime::kNeuralHiddenSize;
    const std::size_t input_size = numeric_count + hash_dim;
    std::vector<std::byte> output(8);
    std::memcpy(output.data(), magic, 8);
    AppendValue(output, version);
    AppendValue(output, static_cast<std::uint32_t>(numeric_count));
    AppendValue(output, static_cast<std::uint32_t>(hash_dim));
    AppendValue(output, static_cast<std::uint32_t>(hidden_size));
    AppendValue(output, 1.0F);
    AppendValue(output, 1.0F);
    AppendValue(output, 1.0F);
    AppendValue(output, 0.0F);
    AppendValue(output, 100.0F);
    AppendValue(
        output,
        version >= 6 ? std::uint32_t{7} :
        version >= 4 ? std::uint32_t{3} : std::uint32_t{1});
    for (std::size_t index = 0; index < numeric_count; ++index) {
        AppendValue(output, 0.0F);
    }
    for (std::size_t index = 0; index < numeric_count; ++index) {
        AppendValue(output, 1.0F);
    }
    for (std::size_t index = 0; index < commonime::kRerankerFeatureCount; ++index) {
        AppendValue(output, 1.0F);
    }
    output.resize(output.size() + input_size * hidden_size, std::byte{0});
    for (std::size_t index = 0; index < hidden_size; ++index) {
        AppendValue(output, boost_candidates && index == 0 ? 1.0F : 0.0F);
    }
    const auto output_weights_offset = output.size();
    output.resize(output.size() + hidden_size, std::byte{0});
    if (boost_candidates) WriteValue(output, output_weights_offset, std::int8_t{-100});
    if (version >= 4) {
        for (std::size_t index = 0; index < commonime::kNeuralGateFeatureCount; ++index) {
            AppendValue(output, 0.0F);
        }
        for (std::size_t index = 0; index < commonime::kNeuralGateFeatureCount; ++index) {
            AppendValue(output, 1.0F);
        }
        for (std::size_t index = 0; index < commonime::kNeuralGateFeatureCount; ++index) {
            AppendValue(output, 0.0F);
        }
        AppendValue(output, 0.0F);
        AppendValue(output, 0.0F);
    }
    return output;
}

std::vector<std::byte> ReadBinaryFile(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    if (!input) {
        return {};
    }
    const std::streampos end = input.tellg();
    if (end <= 0) {
        return {};
    }
    std::vector<std::byte> data(static_cast<std::size_t>(end));
    input.seekg(0, std::ios::beg);
    input.read(reinterpret_cast<char*>(data.data()), static_cast<std::streamsize>(data.size()));
    return input ? data : std::vector<std::byte>{};
}

std::wstring FromUtf8(std::string_view text) {
    if (text.empty()) return {};
    const int required = MultiByteToWideChar(
        CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()),
        nullptr, 0);
    if (required <= 0) return {};
    std::wstring output(static_cast<std::size_t>(required), L'\0');
    return MultiByteToWideChar(
               CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()),
               output.data(), required) == required
               ? output
               : std::wstring{};
}

std::string HexEncode(std::string_view text) {
    constexpr char digits[] = "0123456789ABCDEF";
    std::string output;
    output.reserve(text.size() * 2);
    for (const unsigned char value : text) {
        output.push_back(digits[value >> 4]);
        output.push_back(digits[value & 0x0f]);
    }
    return output;
}

std::string HexDecode(std::string_view text) {
    if (text.size() % 2 != 0) return {};
    const auto digit = [](char value) -> int {
        if (value >= '0' && value <= '9') return value - '0';
        if (value >= 'A' && value <= 'F') return value - 'A' + 10;
        if (value >= 'a' && value <= 'f') return value - 'a' + 10;
        return -1;
    };
    std::string output;
    output.reserve(text.size() / 2);
    for (std::size_t index = 0; index < text.size(); index += 2) {
        const int high = digit(text[index]);
        const int low = digit(text[index + 1]);
        if (high < 0 || low < 0) return {};
        output.push_back(static_cast<char>((high << 4) | low));
    }
    return output;
}

int RunRerankerServer(
    const std::filesystem::path& dictionary_path,
    const std::filesystem::path& language_model_path,
    const std::filesystem::path& reranker_path = {},
    const std::filesystem::path& neural_reranker_path = {},
    bool initial_conversion = false) {
    const std::vector<std::byte> dictionary = ReadBinaryFile(dictionary_path);
    const std::vector<std::byte> language_model = ReadBinaryFile(language_model_path);
    commonime::KanaKanjiConverter converter{std::span<const std::byte>(dictionary)};
    if (!converter.IsReady() ||
        !converter.ResetLanguageModel(std::span<const std::byte>(language_model))) {
        return 2;
    }
    if (!reranker_path.empty()) {
        const std::vector<std::byte> reranker = ReadBinaryFile(reranker_path);
        if (!converter.ResetReranker(std::span<const std::byte>(reranker))) {
            return 3;
        }
    }
    if (!neural_reranker_path.empty()) {
        const std::vector<std::byte> neural_reranker = ReadBinaryFile(neural_reranker_path);
        if (!converter.ResetNeuralReranker(std::span<const std::byte>(neural_reranker))) {
            return 4;
        }
    }
    const std::filesystem::path topic_path =
        neural_reranker_path.parent_path() / L"commonime-topic-embeddings.bin";
    std::vector<std::byte> topic_embeddings;
    if (std::filesystem::exists(topic_path)) {
        topic_embeddings = ReadBinaryFile(topic_path);
        (void)converter.ResetTopicEmbeddings(std::span<const std::byte>(topic_embeddings));
        wchar_t topic_buf[32]{};
        if (GetEnvironmentVariableW(L"COMMONIME_TOPIC_WEIGHT", topic_buf, 32) > 0) {
            converter.SetTopicWeight(static_cast<float>(_wtof(topic_buf)));
        }
    }
    std::string line;
    while (std::getline(std::cin, line)) {
        const std::size_t context_separator = line.find('\t');
        const std::size_t limit_separator = context_separator == std::string::npos
            ? std::string::npos
            : line.find('\t', context_separator + 1);
        const std::size_t beam_separator = limit_separator == std::string::npos
            ? std::string::npos
            : line.find('\t', limit_separator + 1);
        const std::string_view reading_hex = context_separator == std::string::npos
            ? std::string_view(line)
            : std::string_view(line).substr(0, context_separator);
        const std::string_view context_hex = context_separator == std::string::npos
            ? std::string_view{}
            : std::string_view(line).substr(
                  context_separator + 1,
                  limit_separator == std::string::npos
                      ? std::string_view::npos
                      : limit_separator - context_separator - 1);
        std::size_t maximum_candidates = 24;
        if (limit_separator != std::string::npos) {
            const std::string_view limit_text =
                std::string_view(line).substr(
                    limit_separator + 1,
                    beam_separator == std::string::npos
                        ? std::string_view::npos
                        : beam_separator - limit_separator - 1);
            const auto [end, error] = std::from_chars(
                limit_text.data(), limit_text.data() + limit_text.size(), maximum_candidates);
            if (error != std::errc{} || end != limit_text.data() + limit_text.size()) {
                maximum_candidates = 24;
            }
        }
        std::size_t beam_width = 0;
        if (beam_separator != std::string::npos) {
            const std::string_view beam_text =
                std::string_view(line).substr(beam_separator + 1);
            const auto [end, error] = std::from_chars(
                beam_text.data(), beam_text.data() + beam_text.size(), beam_width);
            if (error != std::errc{} || end != beam_text.data() + beam_text.size()) {
                beam_width = 0;
            }
        }
        const std::wstring reading = FromUtf8(HexDecode(reading_hex));
        const std::wstring context = FromUtf8(HexDecode(context_hex));
        auto candidates =
            converter.Convert(reading, context, maximum_candidates, beam_width);
        if (initial_conversion && !candidates.empty()) {
            // Audit the completed-kana preview -> first Space core path. This
            // does not simulate TSF, pending romaji, timers or user learning.
            auto preview = converter.Suggest(reading, std::move(candidates), {}, false, context);
            if (preview.size() > 8) preview.resize(8);
            commonime::ConversionSession session;
            if (!preview.empty() && session.BeginFromPreview(
                    reading, converter, nullptr, context, preview.front().text, preview)) {
                candidates = session.ActiveCandidates();
            } else {
                candidates = std::move(preview);
            }
        }
        bool first = true;
        for (const commonime::ConversionCandidate& candidate : candidates) {
            if (candidate.score == (std::numeric_limits<std::int64_t>::max)()) continue;
            if (!first) std::cout << '\t';
            first = false;
            std::int64_t base_score = 0;
            for (const std::int64_t feature : candidate.reranker_features) {
                base_score += feature;
            }
            std::cout << HexEncode(ToUtf8(candidate.text)) << ':' << base_score << ':';
            for (std::size_t index = 0; index < candidate.reranker_features.size(); ++index) {
                if (index != 0) std::cout << ',';
                std::cout << candidate.reranker_features[index];
            }
            std::cout << ':' << HexEncode(ToUtf8(candidate.neural_structure));
        }
        std::cout << '\n' << std::flush;
    }
    return 0;
}

// Whole-input audit for benchmarks: report the text shown after the first
// Space, for both the multi-segment Begin path and the preview path that TSF
// uses when incremental suggestions exist. No learning, TSF, or timers.
// Latency audit: replay each reading one character at a time as TSF does and
// time the keystroke preview (Convert), the idle suggestion pass (Suggest) and
// the first Space (BeginFromPreview). One line per step: length and ms values.
int RunTimingAudit(
    const std::filesystem::path& dictionary_path,
    const std::filesystem::path& language_model_path,
    const std::filesystem::path& reranker_path,
    const std::filesystem::path& neural_reranker_path,
    const std::filesystem::path& readings_path,
    bool verify = false) {
    using Clock = std::chrono::steady_clock;
    const auto milliseconds = [](Clock::time_point start) {
        return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
    };
    const auto load_start = Clock::now();
    const std::vector<std::byte> dictionary = ReadBinaryFile(dictionary_path);
    const std::vector<std::byte> language_model = ReadBinaryFile(language_model_path);
    const std::vector<std::byte> reranker = ReadBinaryFile(reranker_path);
    const std::vector<std::byte> neural_reranker = ReadBinaryFile(neural_reranker_path);
    commonime::KanaKanjiConverter converter{std::span<const std::byte>(dictionary)};
    if (!converter.IsReady() ||
        !converter.ResetLanguageModel(std::span<const std::byte>(language_model)) ||
        !converter.ResetReranker(std::span<const std::byte>(reranker)) ||
        !converter.ResetNeuralReranker(std::span<const std::byte>(neural_reranker))) {
        return 2;
    }
    const std::filesystem::path transformer_path =
        neural_reranker_path.parent_path() / L"commonime-transformer-reranker.bin";
    std::vector<std::byte> transformer_reranker;
    if (std::filesystem::exists(transformer_path)) {
        transformer_reranker = ReadBinaryFile(transformer_path);
        (void)converter.ResetTransformerReranker(
            std::span<const std::byte>(transformer_reranker));
        wchar_t alpha_buf[32]{};
        if (GetEnvironmentVariableW(L"COMMONIME_TRANSFORMER_ALPHA", alpha_buf, 32) > 0) {
            converter.SetTransformerBlendAlpha(static_cast<float>(_wtof(alpha_buf)));
        }
    }
    const std::filesystem::path topic_path =
        neural_reranker_path.parent_path() / L"commonime-topic-embeddings.bin";
    std::vector<std::byte> topic_embeddings;
    if (std::filesystem::exists(topic_path)) {
        topic_embeddings = ReadBinaryFile(topic_path);
        (void)converter.ResetTopicEmbeddings(std::span<const std::byte>(topic_embeddings));
        wchar_t topic_buf[32]{};
        if (GetEnvironmentVariableW(L"COMMONIME_TOPIC_WEIGHT", topic_buf, 32) > 0) {
            converter.SetTopicWeight(static_cast<float>(_wtof(topic_buf)));
        }
    }
    std::cout << "load_ms\t" << milliseconds(load_start) << '\n';
    // --verify: every cached result must equal a cold converter's result.
    const auto same = [](const auto& left, const auto& right) {
        return left.size() == right.size() &&
               std::ranges::equal(left, right, [](const auto& a, const auto& b) {
                   return a.text == b.text && a.score == b.score &&
                          a.reranker_features == b.reranker_features && a.ui_flags == b.ui_flags;
               });
    };
    std::size_t verified = 0;
    std::size_t mismatches = 0;
    std::ifstream input(readings_path, std::ios::binary);
    std::string line;
    while (std::getline(input, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const std::wstring reading = FromUtf8(line);
        for (std::size_t length = 1; length <= reading.size(); ++length) {
            const std::wstring prefix = reading.substr(0, length);
            auto start = Clock::now();
            auto ordinary = converter.Convert(prefix);
            const double convert_ms = milliseconds(start);
            if (verify) {
                for (const std::wstring_view context : {std::wstring_view{}, std::wstring_view{L"東京で"}}) {
                    commonime::KanaKanjiConverter cold{std::span<const std::byte>(dictionary)};
                    (void)cold.ResetLanguageModel(std::span<const std::byte>(language_model));
                    (void)cold.ResetReranker(std::span<const std::byte>(reranker));
                    (void)cold.ResetNeuralReranker(std::span<const std::byte>(neural_reranker));
                    const auto warm = context.empty() ? ordinary : converter.Convert(prefix, context);
                    const auto cold_ordinary = cold.Convert(prefix, context);
                    const auto same_segments = [](const auto& left, const auto& right) {
                        return std::ranges::equal(left, right, [](const auto& a, const auto& b) {
                            return a.start == b.start && a.length == b.length && a.text == b.text;
                        });
                    };
                    ++verified;
                    if (!same(warm, cold_ordinary) ||
                        !same(converter.Suggest(prefix, warm, {}, false, context),
                              cold.Suggest(prefix, cold_ordinary, {}, false, context)) ||
                        !same_segments(converter.SegmentReading(prefix, context),
                                       cold.SegmentReading(prefix, context))) {
                        ++mismatches;
                        std::cerr << "MISMATCH " << ToUtf8(prefix) << " context=" << ToUtf8(context) << '\n';
                    }
                }
            }
            start = Clock::now();
            auto suggested = converter.Suggest(prefix, ordinary);
            const double suggest_ms = milliseconds(start);
            double space_ms = 0;
            if (length == reading.size()) {
                if (suggested.size() > 8) suggested.resize(8);
                start = Clock::now();
                commonime::ConversionSession session;
                if (!suggested.empty()) {
                    (void)session.BeginFromPreview(prefix, converter, nullptr, {}, suggested.front().text, suggested);
                }
                space_ms = milliseconds(start);
            }
            std::cout << length << '\t' << convert_ms << '\t' << suggest_ms << '\t' << space_ms << '\n';
        }
    }
    if (verify) {
        std::cerr << "verified " << verified << " conversions, " << mismatches << " mismatches\n";
        return mismatches == 0 ? 0 : 1;
    }
    return 0;
}

int RunSessionServer(
    const std::filesystem::path& dictionary_path,
    const std::filesystem::path& language_model_path,
    const std::filesystem::path& reranker_path,
    const std::filesystem::path& neural_reranker_path) {
    const std::vector<std::byte> dictionary = ReadBinaryFile(dictionary_path);
    const std::vector<std::byte> language_model = ReadBinaryFile(language_model_path);
    const std::vector<std::byte> reranker = ReadBinaryFile(reranker_path);
    const std::vector<std::byte> neural_reranker = ReadBinaryFile(neural_reranker_path);
    commonime::KanaKanjiConverter converter{std::span<const std::byte>(dictionary)};
    if (!converter.IsReady() ||
        !converter.ResetLanguageModel(std::span<const std::byte>(language_model)) ||
        !converter.ResetReranker(std::span<const std::byte>(reranker)) ||
        !converter.ResetNeuralReranker(std::span<const std::byte>(neural_reranker))) {
        return 2;
    }
    const std::filesystem::path transformer_path =
        neural_reranker_path.parent_path() / L"commonime-transformer-reranker.bin";
    std::vector<std::byte> transformer_reranker;
    if (std::filesystem::exists(transformer_path)) {
        transformer_reranker = ReadBinaryFile(transformer_path);
        (void)converter.ResetTransformerReranker(
            std::span<const std::byte>(transformer_reranker));
        wchar_t alpha_buf[32]{};
        if (GetEnvironmentVariableW(L"COMMONIME_TRANSFORMER_ALPHA", alpha_buf, 32) > 0) {
            converter.SetTransformerBlendAlpha(static_cast<float>(_wtof(alpha_buf)));
        }
    }
    const std::filesystem::path topic_path =
        neural_reranker_path.parent_path() / L"commonime-topic-embeddings.bin";
    std::vector<std::byte> topic_embeddings;
    if (std::filesystem::exists(topic_path)) {
        topic_embeddings = ReadBinaryFile(topic_path);
        (void)converter.ResetTopicEmbeddings(std::span<const std::byte>(topic_embeddings));
        wchar_t topic_buf[32]{};
        if (GetEnvironmentVariableW(L"COMMONIME_TOPIC_WEIGHT", topic_buf, 32) > 0) {
            converter.SetTopicWeight(static_cast<float>(_wtof(topic_buf)));
        }
    }
    std::string line;
    while (std::getline(std::cin, line)) {
        const std::size_t separator = line.find('\t');
        const std::wstring reading = FromUtf8(HexDecode(
            separator == std::string::npos ? std::string_view(line)
                                           : std::string_view(line).substr(0, separator)));
        const std::wstring context = separator == std::string::npos
            ? std::wstring{}
            : FromUtf8(HexDecode(std::string_view(line).substr(separator + 1)));

        commonime::ConversionSession full;
        const bool full_ready = full.Begin(reading, converter, nullptr, context);
        const std::wstring full_text = full_ready ? full.DisplayText() : reading;

        auto preview = converter.Suggest(
            reading, converter.Convert(reading, context), {}, false, context);
        commonime::KanaKanjiConverter::PromoteLiteralKatakana(
            reading, preview, converter.Settings().katakana_rank);
        if (preview.size() > 8) preview.resize(8);
        commonime::ConversionSession space;
        bool space_ready = !preview.empty() && space.BeginFromPreview(
            reading, converter, nullptr, context, preview.front().text, preview);
        if (!space_ready) space_ready = space.Begin(reading, converter, nullptr, context);
        const std::wstring space_text = space_ready ? space.DisplayText() : reading;

        std::cout << HexEncode(ToUtf8(full_text)) << '\t' << full.SegmentCount() << '\t'
                  << HexEncode(ToUtf8(space_text)) << '\t' << space.SegmentCount() << '\n'
                  << std::flush;
    }
    return 0;
}

void TestPhraseLanguageModel() {
    const auto dictionary = BuildDictionary({
        {L"げんいん", {{L"原因", 1000, 0, 1}}},
        {L"さいはつ", {{L"再発", 1000, 0, 1}}},
        {L"けいかく", {{L"計画", 1000, 0, 1}}},
        {L"きゅうめい", {{L"究明", 1000, 0, 1}, {L"救命", 900, 0, 1}}},
        {L"を", {{L"を", 100, 0x04, 6}}},
        {L"すすめる", {{L"進める", 1000, 0, 3}, {L"勧める", 900, 0, 3}}},
    });
    const std::vector<TestNgram> unigrams{
        {L"原因", 0}, {L"再発", 0}, {L"計画", 0}, {L"究明", 0},
        {L"救命", 0}, {L"を", 0}, {L"進める", 0}, {L"勧める", 0}};
    const std::vector<TestNgram> bigrams{{L"を\x1f進める", -100}};
    const std::vector<TestNgram> trigrams{{L"究明\x1fを\x1f進める", -200}};
    const auto legacy_model = BuildLanguageModel(unigrams, bigrams, trigrams);
    const auto phrase_model = BuildLanguageModel(unigrams, bigrams, trigrams, {
        {L"原因\x1f究明\x1fを\x1f進める", -4500},
        {L"計画\x1f原因\x1f究明\x1fを\x1f進める", -4200}});
    commonime::KanaKanjiConverter converter{dictionary};
    ExpectTrue(L"legacy phrase baseline loads", converter.ResetLanguageModel(legacy_model));
    const auto legacy = converter.Convert(L"げんいんきゅうめいをすすめる");
    const auto target_feature = [](const auto& candidates, std::wstring_view target) {
        const auto found = std::ranges::find(candidates, target, &commonime::ConversionCandidate::text);
        ExpectTrue(L"phrase test target is reachable", found != candidates.end());
        return found == candidates.end() ? std::int64_t{0} : found->reranker_features[3];
    };
    ExpectTrue(L"legacy trigram is the sole association",
        target_feature(legacy, L"原因究明を進める") == -200);
    ExpectTrue(L"phrase model loads", converter.ResetLanguageModel(phrase_model));
    const auto phrases = converter.Convert(L"げんいんきゅうめいをすすめる");
    ExpectEqual(L"four-token phrase wins", L"原因究明を進める", phrases.front().text);
    ExpectTrue(L"phrase replaces trigram instead of adding to it",
        target_feature(phrases, L"原因究明を進める") == -4500);
    const auto longer = converter.Convert(L"けいかくげんいんきゅうめいをすすめる");
    ExpectTrue(L"longest phrase wins over stronger short phrase",
        target_feature(longer, L"計画原因究明を進める") == -4200);
    const auto different_prefix = converter.Convert(L"さいはつきゅうめいをすすめる");
    ExpectTrue(L"phrase cache distinguishes earlier tokens",
        target_feature(different_prefix, L"再発究明を進める") == -200);
    const auto four_token_fallback = converter.Convert(L"さいはつげんいんきゅうめいをすすめる");
    ExpectTrue(L"missing five-token phrase backs off to four tokens",
        target_feature(four_token_fallback, L"再発原因究明を進める") == -4500);
    const auto seeded = converter.Convert(L"きゅうめいをすすめる", L"計画原因");
    ExpectTrue(L"unsegmented preceding compound does not invent token boundaries",
        target_feature(seeded, L"究明を進める") == -200);
    const auto seeded_phrase = converter.Convert(L"きゅうめいをすすめる", L"原因");
    ExpectTrue(L"existing context seed participates in phrase score",
        target_feature(seeded_phrase, L"究明を進める") == -4500);
    const auto boundary = converter.Convert(L"きゅうめいをすすめる", L"原因\n");
    ExpectTrue(L"phrase context stops at line boundary",
        target_feature(boundary, L"究明を進める") == -200);
    std::wstring segmented;
    for (const auto& segment : converter.SegmentReading(L"げんいんきゅうめいをすすめる")) {
        segmented.append(segment.text);
    }
    ExpectEqual(L"segmentation uses phrase score", L"原因究明を進める", segmented);
    commonime::ConversionSession session;
    auto preview = converter.Suggest(L"げんいんきゅうめいをすすめる", phrases);
    if (preview.size() > 8) preview.resize(8);
    ExpectTrue(L"phrase preview starts initial conversion", session.BeginFromPreview(
        L"げんいんきゅうめいをすすめる", converter, nullptr, {}, preview.front().text, preview));
    ExpectEqual(L"phrase winner survives initial conversion", L"原因究明を進める", session.DisplayText());
    ExpectTrue(L"phrase reset returns to legacy", converter.ResetLanguageModel(legacy_model));
    const auto reset = converter.Convert(L"げんいんきゅうめいをすすめる");
    ExpectTrue(L"phrase cache reset removes extended score",
        target_feature(reset, L"原因究明を進める") == -200);
    auto empty_v3 = legacy_model;
    WriteValue(empty_v3, 8, std::uint32_t{3});
    ExpectTrue(L"v3 without phrases loads", converter.ResetLanguageModel(empty_v3));
    const auto unchanged = converter.Convert(L"げんいんきゅうめいをすすめる");
    ExpectTrue(L"v3 without phrases preserves all legacy scores", unchanged.size() == legacy.size() &&
        std::ranges::equal(legacy, unchanged, [](const auto& left, const auto& right) {
            return left.text == right.text && left.score == right.score &&
                left.reranker_features == right.reranker_features;
        }));
    auto broken = phrase_model;
    broken.pop_back();
    ExpectTrue(L"truncated phrase rejected", !converter.ResetLanguageModel(broken));
    ExpectTrue(L"invalid phrase model leaves no loaded model", !converter.HasLanguageModel());
    broken = phrase_model;
    WriteValue(broken, 24, std::uint32_t{16385});
    ExpectTrue(L"oversized phrase count rejected", !converter.ResetLanguageModel(broken));
    broken = phrase_model;
    WriteValue(broken, 8, std::uint32_t{5});
    ExpectTrue(L"unknown phrase format rejected", !converter.ResetLanguageModel(broken));
    {
        const auto backoff_model = BuildBackoffLanguageModel(
            {{L"原因", 0, 800}, {L"再発", 0, 100}, {L"究明", 0, 0}, {L"救命", 0, 0}},
            {{L"原因\x1f究明", -500, 0}},
            {},
            50);
        ExpectTrue(L"v4 backoff language model loads", converter.ResetLanguageModel(backoff_model));
        const auto bow_hit = converter.Convert(L"げんいんきゅうめい");
        ExpectTrue(L"v4 bigram hit avoids unigram backoff",
            target_feature(bow_hit, L"原因究明") == -500);
        ExpectTrue(L"v4 bigram miss applies scaled unigram backoff",
            target_feature(bow_hit, L"原因救命") == 400);
        auto broken_v4 = backoff_model;
        broken_v4.pop_back();
        ExpectTrue(L"truncated v4 backoff model rejected", !converter.ResetLanguageModel(broken_v4));
        const auto v7_nn = BuildNeuralReranker(7, false);
        ExpectTrue(L"v7 multi-domain neural reranker loads", converter.ResetNeuralReranker(v7_nn));
        auto broken_v7 = v7_nn;
        broken_v7.pop_back();
        ExpectTrue(L"truncated v7 neural reranker rejected", !converter.ResetNeuralReranker(broken_v7));
    }
    for (const std::wstring key : {L"原因\x1f究明\x1f進める",
                                  L"原因\x1f\x1fを\x1f進める",
                                  L"原因\x1f究明\x1fを\x1f進める\x1f",
                                  L"計画\x1f原因\x1f究明\x1fを\x1f進める\x1f予定"}) {
        const auto malformed = BuildLanguageModel(unigrams, bigrams, trigrams, {{key, -100}});
        ExpectTrue(L"malformed phrase key rejected", !converter.ResetLanguageModel(malformed));
    }
    const auto duplicate = BuildLanguageModel(unigrams, bigrams, trigrams,
        {{L"原因\x1f究明\x1fを\x1f進める", -100},
         {L"原因\x1f究明\x1fを\x1f進める", -200}});
    ExpectTrue(L"duplicate phrase key rejected", !converter.ResetLanguageModel(duplicate));
    const auto oversized_key = BuildLanguageModel(unigrams, bigrams, trigrams,
        {{std::wstring(513, L'あ') + L"\x1f原因\x1f究明\x1f進める", -100}});
    ExpectTrue(L"oversized phrase key rejected", !converter.ResetLanguageModel(oversized_key));
}

void TestSuggestions() {
    const auto dictionary = BuildDictionary({
        {L"とうきょう", {{L"東京", 1000, 0, 2}, {L"東境", 2000, 0, 2},
                         {L"東亰", 3000, 0, 2}, {L"東響", 4000, 0, 2}}},
        {L"がっこう", {{L"学校", 1000, 0, 1}}},
        {L"こーひー", {{L"珈琲", 1000, 0, 1}}},
        {L"おだいばかいひんこうえんえき", {{L"お台場海浜公園駅", 14000, 0x10, 2}}},
        {L"とうきょうにっぽん", {{L"東京日本", 14000, 0x10, 2}}},
        {L"に", {{L"に", 0, 0, 6}}},
        {L"いく", {{L"行く", 0, 0, 3}}},
        {L"あいうえ", {{L"除外接頭辞", 0, 1, 1}, {L"除外記号", 0, 0, 11}}},
    });
    commonime::KanaKanjiConverter converter{std::span<const std::byte>(dictionary)};
    const auto contains = [](const auto& candidates, std::wstring_view text) {
        return std::ranges::find(candidates, text, &commonime::ConversionCandidate::text) !=
               candidates.end();
    };
    ExpectTrue(L"Wikidata stays outside ordinary prefix pool", converter.Predict(L"おだいば").empty());
    ExpectTrue(L"Wikidata has dedicated prefix pool",
               contains(converter.PredictProperNames(L"おだいば"), L"お台場海浜公園駅"));
    ExpectTrue(L"short name prefix is not expanded", converter.PredictProperNames(L"おだ").empty());
    ExpectTrue(L"zero name limit", converter.PredictProperNames(L"おだいば", 0).empty());
    commonime::ConversionSession prediction;
    ExpectTrue(L"Wikidata prefix opens through Tab", prediction.BeginPrediction(L"おだいば", converter));
    ExpectEqual(L"Wikidata prefix display", L"お台場海浜公園駅", prediction.DisplayText());
    ExpectEqual(L"prefix retains original reading for Escape", L"おだいば", prediction.Reading());

    const auto model = BuildLanguageModel(
        {{L"東京", 0}, {L"に", 0}, {L"行く", 0}},
        {{L"東京\x1fに", -6000}}, {{L"東京\x1fに\x1f行く", -6000}});
    ExpectTrue(L"suggestion language model loads", converter.ResetLanguageModel(model));
    const auto continuations = converter.PredictContinuation(L"とうきょうに");
    ExpectTrue(L"fixture has a continuation", !continuations.empty());
    ExpectTrue(L"continuation and name open together", prediction.BeginPrediction(L"とうきょうに", converter));
    if (!continuations.empty()) {
        ExpectEqual(L"name does not displace continuation", continuations.front().text, prediction.DisplayText());
    }
    ExpectTrue(L"name coexists with continuation", contains(prediction.ActiveCandidates(), L"東京日本"));

    const auto crowded_dictionary = BuildDictionary({
        {L"とうきょう", {{L"東京", 1000, 0, 2}}},
        {L"とうきょうにっぽん", {{L"東京日本", 14000, 0x10, 2}}},
        {L"とうきょうにほん", {{L"通常固有一", 1000, 0, 2}, {L"通常固有二", 2000, 0, 2},
                             {L"通常固有三", 3000, 0, 2}, {L"通常固有四", 4000, 0, 2}}},
        {L"に", {{L"に", 0, 0, 6}}}, {L"いく", {{L"行く", 0, 0, 3}}},
    });
    commonime::KanaKanjiConverter crowded_converter{crowded_dictionary};
    ExpectTrue(L"crowded language model loads", crowded_converter.ResetLanguageModel(model));
    const auto ordinary_predictions = crowded_converter.Predict(L"とうきょうに");
    ExpectTrue(L"crowded fixture has four ordinary names", ordinary_predictions.size() == 4);
    ExpectTrue(L"three prediction pools open together", prediction.BeginPrediction(L"とうきょうに", crowded_converter));
    if (!ordinary_predictions.empty()) {
        ExpectEqual(L"ordinary prediction keeps first place", ordinary_predictions.front().text, prediction.DisplayText());
    }
    ExpectTrue(L"ordinary names do not consume Wikidata reserve", contains(prediction.ActiveCandidates(), L"東京日本"));
    ExpectTrue(L"ordinary word predictions do not suppress continuation", !continuations.empty() &&
               contains(prediction.ActiveCandidates(), continuations.front().text));

    for (const auto input : {L"とうきう", L"とうきょうう", L"とうきょお", L"とうきうょ", L"とうきよう"}) {
        const auto candidates = converter.Correct(input);
        ExpectTrue(L"one-edit Tokyo correction", contains(candidates, L"東京"));
        for (const auto& candidate : candidates) {
            ExpectTrue(L"correction has badge", commonime::HasCandidateUiFlag(
                candidate.ui_flags, commonime::kCandidateUiCorrection));
            ExpectEqual(L"correction stores dictionary reading", L"とうきょう", candidate.corrected_reading);
        }
    }
    ExpectTrue(L"voicing correction", contains(converter.Correct(L"がっごう"), L"学校"));
    ExpectTrue(L"long vowel correction", contains(converter.Correct(L"こーひい"), L"珈琲"));
    ExpectTrue(L"two errors are not corrected", converter.Correct(L"とあきょお").empty());
    ExpectTrue(L"short reading is not corrected", converter.Correct(L"きょう").empty());
    ExpectTrue(L"pending romaji is not corrected", converter.Correct(L"とうきょk").empty());
    ExpectTrue(L"long reading is not corrected", converter.Correct(std::wstring(25, L'あ')).empty());
    ExpectTrue(L"zero correction limit", converter.Correct(L"とうきょお", 0).empty());
    ExpectTrue(L"exact surface is not duplicated", !contains(converter.Correct(L"とうきょう"), L"東京"));
    ExpectTrue(L"affixes and symbols are not corrections", converter.Correct(L"あいうお").empty());
    ExpectTrue(L"correction small cached request", converter.Correct(L"とうきょお", 1).size() == 1);
    ExpectTrue(L"correction cache retains other candidates", converter.Correct(L"とうきょお").size() == 2);

    const std::wstring typo = L"とうきょお";
    const auto ordinary = converter.Convert(typo);
    commonime::ConversionSession space;
    ExpectTrue(L"correction begins through Space preview", space.BeginFromPreview(
        typo, converter, nullptr, {}, ordinary.front().text));
    ExpectEqual(L"immediate Space keeps unchanged input above corrections", ordinary.front().text, space.DisplayText());
    ExpectTrue(L"Space includes correction", contains(space.ActiveCandidates(), L"東京"));
    auto next_ordinary = space.ActiveCandidates().begin();
    for (const auto& candidate : ordinary) {
        next_ordinary = std::find_if(next_ordinary, space.ActiveCandidates().end(), [&](const auto& item) {
            return item.text == candidate.text;
        });
        ExpectTrue(L"correction preserves all ordinary candidates in order", next_ordinary != space.ActiveCandidates().end());
        if (next_ordinary != space.ActiveCandidates().end()) ++next_ordinary;
    }
    const auto selected = std::ranges::find(space.ActiveCandidates(), L"東京", &commonime::ConversionCandidate::text);
    if (selected != space.ActiveCandidates().end()) {
        ExpectTrue(L"correction can be selected by visible number", space.SelectVisibleCandidate(
            static_cast<std::size_t>(selected - space.ActiveCandidates().begin())));
        ExpectEqual(L"only surface is committed", L"東京", space.DisplayText());
        ExpectEqual(L"correction retains original input", typo, space.Reading());
    }
    ExpectTrue(L"correction opens through Tab", prediction.BeginPrediction(typo, converter));
    ExpectTrue(L"Tab includes correction", contains(prediction.ActiveCandidates(), L"東京"));

    const auto id = std::to_wstring(GetCurrentProcessId());
    const auto path = std::filesystem::temp_directory_path() / (L"CommonIME-CorrectionTest-" + id + L".bin");
    {
        commonime::CandidateLearning learning{path, L"Local\\CommonIME.CorrectionTest." + id};
        ExpectTrue(L"learning correction session", prediction.BeginPrediction(typo, converter, &learning));
        ExpectTrue(L"correction is not ordinary learning", !prediction.LearnSelectedCandidates());
        ExpectTrue(L"typo mapping not saved", learning.LearnedCount(typo, L"東京") == 0);
    }
    std::error_code error;
    std::filesystem::remove(path, error);
    ExpectTrue(L"correction learning test cleanup", !error);
    const auto updated_model = BuildLanguageModel({{L"東京", 10000}, {L"東境", -10000}}, {}, {});
    ExpectTrue(L"updated suggestion model loads", converter.ResetLanguageModel(updated_model));
    const auto updated_corrections = converter.Correct(typo);
    ExpectTrue(L"updated correction available", !updated_corrections.empty());
    if (!updated_corrections.empty()) {
        ExpectEqual(L"language model reset invalidates corrections", L"東境", updated_corrections.front().text);
    }
    const auto empty_dictionary = BuildDictionary({});
    (void)converter.Reset(empty_dictionary);
    ExpectTrue(L"dictionary reset invalidates corrections", converter.Correct(typo).empty());
    ExpectTrue(L"dictionary reset invalidates name cache", converter.PredictProperNames(L"おだいば").empty());
}

void TestCorrectedPredictions() {
    const auto dictionary = BuildDictionary({
        {L"おだいばかいひんこうえんえき", {{L"お台場海浜公園駅", 14000, 0x10, 2}}},
        {L"おだいばかいひんがいど", {{L"海浜ガイド", 1000, 0, 1}}},
        {L"おだいばかいにんほん", {{L"入力どおりの予測", 1000, 0, 1}}},
        {L"おだいばかいひんせつび", {{L"除外する接尾辞", 0, 0x02, 9}}},
    });
    commonime::KanaKanjiConverter converter{dictionary};
    const auto contains = [](const auto& candidates, std::wstring_view surface) {
        return std::ranges::find(candidates, surface, &commonime::ConversionCandidate::text) != candidates.end();
    };
    for (const auto input : {L"おだいばかいびん", L"おだいばかひん", L"おだいばかいいひん",
                             L"おだいばかひいん", L"おだいばかいにん", L"あだいばかいひん"}) {
        const auto candidates = converter.PredictCorrected(input);
        ExpectTrue(L"one-kana typo completes a proper name", contains(candidates, L"お台場海浜公園駅"));
        ExpectTrue(L"word and name pools both survive", contains(candidates, L"海浜ガイド"));
        ExpectTrue(L"affixes are not corrected predictions", !contains(candidates, L"除外する接尾辞"));
        const auto found = std::ranges::find(candidates, L"お台場海浜公園駅", &commonime::ConversionCandidate::text);
        if (found != candidates.end()) {
            ExpectEqual(L"completion retains full dictionary reading", L"おだいばかいひんこうえんえき", found->corrected_reading);
            ExpectTrue(L"completion is both prediction and correction",
                commonime::HasCandidateUiFlag(found->ui_flags, commonime::kCandidateUiCorrection) &&
                commonime::HasCandidateUiFlag(found->ui_flags, commonime::kCandidateUiPrediction));
        }
    }
    for (const auto raw : {L"odaibakaihjnkou", L"odaibakahinkou", L"odaibakaiihinkou", L"odaibakaihniko"}) {
        const auto composer = Compose(raw);
        ExpectTrue(L"one-key typo completes a proper name",
            contains(converter.PredictCorrected(composer.CurrentText(), raw), L"お台場海浜公園駅"));
    }
    ExpectTrue(L"short input does not expand", converter.PredictCorrected(L"おだいぶ").empty());
    ExpectTrue(L"two kana errors do not expand", !contains(converter.PredictCorrected(L"あだいばかいにん"), L"お台場海浜公園駅"));
    ExpectTrue(L"overlong input does not expand", converter.PredictCorrected(std::wstring(25, L'あ')).empty());
    ExpectTrue(L"matching prefix is not relabeled as correction", !contains(converter.PredictCorrected(L"おだいばかいひん"), L"お台場海浜公園駅"));
    const auto pending = Compose(L"odaibakaihik");
    ExpectTrue(L"unfinished valid syllable is protected", converter.PredictCorrected(pending.CurrentText(), pending.CorrectionInput()).empty());
    ExpectTrue(L"stale physical keys cannot supply predictions", converter.PredictCorrected(L"おだいばかいにん", L"nihpngo").empty());

    const std::wstring input = L"おだいばかいにん";
    std::vector<commonime::ConversionCandidate> ordinary;
    for (int index = 0; index < 12; ++index) ordinary.push_back({L"通常" + std::to_wstring(index), index});
    auto page = converter.Suggest(input, ordinary);
    for (std::size_t index = 0; index < 4; ++index) {
        ExpectEqual(L"corrected prediction preserves leading ordinary candidates", ordinary[index].text, page[index].text);
    }
    ExpectEqual(L"unchanged prefix prediction stays ahead of repairs", L"入力どおりの予測", page[4].text);
    ExpectEqual(L"corrected name follows every unchanged candidate", L"お台場海浜公園駅", page[13].text);
    ExpectEqual(L"corrected word follows every unchanged candidate", L"海浜ガイド", page[14].text);
    auto cursor = page.begin();
    for (const auto& candidate : ordinary) {
        cursor = std::find_if(cursor, page.end(), [&](const auto& item) { return item.text == candidate.text; });
        ExpectTrue(L"corrected prediction preserves ordinary order", cursor != page.end());
        if (cursor != page.end()) ++cursor;
    }
    const auto id = std::to_wstring(GetCurrentProcessId());
    const auto path = std::filesystem::temp_directory_path() / (L"CommonIME-CorrectedPrediction-" + id + L".bin");
    {
        commonime::CandidateLearning learning{path, L"Local\\CommonIME.CorrectedPrediction." + id};
        page.resize(8);
        commonime::ConversionSession session;
        ExpectTrue(L"Space preserves corrected completion preview", session.BeginFromPreview(
            input, converter, &learning, {}, page.front().text, page));
        for (std::size_t index = 0; index < page.size(); ++index) {
            ExpectEqual(L"corrected completion page stays stable", page[index].text, session.ActiveCandidates()[index].text);
        }
        for (std::size_t step = 0; step < session.ActiveCandidates().size() &&
             session.DisplayText() != L"お台場海浜公園駅"; ++step) (void)session.SelectCandidate(1);
        ExpectEqual(L"Space selects corrected completion surface", L"お台場海浜公園駅", session.DisplayText());
        ExpectEqual(L"Escape retains the original partial typo", input, session.Reading());
        ExpectTrue(L"partial typo is not learned as a reading", !session.LearnSelectedCandidates());
        ExpectTrue(L"no correction mapping was persisted", learning.LearnedCount(input, L"お台場海浜公園駅") == 0);
        ExpectTrue(L"immediate Space also finds corrected completion", session.BeginFromPreview(input, converter, nullptr, {}, {}));
        ExpectTrue(L"immediate Space has the name", contains(session.ActiveCandidates(), L"お台場海浜公園駅"));
    }
    std::error_code error;
    std::filesystem::remove(path, error);
    ExpectTrue(L"corrected prediction learning cleanup", !error);
    ordinary.push_back({L"お台場海浜公園駅", 0});
    const auto deduplicated = converter.Suggest(input, ordinary);
    ExpectTrue(L"ordinary surface is not duplicated by completion",
        std::ranges::count(deduplicated, L"お台場海浜公園駅", &commonime::ConversionCandidate::text) == 1);

    const auto model = BuildLanguageModel({{L"お台場海浜公園駅", -10000}}, {}, {});
    const auto old_score = converter.PredictCorrected(input).front().score;
    ExpectTrue(L"completion language model loads", converter.ResetLanguageModel(model));
    ExpectTrue(L"completion cache refreshes on model change", converter.PredictCorrected(input).front().score < old_score);
    const auto empty = BuildDictionary({});
    (void)converter.Reset(empty);
    ExpectTrue(L"completion cache refreshes on dictionary change", converter.PredictCorrected(input).empty());

    const auto distance_dictionary = BuildDictionary({
        {L"かごうほうしき", {{L"化合方式", 1000, 0, 1}}},
        {L"かろうほうしき", {{L"過労方式", 1000, 0, 1}}},
        {L"かとうほうしき", {{L"加糖方式", 1000, 0, 1}}},
        {L"かようほうしき", {{L"火曜方式", 1000, 0, 1}}},
    });
    commonime::KanaKanjiConverter distance_converter{distance_dictionary};
    const auto raw = Compose(L"kafouhou");
    const auto ranked = distance_converter.PredictCorrected(raw.CurrentText(), raw.CorrectionInput());
    ExpectTrue(L"corrected prediction uses nearby keys only", ranked.size() == 3);
    if (ranked.size() == 3) {
        ExpectEqual(L"closest key completion first", L"化合方式", ranked[0].text);
        ExpectEqual(L"closer diagonal completion second", L"過労方式", ranked[1].text);
        ExpectEqual(L"farther diagonal completion third", L"加糖方式", ranked[2].text);
    }
}

void TestRealCorrectedPredictions(commonime::KanaKanjiConverter& converter) {
    double maximum_ms = 0;
    for (const auto raw : {L"odaibakaihjnkou", L"odaibakahinkou", L"odaibakaiihinkou"}) {
        const auto composer = Compose(raw);
        const auto reading = composer.CurrentText();
        const auto ordinary = converter.Convert(reading);
        const auto start = std::chrono::steady_clock::now();
        const auto page = converter.Suggest(reading, ordinary, raw);
        maximum_ms = (std::max)(maximum_ms, std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - start).count());
        const auto found = std::ranges::find(page, L"お台場海浜公園駅", &commonime::ConversionCandidate::text);
        if (found == page.end()) {
            std::cerr << "Corrected prefix missing: " << ToUtf8(raw) << '\n';
        }
        ExpectTrue(L"real typo prefix still completes the station", found != page.end());
        ExpectTrue(L"real corrected prefixes follow all unchanged candidates", std::is_partitioned(
            page.begin(), page.end(), [](const auto& candidate) {
                return !commonime::HasCandidateUiFlag(candidate.ui_flags, commonime::kCandidateUiCorrection);
            }));
    }
    std::wcout << L"Corrected prefix suggestions (3 uncached queries, excluding ordinary conversion): max "
               << maximum_ms << L" ms\n";
}

void TestInputSuggestionTimer() {
    const auto pump = [](ULONGLONG milliseconds) {
        const auto deadline = GetTickCount64() + milliseconds;
        while (GetTickCount64() < deadline) {
            MSG message{};
            while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
                TranslateMessage(&message);
                DispatchMessageW(&message);
            }
            const auto now = GetTickCount64();
            if (now < deadline) {
                MsgWaitForMultipleObjectsEx(0, nullptr, static_cast<DWORD>(deadline - now),
                                            QS_ALLINPUT, MWMO_INPUTAVAILABLE);
            }
        }
    };
    unsigned calls = 0;
    {
        commonime::tsf::InputSuggestionTimer timer{GetModuleHandleW(nullptr), [](void* context) {
            ++*static_cast<unsigned*>(context);
        }, &calls};
        timer.Schedule(20);
        pump(80);
        ExpectTrue(L"suggestion timer is one shot", calls == 1);
        timer.Schedule(120);
        pump(25);
        timer.Schedule(120);
        pump(60);
        ExpectTrue(L"typing resets suggestion deadline", calls == 1);
        pump(100);
        ExpectTrue(L"latest input receives suggestions", calls == 2);
        timer.Schedule(20);
        timer.Cancel();
        pump(60);
        ExpectTrue(L"commit or focus loss cancels suggestions", calls == 2);
        timer.Schedule(20);
        timer.Close();
        pump(60);
        ExpectTrue(L"deactivation cancels timer window", calls == 2);
        timer.Schedule(20);
        pump(60);
        ExpectTrue(L"reactivation can schedule again", calls == 3);
        timer.Schedule(20);
    }
    pump(60);
    ExpectTrue(L"destroyed service cannot receive timer", calls == 3);
}

void TestUserSettings() {
    const auto id = std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64());
    const auto folder = std::filesystem::temp_directory_path() / (L"CommonIME-SettingsTest-" + id);
    const auto path = folder / L"settings.bin";
    commonime::UserSettings settings;
    ExpectTrue(L"missing settings use compatible defaults", commonime::UserSettings::Load(path) == settings);
    settings = {false, false, false, 2, 19, 2, false, true};
    ExpectTrue(L"custom settings save", settings.Save(path));
    ExpectTrue(L"settings persist in new reader", commonime::UserSettings::Load(path) == settings);
    {
        const std::array<std::uint32_t, 8> legacy{1, 0, 1, 0, 2, 19, 1, 0};
        std::ofstream v1(path, std::ios::binary | std::ios::trunc);
        v1.write(reinterpret_cast<const char*>(legacy.data()), sizeof(legacy));
    }
    const auto loaded_v1 = commonime::UserSettings::Load(path);
    ExpectTrue(
        L"v1 settings remain readable with live_conversion disabled",
        loaded_v1 == commonime::UserSettings{false, true, false, 2, 19, 1, false, false});
    { std::ofstream corrupt(path, std::ios::binary | std::ios::trunc); corrupt << "broken"; }
    ExpectTrue(L"corrupt settings use safe defaults", commonime::UserSettings::Load(path) == commonime::UserSettings{});
    settings.font_size = 999;
    ExpectTrue(L"invalid settings rejected", !settings.Save(path));
    commonime::RomajiComposer composer;
    for (int punctuation = 0; punctuation < 4; ++punctuation) {
        settings = {}; settings.punctuation = punctuation;
        composer.Clear(); composer.SetSettings(settings);
        for (auto ch : std::wstring(L"ka,.")) composer.Push(ch);
        const auto expected = std::array{L"か、。", L"か，。", L"か，．", L"か、．"}[punctuation];
        ExpectEqual(L"punctuation applies to preedit", expected, composer.CurrentText());
        ExpectEqual(L"punctuation survives commit", expected, composer.FinalizedHiragana());
        composer.Pop();
        ExpectTrue(L"punctuation backspace remains one unit", composer.CurrentText().size() == 2);
    }
    std::vector<commonime::ConversionCandidate> candidates{{L"今日", 1}, {L"強", 2}, {L"京", 3}};
    const auto original = candidates;
    commonime::KanaKanjiConverter::PromoteLiteralKatakana(L"きょう", candidates, 0);
    ExpectTrue(L"disabled katakana promotion preserves list", candidates.size() == original.size() && candidates[1].text == original[1].text);
    commonime::KanaKanjiConverter::PromoteLiteralKatakana(L"きょう", candidates, 2);
    ExpectEqual(L"katakana can occupy second place", L"キョウ", candidates[1].text);
    const auto dictionary = BuildDictionary({
        {L"とうきょう", {{L"東京", 1000, 0, 2}}},
        {L"がっこう", {{L"学校", 1000, 0, 1}}},
    });
    commonime::KanaKanjiConverter converter{dictionary};
    ExpectTrue(L"prediction fixture available", !converter.Predict(L"とうきょ").empty());
    ExpectTrue(L"correction fixture available", !converter.Correct(L"がっこお").empty());
    settings = {}; settings.prediction = false; settings.correction = false;
    converter.SetSettings(settings);
    const auto suggestions = converter.Suggest(L"とうきょ", converter.Convert(L"とうきょ"));
    ExpectTrue(L"disabled suggestions contain no predictions or repairs", std::ranges::none_of(suggestions, [](const auto& c) {
        return (c.ui_flags & (commonime::kCandidateUiPrediction | commonime::kCandidateUiCorrection)) != 0;
    }));
    ExpectTrue(L"disabled repairs bypass existing cache", converter.Correct(L"がっこお").empty());
    commonime::ConversionSession prediction;
    ExpectTrue(L"disabled prediction also blocks Tab", !prediction.BeginPrediction(L"とうきょ", converter));
    ExpectEqual(L"ordinary conversion stays available", L"東京", converter.Convert(L"とうきょう").front().text);
    commonime::CandidateLearning learning(folder / L"learning.bin", L"Local\\CommonIME.SettingsTest." + id);
    const std::array entries{commonime::LearnedCandidate{L"きょう", L"京", {}}};
    ExpectTrue(L"management fixture learns", learning.Learn(entries));
    learning.SetLearningEnabled(false);
    ExpectTrue(L"learning disabled rejects new count", !learning.Learn(entries) && learning.LearnedCount(L"きょう", L"京") == 1);
    const auto backup = folder / L"backup.bin";
    ExpectTrue(L"learning backup succeeds", learning.Backup(backup));
    ExpectTrue(L"learning clear succeeds", learning.ClearLearning() && learning.LearnedCount(L"きょう", L"京") == 0);
    ExpectTrue(L"learning restore succeeds", learning.Restore(backup) && learning.LearnedCount(L"きょう", L"京") == 1);
    ExpectTrue(L"invalid restore preserves current data", !learning.Restore(path) && learning.LearnedCount(L"きょう", L"京") == 1);
    commonime::CandidateLearning another(folder / L"learning.bin", L"Local\\CommonIME.SettingsTest." + id);
    ExpectTrue(L"restored explicit learning visible to other instance", another.ExplicitCountCached(L"きょう", L"京") == 0 && another.Refresh() && another.ExplicitCountCached(L"きょう", L"京") == 1);
    ExpectTrue(L"settings reset saves without clearing learning", commonime::UserSettings{}.Save(path) && another.LearnedCount(L"きょう", L"京") == 1);
    std::error_code error;
    std::filesystem::remove_all(folder, error);
}

void TestLiveConversionSession() {
    const auto dictionary = BuildDictionary({
        {L"きょう", {{L"今日", 1000, 0, 1}, {L"京", 1200, 0, 1}}},
        {L"は", {{L"は", 800, 0, 6}}},
        {L"あめ", {{L"雨", 1000, 0, 1}, {L"飴", 1300, 0, 1}}},
        {L"です", {{L"です", 800, 0, 7}}},
        {L"あした", {{L"明日", 1000, 0, 1}}},
        {L"すごく", {{L"すごく", 900, 0, 1}, {L"凄く", 1000, 0, 1}}},
        {L"く", {{L"区", 900, 0, 1}, {L"く", 1500, 0, 0}}},
    });
    commonime::KanaKanjiConverter converter{dictionary};
    commonime::ConversionSession session;

    // Word-continuation context: すご + く keeps kana く instead of 区.
    ExpectEqual(L"ku without context converts to kanji", L"区", converter.Convert(L"く").front().text);
    ExpectEqual(L"ku after sugo stays kana", L"く", converter.Convert(L"く", L"すご").front().text);
    ExpectEqual(L"ku after particle keeps kanji", L"区", converter.Convert(L"く", L"きょうは").front().text);
    ExpectTrue(L"live update after sugo begins", session.UpdateLive(L"く", converter, nullptr, L"すご"));
    ExpectEqual(L"live update after sugo stays kana", L"く", session.DisplayText());
    session.Clear();

    // Incremental live updates focus the trailing segment.
    ExpectTrue(L"live update begins", session.UpdateLive(L"きょうは", converter));
    ExpectEqual(L"live initial conversion", L"今日は", session.DisplayText());
    ExpectTrue(L"live focuses last segment", session.ActiveSegmentIndex() + 1 == session.SegmentCount());

    // User modifies the first segment: it becomes locked.
    ExpectTrue(L"live move or select first segment", session.SelectCandidate(1));
    const std::wstring locked_display = session.DisplayText();
    ExpectTrue(L"modified segment is locked", session.IsSegmentLocked(session.ActiveSegmentIndex()));
    ExpectTrue(L"locked reading length covers modified segment", session.LockedReadingLength() == 4);

    // Continuing to type preserves the locked prefix and converts only the tail.
    ExpectTrue(L"live update appends tail", session.UpdateLive(L"きょうはあめです", converter));
    ExpectTrue(
        L"locked prefix stays unchanged after appending",
        session.DisplayText().starts_with(locked_display));
    ExpectEqual(
        L"live appended tail converts normally",
        locked_display + L"雨です",
        session.DisplayText());
    ExpectTrue(
        L"live update refocuses trailing segment",
        session.ActiveSegmentIndex() + 1 == session.SegmentCount());

    // Modifying the trailing segment locks it too, and further typing preserves both.
    ExpectTrue(L"live select alternate for tail", session.SelectCandidate(1));
    const std::wstring locked_two = session.DisplayText();
    ExpectTrue(L"live update appends second clause", session.UpdateLive(L"きょうはあめですあした", converter));
    ExpectEqual(
        L"both locked segments preserved on further input",
        locked_two + L"明日",
        session.DisplayText());

    // Backspace past a locked segment unlocks cleanly and reconverts.
    ExpectTrue(L"live backspace shrinks cleanly", session.UpdateLive(L"きょう", converter));
    ExpectEqual(L"live backspace reconverts remaining reading", L"今日", session.DisplayText());
    ExpectTrue(L"shrunk reading unlocks discarded segments", session.LockedReadingLength() == 0);

    // Boundary adjustment locks the resized segment across subsequent live updates.
    ExpectTrue(L"live reset for boundary test", session.UpdateLive(L"きょうは", converter));
    ExpectTrue(L"live shorten boundary", session.AdjustActiveBoundary(-1));
    ExpectTrue(L"resized segment is locked", session.IsSegmentLocked(session.ActiveSegmentIndex()));
    const std::size_t resized_locked_len = session.LockedReadingLength();
    ExpectTrue(L"resized segment has non-zero locked length", resized_locked_len > 0 && resized_locked_len < 4);
    ExpectTrue(L"live update after boundary resize", session.UpdateLive(L"きょうはあめ", converter));
    ExpectTrue(L"boundary lock survives live update", session.LockedReadingLength() == resized_locked_len);

    // Whole-unit live conversion preserves an explicit candidate choice across
    // commit-time forced UpdateLiveWhole and subsequent appended input.
    session.Clear();
    ExpectTrue(L"live whole begins", session.UpdateLiveWhole(L"あめ", converter));
    ExpectEqual(L"live whole initial conversion", L"雨", session.DisplayText());
    ExpectTrue(L"live whole select second candidate", session.SelectVisibleCandidate(1));
    ExpectEqual(L"live whole shows selected candidate", L"飴", session.DisplayText());
    ExpectTrue(L"live whole commit-time refresh keeps selection", session.UpdateLiveWhole(L"あめ", converter));
    ExpectEqual(L"live whole selected candidate survives commit refresh", L"飴", session.DisplayText());
    ExpectTrue(L"live whole appending preserves locked selection", session.UpdateLiveWhole(L"あめです", converter));
    ExpectEqual(L"live whole locked prefix plus converted tail", L"飴です", session.DisplayText());
    ExpectTrue(L"live whole backspace unlocks discarded selection", session.UpdateLiveWhole(L"あ", converter));
    ExpectTrue(L"live whole unlocked after backspace", session.LockedReadingLength() == 0);
}

void TestInvalidSplitReranking() {
    // The same model bonus must still apply to valid candidates, but cannot
    // promote invalid noun + isolated particle/interjection analyses.
    for (const auto pos : {std::uint8_t{6}, std::uint8_t{10}}) {
        const auto dictionary = BuildDictionary({
            {L"ていじゅん", {{L"貞順", 500, 0, 1, 1}}},
            {L"い", {{L"い", 500, 0, pos, static_cast<std::uint8_t>(pos == 6 ? 19 : 27)}}},
            {L"ていじゅんい", {{L"低順位", 100, 0, 1, 1}}},
        });
        commonime::KanaKanjiConverter converter{dictionary};
        const auto neutral_model = BuildNeuralReranker();
        ExpectTrue(L"invalid split neutral model loads", converter.ResetNeuralReranker(neutral_model));
        const auto before = converter.Convert(L"ていじゅんい");
        const auto boosting_model = BuildNeuralReranker(6, true);
        ExpectTrue(L"invalid split boosting model loads", converter.ResetNeuralReranker(boosting_model));
        const auto after = converter.Convert(L"ていじゅんい");
        for (const auto& expected : before) {
            if (expected.text != L"貞順い" && expected.text != L"低順位") continue;
            const auto found = std::ranges::find(after, expected.text, &commonime::ConversionCandidate::text);
            ExpectTrue(L"guard retains candidate availability", found != after.end());
            if (found == after.end()) continue;
            const bool invalid = expected.text == L"貞順い";
            ExpectTrue(L"invalid split evidence follows candidate", found->has_invalid_inflection_split == invalid);
            ExpectTrue(L"only invalid splits reject the neural bonus",
                       invalid ? found->score == expected.score : found->score < expected.score);
        }
        ExpectTrue(L"fixture includes the invalid split", std::ranges::any_of(after, [](const auto& c) {
            return c.text == L"貞順い";
        }));
    }
}

void TestInputCandidateLayout() {
    const auto dictionary = BuildDictionary({
        {L"おだいばかいひんこうえんえき", {{L"お台場海浜公園駅", 14000, 0x10, 2}}},
        {L"おだいばかいひんこうえん", {{L"お台場海浜公園", 1000, 0, 2}}},
        {L"おだいぶ", {{L"補正語", 1000, 0, 1}}},
    });
    commonime::KanaKanjiConverter converter{dictionary};
    for (const auto mark : {L"、", L"。", L",", L".", L"！", L"？", L"「", L"」", L"（", L"）", L"！？", L"\n"}) {
        for (const bool leading : {false, true}) {
            const std::wstring prefix = leading ? mark : L"";
            const std::wstring suffix = leading ? L"" : mark;
            const std::wstring input = prefix + L"おだいば" + suffix;
            const auto page = converter.Suggest(input, {{input, 0}});
            const auto expected = prefix + L"お台場海浜公園駅" + suffix;
            ExpectTrue(L"punctuated input retains predicted name and punctuation",
                std::ranges::find(page, expected, &commonime::ConversionCandidate::text) != page.end());
            ExpectTrue(L"punctuated predictions remain reachable on first page",
                std::ranges::find(page, expected, &commonime::ConversionCandidate::text) - page.begin() < 8);
            ExpectTrue(L"punctuated suggestions preserve original fallback",
                std::ranges::find(page, input, &commonime::ConversionCandidate::text) != page.end());
        }
    }
    const auto clause_page = converter.Suggest(L"前文、おだいば。", {{L"前文、おだいば。", 0}});
    ExpectTrue(L"internal punctuation scopes predictions to the last phrase",
        std::ranges::find(clause_page, L"前文、お台場海浜公園駅。",
                          &commonime::ConversionCandidate::text) != clause_page.end());
    commonime::ConversionSession punctuated_session;
    ExpectTrue(L"punctuated preview starts Space conversion", punctuated_session.BeginFromPreview(
        L"前文、おだいば。", converter, nullptr, {}, clause_page.front().text, clause_page));
    for (std::size_t index = 0; index < clause_page.size() &&
         punctuated_session.DisplayText() != L"前文、お台場海浜公園駅。"; ++index) {
        punctuated_session.SelectCandidate(1);
    }
    ExpectEqual(L"Space retains the full punctuated composition", L"前文、お台場海浜公園駅。",
        punctuated_session.DisplayText());
    ExpectEqual(L"Escape retains the original punctuated reading", L"前文、おだいば。",
        punctuated_session.Reading());
    ExpectEqual(L"punctuation-only input is unchanged", L"、。",
        converter.Suggest(L"、。", {{L"、。", 0}}).front().text);
    ExpectEqual(L"long vowel is not a phrase delimiter", L"こーひー",
        commonime::KanaKanjiConverter::SuggestionReading(L"こーひー。"));
    std::vector<commonime::ConversionCandidate> ordinary;
    for (int index = 0; index < 12; ++index) {
        ordinary.push_back({L"通常" + std::to_wstring(index), index});
    }
    const auto merged = converter.Suggest(L"おだいば", ordinary);
    ExpectTrue(L"supplementary candidates do not remove ordinary ones", merged.size() == 15);
    for (std::size_t index = 0; index < 4; ++index) {
        ExpectEqual(L"strong ordinary candidates outrank weaker correction", ordinary[index].text, merged[index].text);
    }
    ExpectEqual(L"name reserve on first page", L"お台場海浜公園駅", merged[4].text);
    ExpectEqual(L"word reserve on first page", L"お台場海浜公園", merged[5].text);
    ExpectEqual(L"weak correction follows stronger ordinary candidates", L"補正語", merged.back().text);
    auto cursor = merged.begin();
    for (const auto& candidate : ordinary) {
        cursor = std::find_if(cursor, merged.end(), [&](const auto& item) { return item.text == candidate.text; });
        ExpectTrue(L"all ordinary candidates remain in relative order", cursor != merged.end());
        if (cursor != merged.end()) ++cursor;
    }
    auto duplicate = ordinary;
    duplicate.push_back({L"お台場海浜公園駅", 0});
    const auto deduplicated = converter.Suggest(L"おだいば", duplicate);
    ExpectTrue(L"normal and predicted surfaces are deduplicated",
        std::ranges::count(deduplicated, L"お台場海浜公園駅", &commonime::ConversionCandidate::text) == 1);

    const auto id = std::to_wstring(GetCurrentProcessId());
    const auto path = std::filesystem::temp_directory_path() / (L"CommonIME-PreviewTest-" + id + L".bin");
    {
        commonime::CandidateLearning learning{path, L"Local\\CommonIME.PreviewTest." + id};
        std::vector<commonime::ConversionCandidate> page(merged.begin(), merged.begin() + 8);
        commonime::ConversionSession session;
        ExpectTrue(L"Space preserves mixed preview page", session.BeginFromPreview(
            L"おだいば", converter, &learning, {}, page.front().text, page));
        for (std::size_t index = 0; index < page.size(); ++index) {
            const auto& current = session.ActiveCandidates()[index];
            ExpectEqual(L"preview candidate order survives Space", page[index].text, current.text);
            ExpectTrue(L"preview badges survive Space", page[index].ui_flags == current.ui_flags);
            ExpectEqual(L"correction reading survives Space", page[index].corrected_reading, current.corrected_reading);
        }
        for (int step = 0; step < 4; ++step) {
            ExpectTrue(L"Space cycles toward predicted name", session.SelectCandidate(1));
        }
        ExpectEqual(L"predicted name is selectable with Space", L"お台場海浜公園駅", session.DisplayText());
        for (std::size_t step = 0; step < session.ActiveCandidates().size() && session.DisplayText() != L"補正語"; ++step) {
            ExpectTrue(L"Space reaches lower confidence correction", session.SelectCandidate(1));
        }
        ExpectEqual(L"correction commits only surface", L"補正語", session.DisplayText());
        ExpectEqual(L"Escape can recover original reading", L"おだいば", session.Reading());
        ExpectTrue(L"Space correction does not learn typo", !session.LearnSelectedCandidates());
        ExpectTrue(L"Space correction learning count stays zero", learning.LearnedCount(L"おだいば", L"補正語") == 0);
    }
    std::error_code error;
    std::filesystem::remove(path, error);
    ExpectTrue(L"preview learning test cleanup", !error);
}

void TestRealInputSuggestions(commonime::KanaKanjiConverter& converter) {
    const std::pair<std::wstring_view, std::wstring_view> cases[] = {
        {L"おだいばかいひん", L"お台場海浜公園駅"},
        {L"とうきょお", L"東京"},
        {L"たにおかだいこ", L"谷岡大后"},
    };
    double maximum_ms = 0;
    for (const auto& [reading, target] : cases) {
        const auto ordinary = converter.Convert(reading);
        const auto start = std::chrono::steady_clock::now();
        auto page = converter.Suggest(reading, ordinary);
        maximum_ms = (std::max)(maximum_ms, std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - start).count());
        ExpectTrue(L"real input target remains available",
            std::ranges::find(page, target, &commonime::ConversionCandidate::text) != page.end());
        commonime::ConversionSession session;
        ExpectTrue(L"real input preview opens with Space", session.BeginFromPreview(
            std::wstring(reading), converter, nullptr, {}, page.front().text, page));
        for (std::size_t index = 0; index < page.size(); ++index) {
            ExpectEqual(L"real displayed page survives Space", page[index].text, session.ActiveCandidates()[index].text);
        }
        ExpectTrue(L"immediate Space works before timer", session.BeginFromPreview(
            std::wstring(reading), converter, nullptr, {}, ordinary.front().text));
        const auto& candidates = session.ActiveCandidates();
        const auto found = std::ranges::find(candidates, target, &commonime::ConversionCandidate::text);
        ExpectTrue(L"immediate Space target remains available", found != candidates.end());
        // No preview may be available when finalizing a pending 'n'.
        ExpectTrue(L"Space without preview still starts", session.BeginFromPreview(
            std::wstring(reading), converter, nullptr, {}, {}));
        ExpectTrue(L"Space without preview still predicts",
            std::ranges::find(session.ActiveCandidates(), target, &commonime::ConversionCandidate::text) !=
                session.ActiveCandidates().end());
    }
    std::wcout << L"Input suggestions (3 queries, excluding ordinary conversion): max "
               << maximum_ms << L" ms\n";
}

void TestMixedCorrectionRanking() {
    const auto dictionary = BuildDictionary({
        {L"にほんご", {{L"日本語", 1000, 0, 1}}},
        {L"にほんごお", {{L"稀な通常語", 35000, 0, 1}}},
        {L"にほんが", {{L"日本画", 1000, 0, 1}}},
    });
    commonime::KanaKanjiConverter converter{dictionary};
    const auto reading = L"にほんごお";
    auto ordinary = converter.Convert(reading);
    // Installed reranker scores need not share the dictionary cost scale.
    ordinary.front().score = -1000000000;
    auto page = converter.Suggest(reading, ordinary, L"nihongoo");
    ExpectEqual(L"rare exact word stays first regardless of correction score", L"稀な通常語", page.front().text);
    const auto repaired = std::ranges::find(page, L"日本語", &commonime::ConversionCandidate::text);
    ExpectTrue(L"correction remains selectable", repaired != page.end());
    if (repaired != page.end()) {
        ExpectTrue(L"deferred correction retains badge", commonime::HasCandidateUiFlag(
            repaired->ui_flags, commonime::kCandidateUiCorrection));
        ExpectEqual(L"deferred correction retains reading", L"にほんご", repaired->corrected_reading);
    }
    auto position = page.begin();
    for (const auto& candidate : ordinary) {
        position = std::find_if(position, page.end(), [&](const auto& item) { return item.text == candidate.text; });
        ExpectTrue(L"every ordinary candidate retains order ahead of correction", position != page.end() && position < repaired);
        if (position != page.end()) ++position;
    }
    const auto correct = converter.Suggest(L"にほんが", converter.Convert(L"にほんが"), L"nihonga");
    ExpectEqual(L"plausible exact word beats another word's correction", L"日本画", correct.front().text);
    auto correction = converter.CorrectRomaji(L"nihongoo");
    ExpectTrue(L"fixture has shared correction evidence", !correction.empty() && correction.front().comparison_cost.has_value());
    if (!correction.empty()) {
        commonime::ConversionCandidate equal{L"同程度の通常候補", -999999};
        equal.comparison_cost = correction.front().comparison_cost;
        ExpectEqual(L"equal evidence prefers unchanged input", equal.text,
            converter.MergeCorrections(reading, {equal}, correction).front().text);
        equal.comparison_cost = *equal.comparison_cost + 1000;
        ExpectEqual(L"stronger correction cannot displace unchanged input", equal.text,
            converter.MergeCorrections(reading, {equal}, correction).front().text);
        equal.ui_flags |= commonime::kCandidateUiLearned;
        ExpectEqual(L"explicit learning is evidence for ordinary candidate", equal.text,
            converter.MergeCorrections(reading, {equal}, correction).front().text);
    }
    commonime::ConversionCandidate generated_katakana{L"プロジェクト", 33646};
    generated_katakana.comparison_cost = 33646;
    generated_katakana.ui_flags |= commonime::kCandidateUiOrthographicVariant;
    commonime::ConversionCandidate mistaken_loanword{L"プロイエクト", 17215};
    mistaken_loanword.comparison_cost = 17215;
    mistaken_loanword.ui_flags |= commonime::kCandidateUiCorrection;
    ExpectEqual(L"valid generated katakana resists a marginal correction", L"プロジェクト",
        converter.MergeCorrections(L"ぷろじぇくと", {generated_katakana}, {mistaken_loanword}).front().text);
    generated_katakana.ui_flags = commonime::kCandidateUiNone;
    ExpectEqual(L"weak segmented candidate also keeps unchanged-reading priority", L"プロジェクト",
        converter.MergeCorrections(L"ぷろじぇくと", {generated_katakana}, {mistaken_loanword}).front().text);
    const auto id = std::to_wstring(GetCurrentProcessId());
    const auto path = std::filesystem::temp_directory_path() / (L"CommonIME-MixedRanking-" + id + L".bin");
    {
        commonime::CandidateLearning learning{path, L"Local\\CommonIME.MixedRanking." + id};
        commonime::ConversionSession session;
        ExpectTrue(L"immediate Space uses unchanged-reading priority", session.BeginFromPreview(
            reading, converter, &learning, {}, ordinary.front().text, {}, L"nihongoo"));
        ExpectEqual(L"immediate Space selects exact word", L"稀な通常語", session.DisplayText());
        ExpectEqual(L"deferred correction preserves Escape input", reading, session.Reading());
        if (page.size() > 8) page.resize(8);
        ExpectTrue(L"ranked page transfers to Space", session.BeginFromPreview(
            reading, converter, &learning, {}, page.front().text, page, L"nihongoo"));
        for (std::size_t index = 0; index < page.size(); ++index) {
            ExpectEqual(L"unchanged-first displayed page remains stable", page[index].text, session.ActiveCandidates()[index].text);
        }
        for (std::size_t step = 0; step < session.ActiveCandidates().size() &&
             session.DisplayText() != L"日本語"; ++step) (void)session.SelectCandidate(1);
        ExpectEqual(L"deferred correction remains selectable with Space", L"日本語", session.DisplayText());
        ExpectTrue(L"deferred correction is never learned as typo", !session.LearnSelectedCandidates());
        ExpectTrue(L"typo learning remains empty", learning.LearnedCount(reading, L"日本語") == 0);
        // A short displayed page can contain a repair before deferred exact
        // candidates are loaded. Space must keep those exact candidates ahead.
        if (repaired != page.end()) {
            const std::vector<commonime::ConversionCandidate> short_preview{ordinary.front(), *repaired};
            ExpectTrue(L"short mixed preview opens", session.BeginFromPreview(
                reading, converter, &learning, {}, ordinary.front().text, short_preview, L"nihongoo"));
            ExpectTrue(L"deferred unchanged candidates precede preview corrections", std::is_partitioned(
                session.ActiveCandidates().begin(), session.ActiveCandidates().end(), [](const auto& candidate) {
                    return !commonime::HasCandidateUiFlag(candidate.ui_flags, commonime::kCandidateUiCorrection);
                }));
            ExpectTrue(L"explicit preview correction can still be selected", session.BeginFromPreview(
                reading, converter, &learning, {}, repaired->text, short_preview, L"nihongoo"));
            ExpectEqual(L"explicit correction selection is honored", L"日本語", session.DisplayText());
        }
    }
    std::error_code error;
    std::filesystem::remove(path, error);
    ExpectTrue(L"mixed ranking learning test cleaned up", !error);
    const auto model = BuildLanguageModel({{L"日本語", 0}}, {{L"前文\x1f日本語", -10000}}, {});
    ExpectTrue(L"context ranking model loads", converter.ResetLanguageModel(model));
    correction = converter.CorrectRomaji(L"nihongoo");
    commonime::ConversionCandidate contextual{L"通常候補", 0};
    contextual.comparison_cost = 3000;
    ExpectEqual(L"ordinary wins without contextual support", contextual.text,
        converter.MergeCorrections(reading, {contextual}, correction).front().text);
    ExpectEqual(L"context cannot promote a repair above unchanged input", contextual.text,
        converter.MergeCorrections(reading, {contextual}, correction, L"前文").front().text);
    commonime::ConversionCandidate other{L"他語", *correction.front().comparison_cost - 500};
    other.ui_flags = commonime::kCandidateUiCorrection;
    correction.push_back(other);
    ExpectEqual(L"repair ranking still uses lexical evidence", L"他語",
        converter.MergeCorrections(reading, {contextual}, correction)[1].text);
    ExpectEqual(L"context still ranks repairs within their own group", L"日本語",
        converter.MergeCorrections(reading, {contextual}, correction, L"前文")[1].text);
    for (const auto mark : {L"。", L"！", L","}) {
        const std::wstring punctuated = std::wstring(reading) + mark;
        const auto full = converter.Convert(punctuated);
        const auto suggestions = converter.Suggest(punctuated, full, std::wstring(L"nihongoo") + mark);
        ExpectTrue(L"punctuated repairs follow all unchanged candidates", std::is_partitioned(
            suggestions.begin(), suggestions.end(), [](const auto& candidate) {
                return !commonime::HasCandidateUiFlag(candidate.ui_flags, commonime::kCandidateUiCorrection);
            }));
        auto duplicate = converter.Suggest(punctuated, {{std::wstring(L"日本語") + mark, 0}});
        const auto match = std::ranges::find(duplicate, std::wstring(L"日本語") + mark, &commonime::ConversionCandidate::text);
        ExpectTrue(L"unchanged surface owns metadata when a phrase repair duplicates it", match != duplicate.end() &&
            !commonime::HasCandidateUiFlag(match->ui_flags, commonime::kCandidateUiCorrection));
    }
}

void TestRomajiCorrectionRanking() {
    // Equal lexical costs isolate the keyboard evidence. The old uniform
    // replacement penalty would order these surfaces differently by text.
    const auto dictionary = BuildDictionary({
        {L"かごう", {{L"化合", 1000, 0, 1}}},
        {L"かろう", {{L"過労", 1000, 0, 1}}},
        {L"かとう", {{L"加糖", 1000, 0, 1}}},
        {L"かよう", {{L"火曜", 1000, 0, 1}}},
        {L"にほんご", {{L"日本語", 1000, 0, 1}}},
    });
    commonime::KanaKanjiConverter converter{dictionary};
    const auto ranked = converter.CorrectRomaji(L"kafou");
    ExpectTrue(L"only nearby QWERTY replacements are offered", ranked.size() == 3);
    if (ranked.size() == 3) {
        ExpectEqual(L"horizontal neighbor ranks first", L"化合", ranked[0].text);
        ExpectEqual(L"closer diagonal ranks second", L"過労", ranked[1].text);
        ExpectEqual(L"farther diagonal ranks third", L"加糖", ranked[2].text);
        ExpectTrue(L"distance weights reach candidate scores",
                   ranked[0].score < ranked[1].score && ranked[1].score < ranked[2].score);
    }
    const auto composer = Compose(L"kafou");
    const auto suggestions = converter.Suggest(composer.CurrentText(), {{L"元候補", 0}}, composer.CorrectionInput());
    std::vector<std::wstring> corrections;
    for (const auto& candidate : suggestions) {
        if (commonime::HasCandidateUiFlag(candidate.ui_flags, commonime::kCandidateUiCorrection)) {
            corrections.push_back(candidate.text);
        }
    }
    ExpectTrue(L"keyboard ranking survives suggestion merge", corrections.size() == 3);
    if (corrections.size() == 3) {
        ExpectEqual(L"merged horizontal correction first", L"化合", corrections[0]);
        ExpectEqual(L"merged close diagonal correction second", L"過労", corrections[1]);
        ExpectEqual(L"merged far diagonal correction third", L"加糖", corrections[2]);
    }
    const auto extra_letter = converter.CorrectRomaji(L"nihongao");
    ExpectTrue(L"ordinary extra-letter correction exists", extra_letter.size() == 1);
    for (const auto raw : {L"nnihongo", L"nihonggo", L"nihongoo"}) {
        const auto repeated = converter.CorrectRomaji(raw);
        ExpectTrue(L"repeat at start middle or end repairs Nihongo", repeated.size() == 1);
        if (repeated.size() == 1 && extra_letter.size() == 1) {
            ExpectEqual(L"repeat correction surface", L"日本語", repeated.front().text);
            ExpectTrue(L"double press more likely than unrelated extra letter",
                       repeated.front().score < extra_letter.front().score);
        }
    }
}

void TestRomajiCorrections() {
    const auto dictionary = BuildDictionary({
        {L"にほんご", {{L"日本語", 1000, 0, 1}, {L"日本語別", 2000, 0, 1}}},
        {L"にほん", {{L"日本", 1000, 0, 2}}},
        {L"とうきょう", {{L"東京", 1000, 0, 2}}},
        {L"ありがとう", {{L"ありがとう", 1000, 0, 10}}},
        {L"しごと", {{L"仕事", 1000, 0, 1}}},
        {L"ちから", {{L"力", 1000, 0, 1}}},
        {L"つくえ", {{L"机", 1000, 0, 1}}},
        {L"がっこう", {{L"学校", 1000, 0, 1}}},
        {L"しんよう", {{L"信用", 1000, 0, 1}}},
        {L"おおきい", {{L"大きい", 1000, 0, 10}}},
    });
    commonime::KanaKanjiConverter converter{dictionary};
    const auto contains = [](const auto& candidates, std::wstring_view target) {
        return std::ranges::find(candidates, target, &commonime::ConversionCandidate::text) != candidates.end();
    };
    for (const auto raw : {L"nihpngo", L"nihongoo", L"nihngo", L"NIHPNGO"}) {
        const auto candidates = converter.CorrectRomaji(raw);
        ExpectTrue(L"one romaji key repairs Nihongo", contains(candidates, L"日本語"));
    }
    ExpectTrue(L"romaji transposition repairs two kana", contains(converter.CorrectRomaji(L"toukyuo"), L"東京"));
    ExpectTrue(L"romaji missing vowel", contains(converter.CorrectRomaji(L"arigtou"), L"ありがとう"));
    ExpectTrue(L"two romaji errors are not accepted", !contains(converter.CorrectRomaji(L"nihpxgo"), L"日本語"));
    ExpectTrue(L"short raw input not corrected", converter.CorrectRomaji(L"nihp").empty());
    ExpectTrue(L"long raw input not corrected", converter.CorrectRomaji(std::wstring(65, L'a')).empty());
    ExpectTrue(L"mixed script input not corrected", converter.CorrectRomaji(L"にnihpngo").empty());
    ExpectTrue(L"punctuation not corrected", converter.CorrectRomaji(L"nihpngo.").empty());
    ExpectTrue(L"zero romaji limit", converter.CorrectRomaji(L"nihpngo", false, 0).empty());
    ExpectTrue(L"small romaji cache request", converter.CorrectRomaji(L"nihpngo", false, 1).size() == 1);
    ExpectTrue(L"full romaji cache retained", converter.CorrectRomaji(L"nihpngo").size() == 2);
    for (const auto raw : {L"nihong", L"nihon", L"nihonsh", L"nihonk"}) {
        ExpectTrue(L"unfinished syllable not automatically corrected", converter.CorrectRomaji(raw).empty());
        ExpectTrue(L"composer recognizes unfinished syllable", !Compose(raw).CanCorrectRomaji());
    }
    ExpectTrue(L"Space can repair missing final vowel", contains(converter.CorrectRomaji(L"nihong", true), L"日本語"));
    ExpectTrue(L"explicit finalization does not contaminate idle cache", converter.CorrectRomaji(L"nihong").empty());
    ExpectTrue(L"final n remains Japanese n", !contains(converter.CorrectRomaji(L"nihon", true), L"日本"));
    for (const auto raw : {L"shigoto", L"sigoto", L"chikara", L"tikara", L"tsukue", L"tukue",
                           L"gakkou", L"gaxtukou", L"shin'you", L"shinnyou", L"ookii"}) {
        const auto composer = Compose(raw);
        const auto variants = commonime::RomajiComposer::CorrectionReadings(raw, true);
        ExpectTrue(L"valid alternate spelling is not labeled correction",
                   !variants.contains(composer.FinalizedHiragana()));
        const auto ordinary = converter.Convert(composer.FinalizedHiragana());
        const auto suggestions = converter.Suggest(composer.FinalizedHiragana(), ordinary, composer.CorrectionInput(), true);
        ExpectEqual(L"correct input keeps original winner", ordinary.front().text, suggestions.front().text);
    }
    auto edited = Compose(L"shinka");
    ExpectTrue(L"editing after contextual n", edited.Pop());
    edited.Push(L'a');
    ExpectEqual(L"contextual n preserved after editing", L"しんあ", edited.CurrentText());
    ExpectEqual(L"correction input preserves n boundary", edited.CurrentText(), Compose(edited.CorrectionInput()).CurrentText());
    for (const auto& [reading, penalty] : commonime::RomajiComposer::CorrectionReadings(edited.CorrectionInput(), true)) {
        (void)penalty;
        ExpectTrue(L"correction never edits committed n", reading.find(L'ん') != std::wstring::npos);
    }
    const auto raw = L"nihpngo";
    const auto composer = Compose(raw);
    std::vector<commonime::ConversionCandidate> ordinary{{composer.CurrentText(), 0}};
    auto page = converter.Suggest(composer.CurrentText(), ordinary, composer.CorrectionInput());
    ExpectTrue(L"broken romaji automatically receives suggestions", contains(page, L"日本語"));
    ExpectEqual(L"broken romaji preserves unchanged input first", composer.CurrentText(), page.front().text);
    ExpectTrue(L"broken romaji keeps original input selectable", contains(page, composer.CurrentText()));
    const auto stale = converter.Suggest(L"べつのよみ", {{L"元候補", 0}}, composer.CorrectionInput());
    ExpectTrue(L"stale raw sequence rejected", !contains(stale, L"日本語"));
    ExpectTrue(L"combined kana and raw correction count capped",
        std::ranges::count_if(converter.Suggest(L"にほんごお", {{L"にほんごお", 0}}, L"nihongoo"), [](const auto& candidate) {
            return commonime::HasCandidateUiFlag(candidate.ui_flags, commonime::kCandidateUiCorrection);
        }) <= 4);
    const auto id = std::to_wstring(GetCurrentProcessId());
    const auto path = std::filesystem::temp_directory_path() / (L"CommonIME-RomajiTest-" + id + L".bin");
    {
        commonime::CandidateLearning learning{path, L"Local\\CommonIME.RomajiTest." + id};
        commonime::ConversionSession session;
        if (page.size() > 8) page.resize(8);
        ExpectTrue(L"romaji page survives Space", session.BeginFromPreview(
            composer.FinalizedHiragana(), converter, &learning, {}, page.front().text, page, composer.CorrectionInput()));
        for (std::size_t index = 0; index < page.size(); ++index) {
            ExpectEqual(L"romaji page order frozen", page[index].text, session.ActiveCandidates()[index].text);
            ExpectEqual(L"romaji corrected reading retained", page[index].corrected_reading,
                        session.ActiveCandidates()[index].corrected_reading);
        }
        const auto target = std::ranges::find(session.ActiveCandidates(), L"日本語", &commonime::ConversionCandidate::text);
        ExpectTrue(L"romaji target available for selection", target != session.ActiveCandidates().end());
        if (target != session.ActiveCandidates().end()) {
            ExpectTrue(L"romaji correction selected", session.SelectVisibleCandidate(
                static_cast<std::size_t>(target - session.ActiveCandidates().begin())));
            ExpectEqual(L"romaji commits surface only", L"日本語", session.DisplayText());
            ExpectEqual(L"romaji retains input for Escape", composer.FinalizedHiragana(), session.Reading());
            ExpectTrue(L"romaji typo is not learned", !session.LearnSelectedCandidates());
            ExpectTrue(L"romaji learning count remains zero", learning.LearnedCount(composer.FinalizedHiragana(), L"日本語") == 0);
        }
        ExpectTrue(L"immediate Space repairs romaji", session.BeginFromPreview(
            composer.FinalizedHiragana(), converter, nullptr, {}, {}, {}, composer.CorrectionInput()));
        ExpectTrue(L"immediate Space includes romaji target", contains(session.ActiveCandidates(), L"日本語"));
        ExpectTrue(L"optional Tab also repairs romaji", session.BeginPrediction(composer.FinalizedHiragana(), converter, nullptr, raw));
        ExpectTrue(L"Tab includes romaji target", contains(session.ActiveCandidates(), L"日本語"));
    }
    std::error_code error;
    std::filesystem::remove(path, error);
    ExpectTrue(L"romaji learning test cleaned up", !error);
    const auto model = BuildLanguageModel({{L"日本語", 10000}, {L"日本語別", -10000}}, {}, {});
    ExpectTrue(L"romaji model reload", converter.ResetLanguageModel(model));
    const auto reordered = converter.CorrectRomaji(raw);
    ExpectTrue(L"romaji candidates after model reload", !reordered.empty());
    if (!reordered.empty()) ExpectEqual(L"romaji model invalidates cache", L"日本語別", reordered.front().text);
    (void)converter.Reset({});
    ExpectTrue(L"dictionary reset invalidates romaji cache", converter.CorrectRomaji(raw).empty());
}

void TestRealMixedRanking(commonime::KanaKanjiConverter& converter) {
    for (const auto raw : {L"nihpngo.", L"nihongoo,", L"[nihpngo]", L"nihpngo!?"}) {
        const auto composer = Compose(raw);
        const auto reading = composer.CurrentText();
        const auto phrase = commonime::KanaKanjiConverter::SuggestionReading(reading);
        const auto offset = static_cast<std::size_t>(phrase.data() - reading.data());
        const auto expected = reading.substr(0, offset) + L"日本語" + reading.substr(offset + phrase.size());
        const auto page = converter.Suggest(reading, {{reading, 0}}, raw);
        const auto repaired = std::ranges::find(page, expected, &commonime::ConversionCandidate::text);
        ExpectTrue(L"punctuated romaji typo repair remains available", repaired != page.end());
        if (repaired != page.end()) ExpectEqual(L"punctuated repair metadata retains separators",
            reading.substr(0, offset) + L"にほんご" + reading.substr(offset + phrase.size()), repaired->corrected_reading);
        ExpectTrue(L"punctuated input stays ahead of inferred repairs", std::is_partitioned(
            page.begin(), page.end(), [](const auto& candidate) {
                return !commonime::HasCandidateUiFlag(candidate.ui_flags, commonime::kCandidateUiCorrection);
            }));
    }
    const std::wstring_view correct_inputs[]{
        L"nihongo", L"toukyou", L"arigatou", L"gakkou", L"shinnyou", L"ookii", L"nannido",
        L"ohayou", L"kon'nichiha", L"konbanha", L"sushi", L"ko-hi-", L"kyou",
        L"ashita", L"kinou", L"senmonka", L"jibun'noko", L"koukyoushi", L"shisanka",
        L"toshokan", L"shinbun", L"sekai", L"sensei", L"gakusei", L"shigoto", L"purojekuto",
        L"chikara", L"tsukue", L"ringo", L"budou", L"odaibakaihinkouen'eki",
        L"kyouhagakkouniiku", L"jishowohiku", L"gita-wohiku", L"toukyounisundeiru",
        L"watashi", L"watakushi", L"anata", L"kare", L"kanojo", L"min'na", L"hitobito",
        L"kodomo", L"otona", L"otoko", L"onna", L"kazoku", L"chichi", L"haha", L"ani",
        L"ane", L"otouto", L"imouto", L"kuni", L"machi", L"mura", L"ie", L"daigaku",
        L"byouin", L"eki", L"kouen", L"mise", L"kaisha", L"shain", L"shachou", L"kaigi",
        L"shiryou", L"keiyaku", L"kokyaku", L"uriage", L"seihin", L"gijutsu", L"kaihatsu",
        L"sekkei", L"shiken", L"hinshitsu", L"mondai", L"kaizen", L"mokuhyou", L"hon",
        L"kuruma", L"denwa", L"tegami", L"shashin", L"ongaku", L"eiga", L"ryouri", L"mizu",
        L"ocha", L"gohan", L"taberu", L"nomu", L"miru", L"kiku", L"hanasu", L"yomu",
        L"kaku", L"aruku", L"hashiru", L"neru", L"okiru", L"ureshii", L"tanoshii",
        L"kanashii", L"muzukashii", L"yasashii", L"atarashii", L"furui", L"seiji", L"keizai",
        L"shakai", L"bunka", L"kagaku", L"rekishi", L"bungaku", L"kyouiku", L"kenkyuu",
        L"jouhou", L"tekisetsusei", L"kanousei", L"hitsuyousei", L"juuyousei",
        L"puroguramu", L"puroguramingu", L"purodakuto", L"sofutouea", L"ha-douea",
        L"konpyu-ta", L"pasokon", L"suma-tofon", L"inta-netto", L"nettowa-ku", L"sa-ba-",
        L"kuraudo", L"burauza", L"de-tabe-su", L"apuri", L"fairu", L"foruda",
        L"daunro-do", L"insuto-ru", L"akaunto", L"pasuwa-do", L"sekyurithi", L"shisutemu",
        L"de-ta", L"tesuto", L"ko-do", L"ki-bo-do", L"mausu", L"disupurei", L"purinta",
        L"kamera", L"bideo", L"terebi", L"rajio", L"anime", L"ge-mu",
        L"ashitahaamegafuru", L"korekarakaigiwohajimeru", L"atarashiishisutemuwokaihatsusuru",
        L"purojekutonoshinchokuwokakuninsuru", L"mondainogen'inwochousasuru",
    };
    for (const auto raw : correct_inputs) {
        const auto composer = Compose(raw);
        const auto reading = composer.FinalizedHiragana();
        const auto ordinary = converter.Convert(reading);
        const auto merged = converter.Suggest(reading, ordinary, raw, true);
        if (ordinary.front().text != merged.front().text) {
            std::cerr << "Unexpected top correction: " << ToUtf8(raw) << " [" << ToUtf8(ordinary.front().text)
                      << ", " << ordinary.front().comparison_cost.value_or(ordinary.front().score)
                      << "] -> [" << ToUtf8(merged.front().text) << ", "
                      << merged.front().comparison_cost.value_or(merged.front().score) << "]\n";
        }
        ExpectEqual(L"real valid word or phrase keeps ordinary winner", ordinary.front().text, merged.front().text);
        ExpectTrue(L"real corrections follow every unchanged candidate", std::is_partitioned(
            merged.begin(), merged.end(), [](const auto& candidate) {
                return !commonime::HasCandidateUiFlag(candidate.ui_flags, commonime::kCandidateUiCorrection);
            }));
    }
    const std::pair<std::wstring_view, std::wstring_view> expected_valid_winners[]{
        {L"purojekuto", L"プロジェクト"},
        {L"tekisetsusei", L"適切性"},
        {L"kanousei", L"可能性"},
        {L"hitsuyousei", L"必要性"},
        {L"juuyousei", L"重要性"},
        {L"nannido", L"難易度"},
    };
    for (const auto& [raw, expected] : expected_valid_winners) {
        const auto composer = Compose(raw);
        const auto reading = composer.FinalizedHiragana();
        const auto merged = converter.Suggest(reading, converter.Convert(reading), raw, true);
        if (merged.front().text != expected) {
            std::cerr << "Unexpected representative winner: " << ToUtf8(raw) << "; got";
            for (std::size_t index = 0; index < (std::min)(merged.size(), std::size_t{8}); ++index) {
                std::cerr << " [" << ToUtf8(merged[index].text) << ", " << merged[index].score
                          << ", " << merged[index].comparison_cost.value_or(merged[index].score) << "]";
            }
            const auto expected_candidate =
                std::ranges::find(merged, expected, &commonime::ConversionCandidate::text);
            if (expected_candidate == merged.end()) {
                std::cerr << " expected=absent";
            } else {
                std::cerr << " expected-index=" << (expected_candidate - merged.begin())
                          << " score=" << expected_candidate->score
                          << " comparison="
                          << expected_candidate->comparison_cost.value_or(expected_candidate->score);
            }
            std::cerr << '\n';
        }
        ExpectEqual(L"representative valid input has appropriate winner", expected, merged.front().text);
    }
    for (const auto raw : {L"nihpngo", L"nihongoo"}) {
        const auto composer = Compose(raw);
        const auto ordinary = converter.Convert(composer.CurrentText());
        const auto page = converter.Suggest(composer.CurrentText(), ordinary, raw);
        ExpectEqual(L"even likely typos keep the unchanged winner", ordinary.front().text, page.front().text);
        const auto repaired = std::ranges::find(page, L"日本語", &commonime::ConversionCandidate::text);
        ExpectTrue(L"likely repair remains available after unchanged candidates", repaired != page.end() && repaired != page.begin());
    }
    for (const bool delayed : {false, true}) {
        const auto ordinary = converter.Convert(L"なんいど");
        auto preview = delayed ? converter.Suggest(L"なんいど", ordinary, L"nannido") :
            std::vector<commonime::ConversionCandidate>{};
        if (preview.size() > 8) preview.resize(8);
        commonime::ConversionSession session;
        ExpectTrue(L"difficulty conversion starts", session.BeginFromPreview(L"なんいど", converter,
            nullptr, {}, ordinary.front().text, preview, L"nannido"));
        ExpectEqual(L"difficulty beats inferred shorter word on first Space", L"難易度", session.DisplayText());
        ExpectTrue(L"difficulty corrections remain behind all unchanged readings", std::is_partitioned(
            session.ActiveCandidates().begin(), session.ActiveCandidates().end(), [](const auto& candidate) {
                return !commonime::HasCandidateUiFlag(candidate.ui_flags, commonime::kCandidateUiCorrection);
            }));
        for (const int adjustment : {-1, 1}) {
            ExpectTrue(L"difficulty segment boundary can be adjusted", session.AdjustActiveBoundary(adjustment));
            ExpectTrue(L"resized segment keeps corrections behind unchanged candidates", std::is_partitioned(
                session.ActiveCandidates().begin(), session.ActiveCandidates().end(), [](const auto& candidate) {
                    return !commonime::HasCandidateUiFlag(candidate.ui_flags, commonime::kCandidateUiCorrection);
                }));
        }
        ExpectTrue(L"segmented conversion starts", session.Begin(L"なんいど", converter));
        ExpectTrue(L"segment corrections cannot outrank exact readings", std::is_partitioned(
            session.ActiveCandidates().begin(), session.ActiveCandidates().end(), [](const auto& candidate) {
                return !commonime::HasCandidateUiFlag(candidate.ui_flags, commonime::kCandidateUiCorrection);
            }));
    }
    std::wcout << L"Mixed ranking: " << std::size(correct_inputs)
               << L" valid inputs, " << std::size(expected_valid_winners)
               << L" expected winners, and 2 deferred typo repairs checked\n";
}

void TestRealRomajiCorrections(commonime::KanaKanjiConverter& converter) {
    const std::pair<std::wstring_view, std::wstring_view> cases[] = {
        {L"nihpngo", L"日本語"}, {L"toukyuo", L"東京"}, {L"arigtou", L"ありがとう"},
        {L"nihongoo", L"日本語"}, {L"taniokadaifo", L"谷岡大后"},
    };
    double maximum_ms = 0;
    for (const auto& [raw, target] : cases) {
        const auto composer = Compose(raw);
        const auto start = std::chrono::steady_clock::now();
        const auto corrected = converter.CorrectRomaji(raw);
        maximum_ms = (std::max)(maximum_ms, std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - start).count());
        const auto found = std::ranges::find(corrected, target, &commonime::ConversionCandidate::text);
        if (found == corrected.end()) {
            std::cerr << "Romaji correction miss: " << ToUtf8(raw) << " -> " << ToUtf8(target) << "; got";
            for (const auto& candidate : corrected) std::cerr << " [" << ToUtf8(candidate.text) << ", " << candidate.score << "]";
            std::cerr << '\n';
        }
        ExpectTrue(L"real romaji correction target found", found != corrected.end());
        const auto ordinary = converter.Convert(composer.CurrentText());
        auto page = converter.Suggest(composer.CurrentText(), ordinary, composer.CorrectionInput());
        ExpectTrue(L"real romaji target remains selectable",
            std::ranges::find(page, target, &commonime::ConversionCandidate::text) != page.end());
        commonime::ConversionSession session;
        ExpectTrue(L"real romaji preview enters Space", session.BeginFromPreview(
            composer.FinalizedHiragana(), converter, nullptr, {}, page.front().text, page, composer.CorrectionInput()));
        ExpectEqual(L"real romaji preserves first displayed candidate", page.front().text, session.DisplayText());
        ExpectTrue(L"real immediate Space starts", session.BeginFromPreview(
            composer.FinalizedHiragana(), converter, nullptr, {}, {}, {}, composer.CorrectionInput()));
        const auto& candidates = session.ActiveCandidates();
        const auto immediate = std::ranges::find(candidates, target, &commonime::ConversionCandidate::text);
        ExpectTrue(L"real immediate Space target remains selectable", immediate != candidates.end());
    }
    std::wcout << L"Romaji correction (5 uncached queries): max " << maximum_ms << L" ms\n";
}

void TestRealSuggestions(commonime::KanaKanjiConverter& converter) {
    const auto contains = [](const auto& candidates, std::wstring_view text) {
        return std::ranges::find(candidates, text, &commonime::ConversionCandidate::text) != candidates.end();
    };
    commonime::ConversionSession session;
    ExpectTrue(L"real name prefix opens", session.BeginPrediction(L"おだいばかいひん", converter));
    ExpectTrue(L"real name prefix reachable", contains(session.ActiveCandidates(), L"お台場海浜公園駅"));
    const std::pair<std::wstring_view, std::wstring_view> cases[] = {
        {L"とうきょお", L"東京"},
        {L"たにおかだいこ", L"谷岡大后"},
        {L"おだいばかいひんこうえんえ", L"お台場海浜公園駅"},
        {L"おだいばかいひんこうえんえきき", L"お台場海浜公園駅"},
        {L"おだいばかひいんこうえんえき", L"お台場海浜公園駅"},
    };
    double total_ms = 0;
    double maximum_ms = 0;
    for (const auto& [reading, surface] : cases) {
        const auto start = std::chrono::steady_clock::now();
        const auto candidates = converter.Correct(reading);
        const double elapsed = std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - start).count();
        total_ms += elapsed;
        maximum_ms = (std::max)(maximum_ms, elapsed);
        if (!contains(candidates, surface)) {
            std::cerr << "Correction miss: " << ToUtf8(reading) << " -> " << ToUtf8(surface) << "; got";
            for (const auto& candidate : candidates) {
                std::cerr << " [" << ToUtf8(candidate.text) << ", "
                          << ToUtf8(candidate.corrected_reading) << ", " << candidate.score << "]";
            }
            std::cerr << '\n';
        }
        ExpectTrue(L"real typo target reachable", contains(candidates, surface));
        ExpectTrue(L"real correction count bounded", candidates.size() <= 4);
        const auto preview = converter.Convert(reading);
        ExpectTrue(L"real typo Space path", session.BeginFromPreview(
            std::wstring(reading), converter, nullptr, {}, preview.front().text));
        const auto ranked = converter.Suggest(reading, preview);
        ExpectEqual(L"real immediate Space uses mixed ranking", ranked.front().text, session.DisplayText());
        ExpectTrue(L"real typo reachable through Space", contains(session.ActiveCandidates(), surface));
        ExpectTrue(L"real typo Tab path", session.BeginPrediction(std::wstring(reading), converter));
        ExpectTrue(L"real typo reachable through Tab", contains(session.ActiveCandidates(), surface));
    }
    std::wcout << L"Correction lookup (5 queries): total " << total_ms
               << L" ms, max " << maximum_ms << L" ms\n";
}

// A word assembled from segments (ひだか|や → 日高 + 屋) is learned for the
// whole reading, as the Android port does for its leading-part candidates.
void TestRealAssembledWordLearning(commonime::KanaKanjiConverter& converter) {
    const std::wstring id = std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64());
    const auto folder = std::filesystem::temp_directory_path() / (L"CommonIME-Assembled-" + id);
    std::filesystem::create_directories(folder);
    const std::wstring reading = L"ひだかや";
    {
        commonime::CandidateLearning learning{folder / L"learning.bin", L"Local\\CommonIME.Assembled." + id};
        commonime::ConversionSession session;
        ExpectTrue(L"assembled reading begins", session.Begin(reading, converter, &learning));
        ExpectTrue(L"assembled reading is not offered whole",
                   std::ranges::none_of(session.ActiveCandidates(), [](const auto& candidate) {
                       return candidate.text == L"日高屋";
                   }));
        // Shrink the first segment to ひだか, then choose 屋 for や.
        while (session.SegmentCount() < 2 || session.ActiveReading() != L"ひだか") {
            if (!session.AdjustActiveBoundary(-1)) break;
        }
        ExpectEqual(L"shrunken segment reading", L"ひだか", session.ActiveReading());
        ExpectEqual(L"shrunken segment converts the place name", L"日高",
                    session.ActiveCandidates().front().text);
        ExpectTrue(L"moves to the remaining segment", session.MoveActiveSegment(1));
        for (int step = 0; step < 48 && !session.DisplayText().ends_with(L"屋"); ++step) {
            session.SelectCandidate(1);
        }
        ExpectEqual(L"assembled display", L"日高屋", session.DisplayText());
        ExpectTrue(L"assembled word is learned", session.LearnSelectedCandidates());
        ExpectTrue(L"whole reading is learned without context",
                   learning.ExplicitCountCached(reading, L"日高屋", {}) == 1);

        commonime::ConversionSession again;
        ExpectTrue(L"learned reading begins", again.Begin(reading, converter, &learning));
        ExpectEqual(L"learned assembled word is first", L"日高屋", again.DisplayText());
        ExpectTrue(L"learned reading begins after context",
                   again.Begin(reading, converter, &learning, L"昨日は"));
        ExpectEqual(L"learned assembled word stays first after context", L"日高屋", again.DisplayText());
        auto preview = converter.Convert(reading);
        learning.ReorderCached(reading, preview);
        ExpectEqual(L"preview offers the learned word first", L"日高屋", preview.front().text);
        ExpectTrue(L"preview Space keeps it", again.BeginFromPreview(
            reading, converter, &learning, {}, preview.front().text, preview));
        ExpectEqual(L"preview Space display", L"日高屋", again.DisplayText());

        // Choosing within the existing segments is not word assembly.
        commonime::ConversionSession sentence;
        ExpectTrue(L"two-segment sentence begins", sentence.Begin(L"えきにいく", converter, &learning));
        ExpectTrue(L"two-segment sentence", sentence.SegmentCount() == 2);
        sentence.MoveActiveSegment(1);
        sentence.SelectCandidate(1);
        const std::wstring chosen = sentence.DisplayText();
        sentence.LearnSelectedCandidates();
        ExpectTrue(L"unadjusted segments do not learn the whole reading",
                   learning.ExplicitCountCached(L"えきにいく", chosen, {}) == 0);

        learning.SetLearningEnabled(false);
        commonime::ConversionSession disabled;
        disabled.Begin(L"ひだかやに", converter, &learning);
        while (disabled.ActiveReading() != L"ひだか" && disabled.AdjustActiveBoundary(-1)) {}
        disabled.LearnSelectedCandidates();
        ExpectTrue(L"disabled learning stores no assembled word",
                   learning.ExplicitCountCached(L"ひだかやに", disabled.DisplayText(), {}) == 0);
    }
    std::error_code ignored;
    std::filesystem::remove_all(folder, ignored);
}

// Regressions found by the AJIMEE-Bench/Wikipedia benchmark (2026-10-23).
void TestRealPunctuatedInput(commonime::KanaKanjiConverter& converter) {
    const auto tiles = [](std::wstring_view reading, const auto& segments) {
        std::size_t covered = 0;
        for (const auto& segment : segments) {
            if (segment.start != covered || segment.length == 0) return false;
            covered += segment.length;
        }
        return covered == reading.size();
    };
    for (const std::wstring_view reading : {
             L"た。」とこじんてきなかんそうをのこしたが、あいんしゅたいんは",
             L"あり（こうじゅつ）、すもうべやのかず",
             L"「きみのなは」をみた"}) {
        ExpectTrue(L"punctuated segments tile the reading",
                   tiles(reading, converter.SegmentReading(reading)));
    }

    // A clause that cannot be analyzed must not be replaced by the following 、.
    commonime::ConversionSession full;
    ExpectTrue(L"bracketed sentence begins", full.Begin(
        L"た。」とこじんてきなかんそうをのこしたが、あいんしゅたいんは", converter));
    ExpectTrue(L"bracketed clause stays visible",
               full.DisplayText().find(L"」と個人的な") != std::wstring::npos);
    ExpectTrue(L"clause after bracket stays visible",
               full.DisplayText().find(L"アインシュタインは") != std::wstring::npos);
    ExpectTrue(L"middle dot splits analyzable words", full.Begin(L"ひがしにほん・にしにほん", converter));
    ExpectEqual(L"middle dot conversion", L"東日本・西日本", full.DisplayText());

    // The first Space on a punctuated preview converts the prefix as well.
    const std::wstring reading = L"かけいをたすけるため、りょうしゅのいえにほうこうし";
    auto preview = converter.Suggest(reading, converter.Convert(reading));
    ExpectTrue(L"punctuated preview exists", !preview.empty());
    commonime::ConversionSession space;
    ExpectTrue(L"punctuated Space begins", space.BeginFromPreview(
        reading, converter, nullptr, {}, preview.front().text, preview));
    ExpectTrue(L"punctuated Space converts the prefix",
               space.DisplayText().starts_with(L"家計を助けるため、"));

    // A reading that continues committed text may start with a particle.
    ExpectEqual(L"particle after quotation context", L"を見た",
                converter.Convert(L"をみた", L"「君の名は」").front().text);
    ExpectEqual(L"particle after word context", L"に変更",
                converter.Convert(L"にへんこう", L"名字を夫の姓").front().text);
    ExpectEqual(L"content word after context", L"晴れ",
                converter.Convert(L"はれ", L"今日").front().text);
    ExpectTrue(L"particle after closing bracket begins", full.Begin(L"「きみのなは」をみた", converter));
    ExpectEqual(L"particle after closing bracket", L"「君の名は」を見た", full.DisplayText());
    for (const auto& candidate : converter.Convert(L"こと")) {
        ExpectTrue(L"ligature kana is not a candidate", candidate.text.find(L'ヿ') == std::wstring::npos);
    }

    // A long surface whose reading cannot spell it (Wikidata gives よしの for
    // 鹿児島市立吉野小学校) must not be a candidate; genuine jukujikun stay.
    const auto yoshinoya = converter.Convert(L"よしのや", {}, 48, 32);
    ExpectTrue(L"partial-reading school name is not a candidate",
               std::ranges::none_of(yoshinoya, [](const auto& candidate) {
                   return candidate.text.find(L"小学校") != std::wstring::npos;
               }));
    ExpectTrue(L"partial-reading name is not predicted",
               std::ranges::none_of(converter.PredictProperNames(L"よしの"), [](const auto& candidate) {
                   return candidate.text.find(L"小学校") != std::wstring::npos;
               }));
    const auto hatoko = converter.Convert(L"はとこ");
    ExpectTrue(L"all-kanji jukujikun keeps its slack",
               hatoko.size() >= 2 &&
               (hatoko[0].text == L"再従兄弟" || hatoko[1].text == L"再従兄弟"));
}

}  // namespace

int wmain(int argument_count, wchar_t** arguments) {
    {
        using commonime::ConversionCandidate;
        using commonime::KanaKanjiConverter;
        std::vector<ConversionCandidate> candidates{{L"今日", 0}, {L"京", 0}, {L"教", 0}};
        KanaKanjiConverter::PromoteLiteralKatakana(L"きょう", candidates);
        ExpectEqual(L"literal katakana leaves first intact", L"今日", candidates[0].text);
        ExpectEqual(L"literal katakana leaves second intact", L"京", candidates[1].text);
        ExpectEqual(L"literal katakana is third", L"キョウ", candidates[2].text);
        KanaKanjiConverter::PromoteLiteralKatakana(L"きょう", candidates);
        ExpectTrue(L"literal katakana does not duplicate", candidates.size() == 4);
        candidates = {{L"今日", 0}, {L"京", 0}, {L"教", 0}, {L"キョウ", 0}};
        candidates.back().ui_flags = commonime::kCandidateUiLearned;
        KanaKanjiConverter::PromoteLiteralKatakana(L"きょう", candidates);
        ExpectEqual(L"existing katakana promoted", L"キョウ", candidates[2].text);
        ExpectTrue(L"promoted candidate retains learning", candidates[2].ui_flags == commonime::kCandidateUiLearned);
        candidates = {{L"キョウ", 0}, {L"今日", 0}};
        KanaKanjiConverter::PromoteLiteralKatakana(L"きょう", candidates);
        ExpectEqual(L"first katakana stays first", L"キョウ", candidates.front().text);
        candidates = {{L"今日", 0}, {L"キョウ", 0}};
        KanaKanjiConverter::PromoteLiteralKatakana(L"きょう", candidates);
        ExpectTrue(L"second katakana stays second", candidates.size() == 2 && candidates[1].text == L"キョウ");
        candidates = {{L"きょう。", 0}};
        KanaKanjiConverter::PromoteLiteralKatakana(L"きょう。", candidates);
        ExpectEqual(L"literal punctuation preserved", L"キョウ。", candidates[1].text);
        candidates = {{L"こーひー", 0}};
        KanaKanjiConverter::PromoteLiteralKatakana(L"こーひー", candidates);
        ExpectEqual(L"literal prolonged sound preserved", L"コーヒー", candidates[1].text);
        candidates = {{L"きょk", 0}};
        KanaKanjiConverter::PromoteLiteralKatakana(L"きょk", candidates);
        ExpectTrue(L"pending romaji is not promoted", candidates.size() == 1);
        candidates = {{L"一", 0}, {L"二", 0}, {L"三", 0}, {L"四", 0},
                      {L"五", 0}, {L"六", 0}, {L"七", 0}, {L"予測", 0}};
        candidates.back().ui_flags = commonime::kCandidateUiPrediction;
        KanaKanjiConverter::PromoteLiteralKatakana(L"きょう", candidates);
        ExpectEqual(L"shortcut is third with reserved prediction", L"キョウ", candidates[2].text);
        ExpectEqual(L"reserved prediction remains on first page", L"予測", candidates[7].text);
        ExpectEqual(L"ordinary candidate remains reachable", L"七", candidates[8].text);
    }
    if (argument_count == 4 && std::wstring_view(arguments[3]) == L"--reranker-server") {
        return RunRerankerServer(arguments[1], arguments[2]);
    }
    if (argument_count == 5 && std::wstring_view(arguments[4]) == L"--reranker-server") {
        return RunRerankerServer(arguments[1], arguments[2], arguments[3]);
    }
    if (argument_count == 6 && std::wstring_view(arguments[5]) == L"--reranker-server") {
        return RunRerankerServer(arguments[1], arguments[2], arguments[3], arguments[4]);
    }
    if ((argument_count == 7 || argument_count == 8) && std::wstring_view(arguments[5]) == L"--timing") {
        return RunTimingAudit(arguments[1], arguments[2], arguments[3], arguments[4], arguments[6],
                              argument_count == 8 && std::wstring_view(arguments[7]) == L"--verify");
    }
    if (argument_count == 6 && std::wstring_view(arguments[5]) == L"--session-server") {
        return RunSessionServer(arguments[1], arguments[2], arguments[3], arguments[4]);
    }
    if (argument_count >= 4 && argument_count <= 6 &&
        std::wstring_view(arguments[argument_count - 1]) == L"--initial-server") {
        return RunRerankerServer(arguments[1], arguments[2],
            argument_count >= 5 ? std::filesystem::path(arguments[3]) : std::filesystem::path{},
            argument_count >= 6 ? std::filesystem::path(arguments[4]) : std::filesystem::path{}, true);
    }
    TestPhraseLanguageModel();
    TestSuggestions();
    TestCorrectedPredictions();
    TestInputSuggestionTimer();
    TestInputCandidateLayout();
    TestInvalidSplitReranking();
    TestUserSettings();
    TestLiveConversionSession();
    TestMixedCorrectionRanking();
    TestRomajiCorrectionRanking();
    TestRomajiCorrections();
    {
        constexpr RECT work_area{0, 0, 1920, 1080};
        constexpr SIZE candidate_size{400, 500};
        const POINT below = commonime::tsf::CalculateCandidateWindowOrigin(
            RECT{100, 200, 300, 230}, candidate_size, work_area, 4);
        ExpectTrue(
            L"candidate window prefers below without covering composition",
            below.x == 100 && below.y == 234);
        const POINT above = commonime::tsf::CalculateCandidateWindowOrigin(
            RECT{100, 900, 300, 930}, candidate_size, work_area, 4);
        ExpectTrue(
            L"candidate window above ends before composition top",
            above.x == 100 && above.y == 396 &&
                above.y + candidate_size.cy < 900);
        const POINT right_clamped = commonime::tsf::CalculateCandidateWindowOrigin(
            RECT{1800, 200, 1850, 230}, candidate_size, work_area, 4);
        ExpectTrue(
            L"candidate window stays inside right work-area edge",
            right_clamped.x == 1520);

        const auto sticky_above = commonime::tsf::CalculateCandidateWindowPlacement(
            RECT{100, 560, 300, 590}, candidate_size, work_area, 4, true);
        ExpectTrue(
            L"candidate window preserves above placement when it still fits",
            sticky_above.placed_above && sticky_above.origin.y == 56);
        ExpectTrue(
            L"candidate window width resists minor shrink jitter and shrinks on large drop",
            commonime::tsf::StabilizeCandidateWindowWidth(360, 0, 228, 680, 140) == 360 &&
                commonime::tsf::StabilizeCandidateWindowWidth(280, 360, 228, 680, 140) == 360 &&
                commonime::tsf::StabilizeCandidateWindowWidth(420, 360, 228, 680, 140) == 420 &&
                commonime::tsf::StabilizeCandidateWindowWidth(230, 420, 228, 680, 140) == 230);
        ExpectTrue(
            L"theme accent normalization keeps contrast in light and dark modes",
            commonime::tsf::ColorLuminance(
                commonime::tsf::NormalizeAccentColor(RGB(255, 240, 60), false)) <= 145 &&
                commonime::tsf::ColorLuminance(
                    commonime::tsf::NormalizeAccentColor(RGB(20, 30, 90), true)) >= 145);

        const POINT indicator_normal = commonime::tsf::CalculateModeIndicatorOrigin(
            POINT{200, 300}, 66, work_area, 9);
        ExpectTrue(
            L"mode indicator places below-right of anchor with scaled offset",
            indicator_normal.x == 209 && indicator_normal.y == 309);
        const POINT indicator_clamped = commonime::tsf::CalculateModeIndicatorOrigin(
            POINT{1910, 1070}, 66, work_area, 9);
        ExpectTrue(
            L"mode indicator clamps inside work area on high DPI",
            indicator_clamped.x == 1854 && indicator_clamped.y == 1014);
        ExpectTrue(
            L"mode indicator fade starts full, eases monotonically, and reaches zero",
            commonime::tsf::CalculateModeIndicatorFadeAlpha(242, 0, 180) == 242 &&
                commonime::tsf::CalculateModeIndicatorFadeAlpha(242, 90, 180) < 242 &&
                commonime::tsf::CalculateModeIndicatorFadeAlpha(242, 90, 180) > 0 &&
                commonime::tsf::CalculateModeIndicatorFadeAlpha(242, 180, 180) == 0 &&
                commonime::tsf::CalculateModeIndicatorFadeAlpha(242, 300, 180) == 0);
    }
    ExpectEqual(L"basic", L"にほんご", Compose(L"nihongo").CurrentText());
    ExpectEqual(L"double consonant", L"がっこう", Compose(L"gakkou").CurrentText());
    ExpectEqual(L"digraph", L"しゃしん", Compose(L"shashin").FinalizedHiragana());
    ExpectEqual(L"n before consonant", L"かんじ", Compose(L"kanji").CurrentText());
    ExpectEqual(L"double n before vowel", L"んあ", Compose(L"nna").CurrentText());
    ExpectEqual(L"double n before i", L"たんい", Compose(L"tanni").CurrentText());
    ExpectEqual(L"double n before y", L"ほんやく", Compose(L"honnyaku").CurrentText());
    ExpectEqual(L"triple n before vowel", L"んな", Compose(L"nnna").CurrentText());
    ExpectEqual(L"pending n", L"n", Compose(L"n").CurrentText());
    ExpectEqual(L"final n", L"ん", Compose(L"n").FinalizedHiragana());
    ExpectEqual(L"apostrophe n", L"んあ", Compose(L"n'a").CurrentText());
    ExpectEqual(L"small tsu", L"って", Compose(L"tte").CurrentText());
    ExpectEqual(L"extended sound", L"ヴぁいおりん", Compose(L"vaiorin").FinalizedHiragana());
    ExpectEqual(L"punctuation", L"こんにちは。", Compose(L"konnnichiha.").CurrentText());
    ExpectEqual(L"shifted question mark", L"なに？", Compose(L"nani?").CurrentText());
    ExpectEqual(L"shifted exclamation mark", L"はい！", Compose(L"hai!").CurrentText());
    ExpectEqual(L"shifted fullwidth tilde", L"～", Compose(L"~").CurrentText());
    ExpectEqual(
        L"all shifted symbols become fullwidth",
        L"！＂＃＄％＆＇（）＝～｜｀｛＋＊｝＜＞？＿：＠＾",
        Compose(L"!\"#$%&'()=~|`{+*}<>?_:@^").CurrentText());

    auto editable = Compose(L"nihong");
    editable.Pop();
    ExpectEqual(L"backspace raw unit", L"にほん", editable.FinalizedHiragana());

    auto kana_editable = Compose(L"aka");
    kana_editable.Pop();
    ExpectEqual(L"backspace kana unit", L"あ", kana_editable.CurrentText());

    auto pending_editable = Compose(L"ak");
    pending_editable.Pop();
    ExpectEqual(L"backspace pending romaji", L"あ", pending_editable.CurrentText());

    auto syllabic_n_editable = Compose(L"kanji");
    syllabic_n_editable.Pop();
    ExpectEqual(L"backspace preserves syllabic n", L"かん", syllabic_n_editable.CurrentText());
    auto double_n_vowel_editable = Compose(L"tanni");
    double_n_vowel_editable.Pop();
    ExpectEqual(
        L"backspace removes vowel after double n",
        L"たん",
        double_n_vowel_editable.CurrentText());

    auto digraph_editable = Compose(L"kya");
    digraph_editable.Pop();
    ExpectTrue(L"backspace removes digraph unit", digraph_editable.Empty());

    auto tilde_editable = Compose(L"~");
    tilde_editable.Pop();
    ExpectTrue(L"backspace removes fullwidth tilde unit", tilde_editable.Empty());

    ExpectEqual(L"katakana", L"ニホンゴ", commonime::RomajiComposer::ToKatakana(L"にほんご"));
    ExpectEqual(L"halfwidth katakana", L"ﾆﾎﾝｺﾞ", commonime::RomajiComposer::ToHalfwidthKatakana(L"にほんご"));
    ExpectEqual(L"fullwidth latin", L"ｎｉｈｏｎｇｏ", commonime::RomajiComposer::ToFullwidthLatin(L"nihongo"));

    const std::vector<std::byte> dictionary = BuildDictionary({
        {L"いく", {{L"幾", 8500, 0, 1}, {L"行く", 10000, 0, 3}}},
        {L"えき", {{L"駅", 3000, 0, 1}}},
        {L"かく", {{L"描く", 3000, 0, 3}, {L"書く", 3000, 0, 3}}},
        {L"かみ", {{L"神", 3000, 0, 1}, {L"紙", 3000, 0, 1}}},
        {L"きょう", {{L"今日", 2000, 0, 1}, {L"京", 5000, 0, 1}}},
        {L"ご", {{L"御", 1000, 0x01, 8}, {L"語", 2000, 0, 1}, {L"五", 6000, 0, 1}}},
        {L"に", {{L"に", 1000, 0x04, 6}}},
        {L"にほん", {{L"日本", 3000, 0, 1}}},
        {L"とうきょう", {{L"東境", 3000, 0, 1}, {L"東京", 8000, 0, 2}}},
        {L"は", {{L"は", 1000, 0x04, 6}, {L"葉", 5000, 0, 1}}},
    });
    commonime::KanaKanjiConverter converter{std::span<const std::byte>(dictionary)};
    ExpectTrue(L"dictionary ready", converter.IsReady());
    ExpectTrue(L"legacy dictionary has no connection costs", !converter.HasConnectionCosts());

    for (const auto& [reading, symbol] : std::vector<std::pair<std::wstring, std::wstring>>{
             {L"やじるし", L"→"}, {L"みぎ", L"→"}, {L"ひだり", L"←"},
             {L"うえ", L"↑"}, {L"した", L"↓"}, {L"ひがし", L"→"},
             {L"にし", L"←"}, {L"きた", L"↑"}, {L"みなみ", L"↓"},
             {L"みぎうえ", L"↗"}, {L"ひだりうえ", L"↖"},
             {L"みぎした", L"↘"}, {L"ひだりした", L"↙"},
             {L"ほくとう", L"↗"}, {L"なんとう", L"↘"},
             {L"ほくせい", L"↖"}, {L"なんせい", L"↙"},
             {L"さゆう", L"↔"}, {L"じょうげ", L"↕"},
             {L"みぎやじるし", L"→"}, {L"ひだりやじるし", L"←"},
             {L"うえやじるし", L"↑"}, {L"したやじるし", L"↓"}}) {
        const auto arrows = converter.Convert(reading);
        const auto found = std::ranges::find(arrows, symbol, &commonime::ConversionCandidate::text);
        ExpectTrue(L"direction symbol reachable on first page", found != arrows.end() &&
            found - arrows.begin() < 8 && (found->ui_flags & commonime::kCandidateUiSymbol));
        ExpectTrue(L"arrow preserves ordinary winner", !arrows.empty() &&
            !(arrows.front().ui_flags & commonime::kCandidateUiSymbol));
        ExpectTrue(L"arrow is not duplicated", std::ranges::count(arrows, symbol,
            &commonime::ConversionCandidate::text) == 1);
    }
    const auto direction_sentence = converter.Convert(L"みぎにいく");
    ExpectTrue(L"direction prefix does not replace sentence with arrow",
        std::ranges::none_of(direction_sentence, [](const auto& c) {
            return (c.ui_flags & commonime::kCandidateUiSymbol) != 0;
        }));

    const auto opening_quote_candidates = converter.Convert(L"「");
    const auto closing_quote_candidates = converter.Convert(L"」");
    const auto paired_quote_candidates = converter.Convert(L"「」");
    ExpectTrue(
        L"opening quote variants are available",
        opening_quote_candidates.size() == 12 &&
            opening_quote_candidates.front().text == L"「" &&
            std::ranges::any_of(
                opening_quote_candidates,
                [](const commonime::ConversionCandidate& candidate) {
                    return candidate.text == L"『";
                }));
    ExpectTrue(
        L"closing quote variants correspond to opening variants",
        closing_quote_candidates.size() == opening_quote_candidates.size() &&
            closing_quote_candidates.front().text == L"」" &&
            closing_quote_candidates[1].text == L"』");
    ExpectTrue(
        L"paired quote variants keep matching opening and closing symbols",
        paired_quote_candidates.size() == opening_quote_candidates.size() &&
            paired_quote_candidates.front().text == L"「」" &&
            paired_quote_candidates[1].text == L"『』" &&
            paired_quote_candidates[2].text == L"【】" &&
            paired_quote_candidates.back().text == L"〝〟");
    ExpectTrue(
        L"quote candidates carry symbol UI metadata",
        std::ranges::all_of(
            opening_quote_candidates,
            [](const commonime::ConversionCandidate& candidate) {
                return commonime::HasCandidateUiFlag(
                    candidate.ui_flags, commonime::kCandidateUiSymbol);
            }) &&
            std::ranges::all_of(
                paired_quote_candidates,
                [](const commonime::ConversionCandidate& candidate) {
                    return commonime::HasCandidateUiFlag(
                        candidate.ui_flags, commonime::kCandidateUiSymbol);
                }));

    std::array<std::int16_t, commonime::kRerankerFeatureCount> reverse_word_weights{};
    reverse_word_weights[0] = -256;
    commonime::KanaKanjiConverter reranked_converter{
        std::span<const std::byte>(dictionary)};
    const auto reranker_fixture = BuildReranker(reverse_word_weights);
    ExpectTrue(
        L"linear reranker loads",
        reranked_converter.ResetReranker(std::span<const std::byte>(reranker_fixture)));
    ExpectTrue(L"linear reranker ready", reranked_converter.HasReranker());
    ExpectEqual(
        L"linear reranker changes final N-best order",
        L"京",
        reranked_converter.Convert(L"きょう").front().text);
    const auto neural_reranker_fixture = BuildNeuralReranker();
    ExpectTrue(
        L"neural reranker loads",
        reranked_converter.ResetNeuralReranker(
            std::span<const std::byte>(neural_reranker_fixture)));
    ExpectTrue(L"neural reranker ready", reranked_converter.HasNeuralReranker());
    ExpectEqual(
        L"neural reranker takes precedence over linear reranker",
        L"今日",
        reranked_converter.Convert(L"きょう").front().text);
    const auto legacy_neural_reranker_fixture = BuildNeuralReranker(2);
    ExpectTrue(
        L"legacy neural reranker remains loadable",
        reranked_converter.ResetNeuralReranker(
            std::span<const std::byte>(legacy_neural_reranker_fixture)));
    const auto context_neural_reranker_fixture = BuildNeuralReranker(3);
    ExpectTrue(
        L"context v3 neural reranker remains loadable",
        reranked_converter.ResetNeuralReranker(
            std::span<const std::byte>(context_neural_reranker_fixture)));
    const auto learned_neural_reranker_fixture = BuildNeuralReranker(4);
    ExpectTrue(
        L"learned v4 neural reranker remains loadable",
        reranked_converter.ResetNeuralReranker(
            std::span<const std::byte>(learned_neural_reranker_fixture)));
    const auto structural_neural_reranker_fixture = BuildNeuralReranker(5);
    ExpectTrue(
        L"structural v5 neural reranker remains loadable",
        reranked_converter.ResetNeuralReranker(
            std::span<const std::byte>(structural_neural_reranker_fixture)));
    auto invalid_context_gate_flags = context_neural_reranker_fixture;
    WriteValue(invalid_context_gate_flags, 44, std::uint32_t{3});
    ExpectTrue(
        L"v3 neural reranker rejects learned-gate flag",
        !reranked_converter.ResetNeuralReranker(
            std::span<const std::byte>(invalid_context_gate_flags)));
    ExpectTrue(
        L"context neural reranker reloads after legacy fixture",
        reranked_converter.ResetNeuralReranker(
            std::span<const std::byte>(neural_reranker_fixture)));
    auto invalid_gate_std = neural_reranker_fixture;
    constexpr std::size_t learned_gate_bytes =
        (commonime::kNeuralGateFeatureCount * 3 + 2) * sizeof(float);
    const std::size_t learned_gate_std_offset =
        invalid_gate_std.size() - learned_gate_bytes +
        commonime::kNeuralGateFeatureCount * sizeof(float);
    WriteValue(invalid_gate_std, learned_gate_std_offset, 0.0F);
    ExpectTrue(
        L"learned neural gate rejects zero standard deviation",
        !reranked_converter.ResetNeuralReranker(
            std::span<const std::byte>(invalid_gate_std)));
    ExpectTrue(
        L"neural reranker reloads after invalid learned gate",
        reranked_converter.ResetNeuralReranker(
            std::span<const std::byte>(neural_reranker_fixture)));
    auto unknown_gate_flags = neural_reranker_fixture;
    WriteValue(unknown_gate_flags, 44, std::uint32_t{8});
    ExpectTrue(
        L"unknown neural reranker gate flags rejected",
        !reranked_converter.ResetNeuralReranker(
            std::span<const std::byte>(unknown_gate_flags)));
    ExpectTrue(
        L"unknown neural gate flags fall back to linear scoring",
        !reranked_converter.HasNeuralReranker() && reranked_converter.HasReranker());
    ExpectEqual(
        L"linear order restored after unknown neural gate flags",
        L"京",
        reranked_converter.Convert(L"きょう").front().text);
    ExpectTrue(
        L"neural reranker reloads after invalid gate flags",
        reranked_converter.ResetNeuralReranker(
            std::span<const std::byte>(neural_reranker_fixture)));
    const std::array<std::byte, 4> invalid_neural_reranker{};
    ExpectTrue(
        L"invalid neural reranker rejected",
        !reranked_converter.ResetNeuralReranker(
            std::span<const std::byte>(invalid_neural_reranker)));
    ExpectTrue(
        L"invalid neural reranker falls back to linear scoring",
        !reranked_converter.HasNeuralReranker() && reranked_converter.HasReranker());
    ExpectEqual(
        L"linear order restored after invalid neural reranker",
        L"京",
        reranked_converter.Convert(L"きょう").front().text);
    const std::array<std::byte, 4> invalid_reranker{};
    ExpectTrue(
        L"invalid linear reranker rejected",
        !reranked_converter.ResetReranker(
            std::span<const std::byte>(invalid_reranker)));
    ExpectTrue(
        L"invalid linear reranker falls back to legacy scoring",
        !reranked_converter.HasReranker());
    ExpectEqual(
        L"legacy order restored after invalid reranker",
        L"今日",
        reranked_converter.Convert(L"きょう").front().text);

    std::vector<TestCandidate> crowded_exact_candidates;
    for (int index = 0; index < 24; ++index) {
        crowded_exact_candidates.push_back(
            {L"愛" + std::to_wstring(index), 1000 + index});
    }
    const std::vector<std::byte> diversity_dictionary = BuildDictionary({
        {L"あ", {{L"亜", 10000}}},
        {L"あい", std::move(crowded_exact_candidates)},
        {L"い", {{L"伊", 10000}}},
    });
    commonime::KanaKanjiConverter diversity_converter{
        std::span<const std::byte>(diversity_dictionary)};
    const auto diverse_candidates = diversity_converter.Convert(L"あい");
    ExpectTrue(
        L"candidate diversity preserves another segmentation family",
        std::ranges::any_of(
            diverse_candidates,
            [](const commonime::ConversionCandidate& candidate) {
                return candidate.text == L"亜伊";
            }));

    std::vector<TestCandidate> crowded_lexical_exact_candidates;
    for (int index = 0; index < 24; ++index) {
        crowded_lexical_exact_candidates.push_back(
            {L"愛語" + std::to_wstring(index), 1000 + index});
    }
    std::vector<TestCandidate> crowded_lexical_prefix_candidates;
    for (int index = 0; index < 16; ++index) {
        crowded_lexical_prefix_candidates.push_back(
            {L"亜種" + std::to_wstring(index), 9000 + index, 0, 1});
    }
    crowded_lexical_prefix_candidates.insert(
        crowded_lexical_prefix_candidates.end(),
        {{L"亜", 10000, 0, 1},
         {L"阿", 10001, 0, 1},
         {L"唖", 10002, 0, 1},
         {L"娃", 10003, 0, 1},
         {L"蛙", 10004, 0, 1}});
    const std::vector<std::byte> lexical_diversity_dictionary = BuildDictionary({
        {L"あ", std::move(crowded_lexical_prefix_candidates)},
        {L"あい", std::move(crowded_lexical_exact_candidates)},
        {L"い", {{L"家", 10000, 0, 9}}},
    });
    commonime::KanaKanjiConverter lexical_diversity_converter{
        std::span<const std::byte>(lexical_diversity_dictionary)};
    const auto lexical_diverse_candidates =
        lexical_diversity_converter.Convert(L"あい");
    ExpectTrue(
        L"lexical diversity preserves multiple homophone compound paths",
        std::ranges::count_if(
            lexical_diverse_candidates,
            [](const commonime::ConversionCandidate& candidate) {
                return candidate.text.ends_with(L"家") &&
                       candidate.text.size() == 2;
            }) >= 4);

    std::vector<TestCandidate> single_kanji_entries;
    for (int index = 0; index < 40; ++index) {
        single_kanji_entries.push_back(
            {std::wstring(1, static_cast<wchar_t>(L'\u4e00' + index)), 1000 + index});
    }
    const std::vector<std::byte> single_kanji_dictionary = BuildDictionary({
        {L"こう", std::move(single_kanji_entries)},
    });
    commonime::KanaKanjiConverter single_kanji_converter{
        std::span<const std::byte>(single_kanji_dictionary)};
    const auto single_kanji_candidates = single_kanji_converter.Convert(L"こう");
    ExpectTrue(
        L"single kanji candidates extend beyond three pages",
        single_kanji_candidates.size() > 24);
    const auto single_kanji_fallback = std::ranges::find(
        single_kanji_candidates, L"こう", &commonime::ConversionCandidate::text);
    ExpectTrue(
        L"additional single kanji candidates are appended at the end",
        single_kanji_fallback != single_kanji_candidates.end() &&
            std::ranges::all_of(
                single_kanji_fallback + 1,
                single_kanji_candidates.end(),
                [](const commonime::ConversionCandidate& candidate) {
                    return candidate.text.size() == 1;
                }));
    // 常用漢字 come before uncommon kanji in the single-kanji slots, even when
    // the dictionary ranks the uncommon one cheaper; the first choice stays.
    const std::vector<std::byte> commonness_dictionary = BuildDictionary({
        {L"こう", {{L"高", 900}, {L"劫", 1000}, {L"羹", 1010}, {L"効", 1100}, {L"港", 1110}}},
    });
    commonime::KanaKanjiConverter commonness_converter{
        std::span<const std::byte>(commonness_dictionary)};
    const auto commonness_candidates = commonness_converter.Convert(L"こう");
    const auto position = [&](std::wstring_view text) {
        return std::ranges::find(commonness_candidates, text, &commonime::ConversionCandidate::text) -
               commonness_candidates.begin();
    };
    ExpectEqual(L"commonness keeps the first choice", L"高", commonness_candidates.front().text);
    ExpectTrue(L"common single kanji precede uncommon ones",
        position(L"効") < position(L"劫") && position(L"港") < position(L"劫") &&
        position(L"劫") < position(L"羹"));
    ExpectTrue(
        L"single kanji candidates carry UI metadata",
        std::ranges::any_of(
            single_kanji_candidates,
            [](const commonime::ConversionCandidate& candidate) {
                return commonime::HasCandidateUiFlag(
                    candidate.ui_flags, commonime::kCandidateUiSingleKanji);
            }));
    ExpectTrue(
        L"hiragana fallback carries UI metadata",
        single_kanji_fallback != single_kanji_candidates.end() &&
            commonime::HasCandidateUiFlag(
                single_kanji_fallback->ui_flags, commonime::kCandidateUiKana));
    commonime::ConversionSession category_session;
    ExpectTrue(
        L"candidate category session begins",
        category_session.Begin(L"こう", single_kanji_converter));
    ExpectTrue(
        L"candidate category switches from all",
        category_session.CycleCandidateFilter(1) &&
            category_session.ActiveFilter() == commonime::CandidateFilter::SingleKanji);
    ExpectTrue(
        L"single kanji category filters visible candidates",
        std::ranges::all_of(
            category_session.VisibleActiveCandidates(),
            [](const commonime::ConversionCandidate& candidate) {
                return commonime::HasCandidateUiFlag(
                    candidate.ui_flags, commonime::kCandidateUiSingleKanji);
            }));
    ExpectTrue(
        L"numbered visible candidate can be selected",
        category_session.SelectVisibleCandidate(1) &&
            category_session.VisibleSelectedCandidateIndex() == 1);

    const std::vector<std::byte> connected_dictionary = BuildConnectedDictionary(
        {
            {L"あ", {{L"亜", 1000, 0, 1, 0, 0, 0, 1}}},
            {L"い", {{L"伊", 1000, 0, 1, 0, 0, 0, 0},
                      {L"異", 1000, 0, 1, 0, 0, 1, 0}}},
        },
        2,
        0,
        {0, 0, 0, -10000});
    commonime::KanaKanjiConverter connected_converter{
        std::span<const std::byte>(connected_dictionary)};
    ExpectTrue(L"compact connection costs load", connected_converter.HasConnectionCosts());
    ExpectEqual(
        L"compact connection cost changes path ranking",
        L"亜異",
        connected_converter.Convert(L"あい").front().text);

    const std::vector<std::byte> language_model = BuildLanguageModel(
        {{L"紙", -500}, {L"神", 1000}, {L"に", -1000},
         {L"書く", 500}, {L"描く", -500}, {L"東京", -1000},
         {L"東境", 1000}, {L"行く", -500}, {L"予定", 0}},
        {{L"紙\x1fに", -5000}, {L"東京\x1fに", -6000}},
        {{L"紙\x1fに\x1f書く", -10000},
         {L"東京\x1fに\x1f行く", -6000},
         {L"に\x1f行く\x1f予定", -5000}});
    ExpectTrue(
        L"language model loads",
        converter.ResetLanguageModel(std::span<const std::byte>(language_model)));
    ExpectTrue(L"language model ready", converter.HasLanguageModel());
    ExpectEqual(
        L"standalone conversion keeps unigram order without preceding context",
        L"描く",
        converter.Convert(L"かく").front().text);
    ExpectEqual(
        L"preceding same-line trigram changes standalone conversion",
        L"書く",
        converter.Convert(L"かく", L"私は紙に").front().text);
    ExpectEqual(
        L"line break prevents preceding context from crossing lines",
        L"描く",
        converter.Convert(L"かく", L"私は紙に\n").front().text);
    const auto unigram_segments = converter.SegmentReading(L"かみ");
    ExpectTrue(L"unigram prior segment available", unigram_segments.size() == 1);
    if (unigram_segments.size() == 1) {
        ExpectEqual(
            L"normalized unigram prior ranking",
            L"紙",
            unigram_segments.front().text);
    }
    ExpectEqual(
        L"trigram language model changes path ranking",
        L"紙に書く",
        converter.Convert(L"かみにかく").front().text);
    const auto predictions = converter.Predict(L"とうきょ");
    ExpectTrue(L"prefix predictions available", !predictions.empty());
    if (!predictions.empty()) {
        ExpectEqual(L"proper noun prefix prediction", L"東京", predictions.front().text);
    }
    commonime::ConversionSession prediction_session;
    ExpectTrue(
        L"prediction session begins",
        prediction_session.BeginPrediction(L"とうきょ", converter));
    ExpectTrue(L"prediction session mode", prediction_session.IsPrediction());
    ExpectEqual(L"prediction session display", L"東京", prediction_session.DisplayText());
    const auto continuations = converter.PredictContinuation(L"とうきょうに");
    ExpectTrue(L"continuation predictions available", !continuations.empty());
    if (!continuations.empty()) {
        ExpectEqual(
            L"trigram continuation prediction",
            L"東京に行く予定",
            continuations.front().text);
    }
    commonime::ConversionSession continuation_session;
    ExpectTrue(
        L"continuation prediction session begins",
        continuation_session.BeginPrediction(
            L"とうきょうに", converter));
    ExpectEqual(
        L"continuation prediction session display",
        L"東京に行く予定",
        continuation_session.DisplayText());

    const auto exact = converter.Convert(L"きょう");
    ExpectTrue(L"exact candidates available", exact.size() >= 3);
    ExpectEqual(L"exact ranking", L"今日", exact.front().text);
    ExpectTrue(
        L"hiragana fallback",
        std::ranges::any_of(exact, [](const commonime::ConversionCandidate& candidate) {
            return candidate.text == L"きょう";
        }));

    const auto compound = converter.Convert(L"にほんご");
    ExpectTrue(L"compound candidates available", compound.size() >= 3);
    ExpectEqual(L"compound ranking", L"日本語", compound.front().text);
    ExpectEqual(L"compound hiragana fallback", L"にほんご", compound.back().text);

    const auto grammatical = converter.Convert(L"きょうは");
    ExpectEqual(L"grammatical kana connection", L"今日は", grammatical.front().text);

    const auto automatic_segments = converter.SegmentReading(L"きょうはにほんご");
    ExpectTrue(L"automatic segmentation count", automatic_segments.size() == 2);
    if (automatic_segments.size() == 2) {
        const std::wstring automatic_reading = L"きょうはにほんご";
        ExpectEqual(
            L"automatic first segment",
            L"きょうは",
            std::wstring_view(automatic_reading).substr(
                automatic_segments[0].start, automatic_segments[0].length));
        ExpectEqual(
            L"automatic second segment",
            L"にほんご",
            std::wstring_view(automatic_reading).substr(
                automatic_segments[1].start, automatic_segments[1].length));
    }

    commonime::ConversionSession conversion;
    ExpectTrue(L"conversion session begins", conversion.Begin(L"きょうは", converter));
    ExpectEqual(L"conversion session initial display", L"今日は", conversion.DisplayText());
    const std::wstring initial_conversion_text = conversion.DisplayText();
    const std::wstring last_conversion_candidate = conversion.ActiveCandidates().back().text;
    ExpectTrue(L"previous candidate wraps from first", conversion.SelectCandidate(-1));
    ExpectEqual(
        L"previous candidate selects last",
        last_conversion_candidate,
        conversion.DisplayText());
    ExpectTrue(L"next candidate wraps to first", conversion.SelectCandidate(1));
    ExpectEqual(
        L"candidate wrap restores initial",
        initial_conversion_text,
        conversion.DisplayText());
    ExpectTrue(L"leading segment can shrink", conversion.AdjustActiveBoundary(-1));
    ExpectTrue(L"segment split created", conversion.SegmentCount() == 2);
    ExpectEqual(L"first segment reading", L"きょう", conversion.ActiveReading());
    ExpectEqual(L"split keeps trailing hiragana", L"今日は", conversion.DisplayText());
    ExpectTrue(L"active segment moves right", conversion.MoveActiveSegment(1));
    ExpectTrue(L"second segment is active", conversion.ActiveSegmentIndex() == 1);
    ExpectEqual(L"second segment reading", L"は", conversion.ActiveReading());
    ExpectTrue(L"candidate changes only active segment", conversion.SelectCandidate(1));
    ExpectEqual(L"second segment candidate applied", L"今日葉", conversion.DisplayText());
    ExpectTrue(L"active segment moves left", conversion.MoveActiveSegment(-1));
    ExpectTrue(L"segment boundary can merge", conversion.AdjustActiveBoundary(1));
    ExpectTrue(L"segments merged", conversion.SegmentCount() == 1);
    ExpectEqual(L"merged segment reading", L"きょうは", conversion.ActiveReading());
    ExpectEqual(L"merged segment display", L"今日は", conversion.DisplayText());

    commonime::ConversionSession automatic_conversion;
    ExpectTrue(
        L"automatic conversion session begins",
        automatic_conversion.Begin(L"きょうはにほんご", converter));
    ExpectTrue(L"automatic conversion has two segments", automatic_conversion.SegmentCount() == 2);
    ExpectEqual(
        L"automatic conversion display", L"今日は日本語", automatic_conversion.DisplayText());
    ExpectEqual(L"automatic conversion starts at first segment", L"きょうは", automatic_conversion.ActiveReading());
    ExpectTrue(L"automatic conversion moves to second segment", automatic_conversion.MoveActiveSegment(1));
    ExpectEqual(L"automatic conversion second reading", L"にほんご", automatic_conversion.ActiveReading());
    const auto [active_display_start, active_display_length] =
        automatic_conversion.ActiveDisplayRange();
    ExpectTrue(
        L"active segment display range follows converted text",
            active_display_start == std::wstring(L"今日は").size() &&
            active_display_length == std::wstring(L"日本語").size());

    const auto whole_reading_preview = converter.Convert(L"きょうはにほんご");
    commonime::ConversionSession preview_conversion;
    ExpectTrue(
        L"preview conversion session begins",
        !whole_reading_preview.empty() &&
            preview_conversion.BeginFromPreview(
                L"きょうはにほんご",
                converter,
                nullptr,
                {},
                whole_reading_preview.front().text));
    ExpectTrue(
        L"preview conversion keeps the whole reading active",
        preview_conversion.SegmentCount() == 1 &&
            preview_conversion.ActiveReading() == L"きょうはにほんご");
    ExpectEqual(
        L"preview conversion preserves the visible first candidate",
        whole_reading_preview.front().text,
        preview_conversion.DisplayText());
    ExpectTrue(
        L"next preview candidate still covers the whole reading",
        preview_conversion.SelectCandidate(1) &&
            preview_conversion.SegmentCount() == 1 &&
            preview_conversion.ActiveReading() == L"きょうはにほんご");

    const auto contextual_segments = converter.SegmentReading(L"えきにいく");
    ExpectTrue(L"POS contextual segmentation count", contextual_segments.size() == 2);
    if (contextual_segments.size() == 2) {
        ExpectEqual(L"POS contextual first text", L"駅に", contextual_segments[0].text);
        ExpectEqual(L"POS contextual second text", L"行く", contextual_segments[1].text);
    }
    commonime::ConversionSession contextual_conversion;
    ExpectTrue(
        L"POS contextual conversion begins",
        contextual_conversion.Begin(L"えきにいく", converter));
    ExpectEqual(
        L"POS contextual display inherited", L"駅に行く", contextual_conversion.DisplayText());
    ExpectTrue(L"POS contextual conversion has two segments", contextual_conversion.SegmentCount() == 2);

    const std::wstring learning_test_id =
        std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64());
    const std::filesystem::path learning_directory =
        std::filesystem::temp_directory_path() / (L"CommonIME-CoreTests-" + learning_test_id);
    const std::filesystem::path learning_path = learning_directory / L"learning.bin";
    const std::wstring learning_mutex = L"Local\\CommonIME.CoreTests." + learning_test_id;
    {
        const auto katakana_path = learning_directory / L"katakana.bin";
        const auto katakana_mutex = learning_mutex + L".katakana";
        const commonime::LearnedCandidate selected[]{{L"きょう", L"キョウ", {}}};
        {
            commonime::CandidateLearning learning{katakana_path, katakana_mutex};
            std::vector<commonime::ConversionCandidate> candidates{{L"今日", 10}, {L"きょう", 20}};
            learning.Reorder(L"きょう", candidates);
            ExpectTrue(L"unlearned literal is not synthesized", candidates.size() == 2);
            learning.SetLearningEnabled(false);
            ExpectTrue(L"disabled explicit katakana is not learned", !learning.Learn(selected));
            learning.SetLearningEnabled(true);
            ExpectTrue(L"explicit katakana persists", learning.Learn(selected));
        }
        commonime::CandidateLearning restarted{katakana_path, katakana_mutex};
        std::vector<commonime::ConversionCandidate> candidates{{L"今日", 10}, {L"きょう", 20}};
        restarted.Reorder(L"きょう", candidates);
        ExpectEqual(L"persisted literal restored first", L"キョウ", candidates.front().text);
        ExpectTrue(L"restored literal marked learned", commonime::HasCandidateUiFlag(
            candidates.front().ui_flags, commonime::kCandidateUiLearned));
        restarted.ReorderCached(L"きょう", candidates);
        ExpectTrue(L"repeated reorder does not duplicate literal", candidates.size() == 3);
        commonime::KanaKanjiConverter::PromoteLiteralKatakana(L"きょう", candidates, 0);
        ExpectEqual(L"disabled fixed slot preserves learned choice", L"キョウ", candidates.front().text);
        std::vector<commonime::ConversionCandidate> other{{L"今日", 10}};
        restarted.ReorderCached(L"こんにち", other);
        ExpectTrue(L"other reading does not inherit katakana", other.size() == 1);
    }
    std::error_code learning_error;
    std::filesystem::create_directories(learning_directory, learning_error);
    ExpectTrue(L"learning test directory created", !learning_error);
    {
        commonime::CandidateLearning learning{learning_path, learning_mutex};
        commonime::ConversionSession learned_prediction_session;
        ExpectTrue(
            L"learned prediction begins",
            learned_prediction_session.BeginPrediction(
                L"とうきょ", converter, &learning));
        ExpectTrue(
            L"confirmed prediction is learned",
            learned_prediction_session.LearnSelectedCandidates());
        ExpectTrue(
            L"confirmed prediction count saved",
            learning.LearnedCount(L"とうきょ", L"東京") == 1);
        commonime::ConversionSession default_learning_session;
        ExpectTrue(
            L"default learning conversion begins",
            default_learning_session.Begin(L"きょう", converter, &learning));
        ExpectTrue(
            L"unchanged default is not learned",
            !default_learning_session.LearnSelectedCandidates());
        ExpectTrue(
            L"unchanged default count remains zero",
            learning.LearnedCount(L"きょう", L"今日") == 0);
        commonime::ConversionSession learning_session;
        ExpectTrue(
            L"learning conversion begins",
            learning_session.Begin(L"きょう", converter, &learning));
        ExpectTrue(L"learning selects alternate candidate", learning_session.SelectCandidate(1));
        ExpectEqual(L"learning selected alternate", L"京", learning_session.DisplayText());
        ExpectTrue(L"selected candidate saved", learning_session.LearnSelectedCandidates());
        ExpectTrue(L"saved count available", learning.LearnedCount(L"きょう", L"京") == 1);
    }
    {
        commonime::CandidateLearning reloaded_learning{learning_path, learning_mutex};
        ExpectTrue(
            L"prediction learning reloads",
            reloaded_learning.LearnedCount(L"とうきょ", L"東京") == 1);
        commonime::ConversionSession reordered_session;
        ExpectTrue(
            L"reloaded learning conversion begins",
            reordered_session.Begin(L"きょう", converter, &reloaded_learning));
        ExpectEqual(L"learned candidate ranks first", L"京", reordered_session.DisplayText());
        auto preview = converter.Convert(L"きょう");
        reloaded_learning.ReorderCached(L"きょう", preview);
        ExpectEqual(L"cached typing preview promotes learned word", L"京", preview.front().text);
        preview = converter.Suggest(L"きょう", preview);
        reloaded_learning.ReorderCached(L"きょう", preview);
        ExpectEqual(L"delayed preview retains learned word", L"京", preview.front().text);
        commonime::ConversionSession preview_session;
        ExpectTrue(L"learned preview enters first Space", preview_session.BeginFromPreview(
            L"きょう", converter, &reloaded_learning, {}, preview.front().text, preview));
        ExpectEqual(L"first Space selects learned preview", L"京", preview_session.DisplayText());
        commonime::CandidateLearning snapshot{learning_path, learning_mutex};
        snapshot.Refresh();
        const std::array<commonime::LearnedCandidate, 1> second_learning{
            commonime::LearnedCandidate{L"きょう", L"今日"}};
        ExpectTrue(
            L"second learning writer saves", reloaded_learning.Learn(second_learning));
        ExpectTrue(L"second writer changes winner", reloaded_learning.Learn(second_learning));
        auto cached = converter.Convert(L"きょう");
        snapshot.ReorderCached(L"きょう", cached);
        ExpectEqual(L"cached ranking does not reload while typing", L"京", cached.front().text);
        snapshot.Refresh();
        snapshot.ReorderCached(L"きょう", cached);
        ExpectEqual(L"next composition refresh sees other writer", L"今日", cached.front().text);
    }
    {
        commonime::CandidateLearning merged_learning{learning_path, learning_mutex};
        ExpectTrue(
            L"first learned entry survived merge",
            merged_learning.LearnedCount(L"きょう", L"京") == 1);
        ExpectTrue(
            L"second learned entry survived merge",
            merged_learning.LearnedCount(L"きょう", L"今日") == 2);
    }
    const std::filesystem::path legacy_learning_path = learning_directory / L"legacy.bin";
    {
        const auto cache_path = learning_directory / L"snapshot.bin";
        commonime::CandidateLearning reader{cache_path, learning_mutex + L".snapshot"};
        commonime::CandidateLearning writer{cache_path, learning_mutex + L".snapshot"};
        ExpectTrue(L"empty snapshot refresh succeeds", reader.Refresh());
        const std::array<commonime::LearnedCandidate, 1> entry{
            commonime::LearnedCandidate{L"きょう", L"京"}};
        ExpectTrue(L"other writer saves snapshot entry", writer.Learn(entry));
        auto candidates = converter.Convert(L"きょう");
        reader.ReorderCached(L"きょう", candidates);
        ExpectEqual(L"snapshot remains stable until refresh", L"今日", candidates.front().text);
        ExpectTrue(L"snapshot sees other writer on refresh", reader.Refresh());
        reader.ReorderCached(L"きょう", candidates);
        ExpectEqual(L"preview uses refreshed learning", L"京", candidates.front().text);
        commonime::ConversionSession preview;
        ExpectTrue(L"learned preview begins", preview.BeginFromPreview(
            L"きょう", converter, &reader, {}, candidates.front().text));
        ExpectEqual(L"Space preserves learned preview", L"京", preview.DisplayText());
        // Removing the file proves that cached ranking does not reload it.
        std::filesystem::remove(cache_path, learning_error);
        candidates = converter.Convert(L"きょう");
        reader.ReorderCached(L"きょう", candidates);
        ExpectEqual(L"cached ranking works without file", L"京", candidates.front().text);
        ExpectTrue(L"refresh observes deleted learning", reader.Refresh());
        reader.ReorderCached(L"きょう", candidates);
        ExpectTrue(L"deleted learning clears badge",
            (candidates.front().ui_flags & commonime::kCandidateUiLearned) == 0);
        ExpectTrue(L"writer restores learning", writer.Learn(entry));
        ExpectTrue(L"reader reloads restored file", reader.Refresh());
        {
            std::ofstream corrupt(cache_path, std::ios::binary | std::ios::trunc);
            corrupt << "invalid";
        }
        ExpectTrue(L"corrupt refresh reports failure", !reader.Refresh());
        candidates = converter.Convert(L"きょう");
        reader.ReorderCached(L"きょう", candidates);
        ExpectEqual(L"failed refresh preserves snapshot", L"京", candidates.front().text);
    }
    {
        std::vector<std::byte> legacy_data;
        constexpr std::array<char, 8> legacy_magic{'C', 'I', 'L', 'R', 'N', '0', '0', '1'};
        legacy_data.resize(legacy_magic.size());
        std::memcpy(legacy_data.data(), legacy_magic.data(), legacy_magic.size());
        AppendValue(legacy_data, std::uint32_t{1});
        AppendValue(legacy_data, std::uint32_t{1});
        const std::string legacy_reading = ToUtf8(L"ひく");
        const std::string legacy_text = ToUtf8(L"引く");
        AppendValue(legacy_data, static_cast<std::uint16_t>(legacy_reading.size()));
        AppendValue(legacy_data, static_cast<std::uint16_t>(legacy_text.size()));
        AppendValue(legacy_data, std::uint32_t{2});
        const std::size_t legacy_text_offset = legacy_data.size();
        legacy_data.resize(legacy_text_offset + legacy_reading.size() + legacy_text.size());
        std::memcpy(
            legacy_data.data() + legacy_text_offset,
            legacy_reading.data(),
            legacy_reading.size());
        std::memcpy(
            legacy_data.data() + legacy_text_offset + legacy_reading.size(),
            legacy_text.data(),
            legacy_text.size());
        std::ofstream legacy_file(legacy_learning_path, std::ios::binary | std::ios::trunc);
        legacy_file.write(
            reinterpret_cast<const char*>(legacy_data.data()),
            static_cast<std::streamsize>(legacy_data.size()));
        ExpectTrue(L"legacy learning fixture written", static_cast<bool>(legacy_file));
    }
    {
        commonime::CandidateLearning legacy_learning{
            legacy_learning_path, learning_mutex + L".Legacy"};
        ExpectTrue(
            L"legacy global learning loaded",
            legacy_learning.LearnedCount(L"ひく", L"引く") == 2);
        const std::array<commonime::LearnedCandidate, 1> contextual_entry{
            commonime::LearnedCandidate{L"ひく", L"弾く", L"ギターを"}};
        ExpectTrue(
            L"legacy learning migrated on contextual save",
            legacy_learning.Learn(contextual_entry));
    }
    {
        commonime::CandidateLearning migrated_learning{
            legacy_learning_path, learning_mutex + L".Legacy"};
        ExpectTrue(
            L"migrated global learning preserved",
            migrated_learning.LearnedCount(L"ひく", L"引く") == 2);
        ExpectTrue(
            L"migrated contextual learning preserved",
            migrated_learning.LearnedCount(L"ひく", L"弾く", L"ギターを") == 1);
    }
    const std::filesystem::path context_v2_path = learning_directory / L"context-v2.bin";
    {
        std::vector<std::byte> context_v2_data;
        constexpr std::array<char, 8> learning_magic{'C', 'I', 'L', 'R', 'N', '0', '0', '1'};
        context_v2_data.resize(learning_magic.size());
        std::memcpy(context_v2_data.data(), learning_magic.data(), learning_magic.size());
        AppendValue(context_v2_data, std::uint32_t{2});
        AppendValue(context_v2_data, std::uint32_t{1});
        const std::string old_context = ToUtf8(L"ギターを");
        const std::string old_reading = ToUtf8(L"ひく");
        const std::string old_text = ToUtf8(L"引く");
        AppendValue(context_v2_data, static_cast<std::uint16_t>(old_context.size()));
        AppendValue(context_v2_data, static_cast<std::uint16_t>(old_reading.size()));
        AppendValue(context_v2_data, static_cast<std::uint16_t>(old_text.size()));
        AppendValue(context_v2_data, std::uint32_t{10});
        const std::size_t payload_offset = context_v2_data.size();
        context_v2_data.resize(
            payload_offset + old_context.size() + old_reading.size() + old_text.size());
        std::memcpy(
            context_v2_data.data() + payload_offset,
            old_context.data(),
            old_context.size());
        std::memcpy(
            context_v2_data.data() + payload_offset + old_context.size(),
            old_reading.data(),
            old_reading.size());
        std::memcpy(
            context_v2_data.data() + payload_offset + old_context.size() + old_reading.size(),
            old_text.data(),
            old_text.size());
        std::ofstream context_v2_file(context_v2_path, std::ios::binary | std::ios::trunc);
        context_v2_file.write(
            reinterpret_cast<const char*>(context_v2_data.data()),
            static_cast<std::streamsize>(context_v2_data.size()));
        ExpectTrue(L"context v2 fixture written", static_cast<bool>(context_v2_file));
    }
    {
        commonime::CandidateLearning context_v2_learning{
            context_v2_path, learning_mutex + L".ContextV2"};
        std::vector<commonime::ConversionCandidate> candidates{
            {L"弾く", 0}, {L"引く", 1}};
        context_v2_learning.Reorder(L"ひく", candidates, L"ギターを");
        ExpectEqual(
            L"old automatic context learning does not reorder",
            L"弾く",
            candidates.front().text);
        const std::array<commonime::LearnedCandidate, 1> explicit_v3_entry{
            commonime::LearnedCandidate{L"ひく", L"引く", L"ギターを"}};
        ExpectTrue(
            L"explicit v3 learning saved",
            context_v2_learning.Learn(explicit_v3_entry));
        candidates = {{L"弾く", 0}, {L"引く", 1}};
        context_v2_learning.Reorder(L"ひく", candidates, L"ギターを");
        ExpectEqual(
            L"explicit v3 learning reorders",
            L"引く",
            candidates.front().text);
    }
    {
        const auto data = BuildDictionary({
            {L"かみを", {{L"紙を", 1000, 0, 1}, {L"神を", 2000, 0, 1}}},
            {L"ひく", {{L"引く", 1000, 0, 3}, {L"弾く", 2000, 0, 3}}},
        });
        commonime::KanaKanjiConverter contextual{std::span<const std::byte>(data)};
        commonime::UserSettings settings;
        settings.katakana_rank = 0;
        settings.correction = false;
        contextual.SetSettings(settings);
        commonime::CandidateLearning learning{learning_directory / L"navigation.bin", learning_mutex + L".navigation"};
        const std::array<commonime::LearnedCandidate, 2> entries{
            commonime::LearnedCandidate{L"ひく", L"引く", L"紙を"},
            commonime::LearnedCandidate{L"ひく", L"弾く", L"神を"}};
        ExpectTrue(L"navigation contextual learning seeded", learning.Learn(entries));
        commonime::ConversionSession session;
        ExpectTrue(L"navigation starts with whole preview", session.BeginFromPreview(
            L"かみをひく", contextual, &learning, {}, L"紙を引く"));
        ExpectTrue(L"navigation splits first character", session.AdjustActiveBoundary(-1));
        ExpectTrue(L"navigation splits at target boundary", session.AdjustActiveBoundary(-1));
        const auto choose = [&](std::wstring_view text) {
            const auto& choices = session.ActiveCandidates();
            const auto found = std::ranges::find(choices, text, &commonime::ConversionCandidate::text);
            return found != choices.end() && session.SelectVisibleCandidate(found - choices.begin());
        };
        ExpectTrue(L"navigation chooses first context", choose(L"紙を"));
        const auto untouched = session.DisplayText();
        ExpectTrue(L"navigation visits unchanged tail", session.MoveActiveSegment(1));
        ExpectEqual(L"unchanged context preserves tail", untouched, session.DisplayText());
        ExpectTrue(L"navigation returns to prefix", session.MoveActiveSegment(-1));
        ExpectTrue(L"navigation changes left context", choose(L"神を"));
        ExpectTrue(L"navigation visits changed tail", session.MoveActiveSegment(1));
        ExpectEqual(L"changed context reranks untouched tail", L"神を弾く", session.DisplayText());
        const auto count_before = learning.ExplicitCountCached(L"ひく", L"弾く", L"神を");
        (void)session.LearnSelectedCandidates();
        ExpectTrue(L"automatic tail selection is not learned",
            count_before == learning.ExplicitCountCached(L"ひく", L"弾く", L"神を"));
        ExpectTrue(L"navigation explicitly selects tail", choose(L"弾く"));
        ExpectTrue(L"navigation returns before explicit tail", session.MoveActiveSegment(-1));
        ExpectTrue(L"navigation restores left context", choose(L"紙を"));
        ExpectTrue(L"navigation revisits explicit tail", session.MoveActiveSegment(1));
        ExpectEqual(L"explicit tail survives context change", L"紙を弾く", session.DisplayText());
    }
    std::filesystem::remove_all(learning_directory, learning_error);
    ExpectTrue(L"learning test data removed", !learning_error);

    if (argument_count >= 2) {
        const std::vector<std::byte> actual_dictionary = ReadBinaryFile(arguments[1]);
        const std::vector<std::byte> actual_language_model =
            argument_count >= 3 ? ReadBinaryFile(arguments[2]) : std::vector<std::byte>{};
        const std::vector<std::byte> actual_reranker =
            argument_count >= 4 ? ReadBinaryFile(arguments[3]) : std::vector<std::byte>{};
        const std::vector<std::byte> actual_neural_reranker =
            argument_count >= 5 ? ReadBinaryFile(arguments[4]) : std::vector<std::byte>{};
        commonime::KanaKanjiConverter actual_converter{
            std::span<const std::byte>(actual_dictionary)};
        if (argument_count >= 3) {
            ExpectTrue(
                L"generated language model ready",
                actual_converter.ResetLanguageModel(
                    std::span<const std::byte>(actual_language_model)));
        }
        if (argument_count >= 4) {
            ExpectTrue(
                L"generated linear reranker ready",
                actual_converter.ResetReranker(
                    std::span<const std::byte>(actual_reranker)));
            ExpectTrue(L"generated linear reranker active", actual_converter.HasReranker());
        }
        if (argument_count >= 5) {
            ExpectTrue(
                L"generated neural reranker ready",
                actual_converter.ResetNeuralReranker(
                    std::span<const std::byte>(actual_neural_reranker)));
            ExpectTrue(
                L"generated neural reranker active",
                actual_converter.HasNeuralReranker());
        }
        ExpectTrue(L"generated UniDic dictionary ready", actual_converter.IsReady());
        ExpectTrue(
            L"generated compact UniDic connection costs ready",
            actual_converter.HasConnectionCosts());
        if (actual_converter.IsReady()) {
            if (argument_count >= 5) {
                // First conversion, no learned selection or preceding context.
                for (const auto& [reading, expected] :
                     std::vector<std::pair<std::wstring, std::wstring>>{
                         {L"へんかんせいどをあげる", L"変換精度を上げる"},
                         {L"そくていせいどをあげる", L"測定精度を上げる"},
                         {L"しんぶんのきじをかく", L"新聞の記事を書く"},
                         {L"つうしんしょうがいをなおす", L"通信障害を直す"},
                         {L"うてんけっこう", L"雨天決行"},
                         {L"おんしんふつう", L"音信不通"},
                         {L"なんいど", L"難易度"},
                         {L"せいどをかえる", L"制度を変える"},
                         {L"きじをぬう", L"生地を縫う"}}) {
                    const auto candidates = actual_converter.Convert(reading);
                    ExpectTrue(L"collocation initial conversion exists", !candidates.empty());
                    if (!candidates.empty()) {
                        ExpectEqual(L"collocation initial conversion winner", expected,
                                    candidates.front().text);
                    }
                }
            }
            for (const auto& [reading, symbol] : std::vector<std::pair<std::wstring, std::wstring>>{
                     {L"やじるし", L"→"}, {L"みぎ", L"→"}, {L"ひだり", L"←"},
                     {L"うえ", L"↑"}, {L"した", L"↓"}, {L"みぎうえ", L"↗"}}) {
                const auto preview = actual_converter.Suggest(reading, actual_converter.Convert(reading));
                const auto found = std::ranges::find(preview, symbol, &commonime::ConversionCandidate::text);
                ExpectTrue(L"real dictionary arrow preview first page", found != preview.end() &&
                    found - preview.begin() < 8);
                commonime::ConversionSession arrows;
                ExpectTrue(L"arrow conversion session begins", arrows.BeginFromPreview(
                    reading, actual_converter, nullptr, {}, preview.front().text, preview));
                const auto& choices = arrows.ActiveCandidates();
                const auto choice = std::ranges::find(choices, symbol, &commonime::ConversionCandidate::text);
                ExpectTrue(L"real dictionary arrow Space first page", choice != choices.end() &&
                    choice - choices.begin() < 8);
            }
            TestRealRomajiCorrections(actual_converter);
            TestRealCorrectedPredictions(actual_converter);
            TestRealMixedRanking(actual_converter);
            TestRealInputSuggestions(actual_converter);
            TestRealSuggestions(actual_converter);
            TestRealPunctuatedInput(actual_converter);
            TestRealAssembledWordLearning(actual_converter);
            const auto expect_analysis = [&actual_converter](
                                             std::wstring_view name,
                                             std::wstring_view reading,
                                             std::initializer_list<std::wstring_view> expected) {
                const auto segments = actual_converter.SegmentReading(reading);
                ExpectTrue(name, segments.size() == expected.size());
                if (segments.size() != expected.size()) {
                    std::cerr << "  actual segments:";
                    for (const auto& segment : segments) {
                        std::cerr << " [" << ToUtf8(segment.text) << "]";
                    }
                    std::cerr << "\n";
                    return;
                }
                std::size_t index = 0;
                for (const std::wstring_view text : expected) {
                    ExpectEqual(name, text, segments[index++].text);
                }
            };
            ExpectEqual(
                L"generated compound ranking",
                L"日本語",
                actual_converter.Convert(L"にほんご").front().text);
            ExpectEqual(
                L"generated today ranking",
                L"今日",
                actual_converter.Convert(L"きょう").front().text);
            ExpectEqual(
                L"generated pronoun ranking",
                L"私",
                actual_converter.Convert(L"わたし").front().text);
            ExpectEqual(
                L"generated everyday verb ranking",
                L"見る",
                actual_converter.Convert(L"みる").front().text);
            ExpectEqual(
                L"generated everyday kana verb ranking",
                L"いる",
                actual_converter.Convert(L"いる").front().text);
            ExpectEqual(
                L"generated everyday greeting ranking",
                L"ありがとう",
                actual_converter.Convert(L"ありがとう").front().text);
            ExpectEqual(
                L"generated everyday adverb ranking",
                L"よろしく",
                actual_converter.Convert(L"よろしく").front().text);
            ExpectEqual(
                L"generated canonical verb ranking",
                L"直す",
                actual_converter.Convert(L"なおす").front().text);
            ExpectEqual(
                L"generated canonical meeting verb ranking",
                L"会う",
                actual_converter.Convert(L"あう").front().text);
            ExpectEqual(
                L"generated everyday dictionary noun ranking",
                L"辞書",
                actual_converter.Convert(L"じしょ").front().text);
            ExpectEqual(
                L"crowded homophone reading preserves common noun kitai",
                L"期待",
                actual_converter.Convert(L"きたい").front().text);
            ExpectEqual(
                L"crowded homophone reading preserves verbal compound kitaisuru",
                L"期待する",
                actual_converter.Convert(L"きたいする").front().text);
            ExpectEqual(
                L"crowded homophone reading preserves shijousaidai",
                L"史上最大",
                actual_converter.Convert(L"しじょうさいだい").front().text);
            ExpectEqual(
                L"crowded homophone reading preserves shinshifuku",
                L"紳士服",
                actual_converter.Convert(L"しんしふく").front().text);
            const auto space_optimized_candidates =
                actual_converter.Convert(L"はまって", L"宗教に", 48, 32);
            ExpectTrue(
                L"space-optimized tail keeps the protected first candidate",
                space_optimized_candidates.size() >= 2 &&
                    space_optimized_candidates[0].text == L"はまって");
            ExpectTrue(
                L"space-optimized tail moves the contextual candidate to second",
                space_optimized_candidates.size() >= 2 &&
                    space_optimized_candidates[1].text == L"ハマって");
            commonime::ConversionSession space_optimized_session;
            ExpectTrue(
                L"space-optimized conversion session begins",
                space_optimized_session.Begin(
                    L"はまって", actual_converter, nullptr, L"宗教に"));
            ExpectTrue(
                L"space-optimized candidate is second in the actual session",
                space_optimized_session.ActiveReading() == L"はまって" &&
                    space_optimized_session.ActiveCandidates().size() >= 2 &&
                    space_optimized_session.ActiveCandidates()[1].text == L"ハマって");
            const auto arabic_count_candidates =
                actual_converter.Convert(L"ごつのさつじん", {}, 48, 32);
            const auto arabic_time_candidates =
                actual_converter.Convert(L"きゅうじにき", {}, 48, 32);
            const auto arabic_sequence_candidates =
                actual_converter.Convert(L"ごにきゅう", {}, 48, 32);
            const auto arabic_year_candidates =
                actual_converter.Convert(L"にせんにじゅうろくねん", {}, 48, 32);
            const auto formatted_currency_candidates =
                actual_converter.Convert(L"いっせんえん", {}, 48, 32);
            const auto formatted_date_candidates = actual_converter.Convert(
                L"にせんにじゅうろくねんはちがつにじゅうよんにち",
                {},
                48,
                32);
            const auto katakana_place_candidates =
                actual_converter.Convert(L"しかごにうつった", {}, 48, 32);
            const auto katakana_person_candidates =
                actual_converter.Convert(L"じょんはぶどう", {}, 48, 32);
            const auto katakana_name_candidates =
                actual_converter.Convert(L"まゆこはきげん", {}, 48, 32);
            const auto katakana_mid_sentence_candidates =
                actual_converter.Convert(L"きのうじょんが", {}, 48, 32);
            const auto multiple_katakana_candidates =
                actual_converter.Convert(L"りんごもぶどうも", {}, 48, 32);
            const auto no_false_numeric_candidates = actual_converter.Convert(L"いっしょ");
            const auto has_variant = [](const auto& candidates, std::wstring_view expected) {
                return std::ranges::any_of(
                    candidates,
                    [expected](const commonime::ConversionCandidate& candidate) {
                        return candidate.text == expected &&
                               commonime::HasCandidateUiFlag(
                                   candidate.ui_flags,
                                   commonime::kCandidateUiOrthographicVariant);
                    });
            };
            ExpectTrue(
                L"Arabic numeral counter variant is available",
                has_variant(arabic_count_candidates, L"5つの殺人"));
            ExpectTrue(
                L"Arabic numeral time variant is available",
                has_variant(arabic_time_candidates, L"9時に来"));
            ExpectTrue(
                L"Arabic numeral sequence variant is available",
                has_variant(arabic_sequence_candidates, L"529"));
            ExpectTrue(
                L"Arabic numeral unit expression is available",
                has_variant(arabic_year_candidates, L"2026年"));
            ExpectTrue(
                L"comma-separated currency variant is available",
                has_variant(formatted_currency_candidates, L"1,000円"));
            ExpectTrue(
                L"slash date variant is available",
                has_variant(formatted_date_candidates, L"2026/8/24"));
            ExpectTrue(
                L"katakana place-name variant is available",
                has_variant(katakana_place_candidates, L"シカゴに移った"));
            ExpectTrue(
                L"katakana person-name variant preserves kana suffix",
                has_variant(katakana_person_candidates, L"ジョンはぶどう"));
            ExpectTrue(
                L"derived katakana given-name variant is available",
                has_variant(katakana_name_candidates, L"マユコは機嫌"));
            ExpectTrue(
                L"mid-sentence katakana proper-name variant is available",
                has_variant(katakana_mid_sentence_candidates, L"昨日ジョンが"));
            ExpectTrue(
                L"multiple katakana spans are available in one candidate",
                has_variant(multiple_katakana_candidates, L"リンゴもブドウも"));
            // Appended spelling variants must never displace the ordinary first
            // candidate, whichever surface the language model ranks first. Ordinary
            // candidates containing a katakana span are badged too, so this check
            // is used only where the first candidate has no katakana span.
            const auto is_ordinary_top = [](const auto& candidates) {
                return !candidates.empty() &&
                       !commonime::HasCandidateUiFlag(
                           candidates.front().ui_flags,
                           commonime::kCandidateUiOrthographicVariant);
            };
            const auto has_candidate = [](const auto& candidates, std::wstring_view expected) {
                return std::ranges::any_of(
                    candidates,
                    [expected](const commonime::ConversionCandidate& candidate) {
                        return candidate.text == expected;
                    });
            };
            ExpectTrue(
                L"single-kana homophone path reaches child noun",
                has_candidate(
                    actual_converter.Convert(L"じぶんのこ", {}, 48, 32),
                    L"自分の子"));
            ExpectTrue(
                L"productive compound path reaches specialist suffix",
                has_candidate(
                    actual_converter.Convert(L"せんもんかが", {}, 48, 32),
                    L"専門家が"));
            commonime::ConversionSession integrated_candidate_session;
            ExpectTrue(
                L"incremental preview conversion begins for specialist",
                integrated_candidate_session.Begin(
                    L"せんもんか", actual_converter, nullptr));
            ExpectTrue(
                L"analyzed specialist candidate opens on the first page",
                integrated_candidate_session.SelectedCandidateIndex() == 0 &&
                    integrated_candidate_session.VisibleSelectedCandidateIndex() == 0 &&
                    !integrated_candidate_session.ActiveCandidates().empty() &&
                    integrated_candidate_session.ActiveCandidates().front().text ==
                        L"専門家");
            ExpectTrue(
                L"productive compound path reaches symphonic poem",
                has_candidate(
                    actual_converter.Convert(L"こうきょうし", {}, 48, 32),
                    L"交響詩"));
            ExpectEqual(
                L"Arabic numeral variant preserves native つ count Top 1",
                L"五つの殺人",
                arabic_count_candidates.front().text);
            ExpectEqual(
                L"Arabic numeral variant promotes time Top 1",
                L"9時に来",
                arabic_time_candidates.front().text);
            ExpectTrue(
                L"Arabic numeral variant preserves digit-sequence Top 1",
                is_ordinary_top(arabic_sequence_candidates));
            ExpectEqual(
                L"Arabic numeral variant promotes year Top 1",
                L"2026年",
                arabic_year_candidates.front().text);
            ExpectTrue(
                L"Arabic numeral variant preserves kanji year candidate",
                has_candidate(arabic_year_candidates, L"二千二十六年"));
            ExpectEqual(
                L"numeric format variants promote currency Top 1",
                L"1000円",
                formatted_currency_candidates.front().text);
            ExpectTrue(
                L"numeric format variants preserve kanji currency candidate",
                has_candidate(formatted_currency_candidates, L"一千円"));
            ExpectEqual(
                L"numeric format variants promote date Top 1",
                L"2026年8月24日",
                formatted_date_candidates.front().text);
            ExpectTrue(
                L"numeric format variants preserve kanji date candidate",
                has_candidate(formatted_date_candidates, L"二千二十六年八月二十四日"));
            ExpectEqual(
                L"idiomatic 十分 stays kanji Top 1",
                L"十分",
                actual_converter.Convert(L"じゅうぶん").front().text);
            ExpectEqual(
                L"idiomatic 一度 stays kanji Top 1",
                L"一度",
                actual_converter.Convert(L"いちど").front().text);
            // Ordinary candidates containing a katakana span also carry the badge,
            // so these cases keep their explicit surfaces.
            ExpectEqual(
                L"katakana variant preserves place-name Top 1",
                L"シカゴに移った",
                katakana_place_candidates.front().text);
            ExpectEqual(
                L"katakana variant preserves person-name Top 1",
                L"ジョンは葡萄",
                katakana_person_candidates.front().text);
            ExpectTrue(
                L"katakana variant preserves given-name Top 1",
                is_ordinary_top(katakana_name_candidates));
            ExpectTrue(
                L"Arabic numeral variant preserves source candidate",
                std::ranges::any_of(
                    arabic_count_candidates,
                    [](const commonime::ConversionCandidate& candidate) {
                        return candidate.text == L"五つの殺人";
                    }));
            ExpectTrue(
                L"lexical kanji is not rewritten as a number",
                std::ranges::none_of(
                    no_false_numeric_candidates,
                    [](const commonime::ConversionCandidate& candidate) {
                        return candidate.text == L"1緒" || candidate.text == L"1所";
                    }));
            ExpectEqual(
                L"generated qualified canonical verb ranking",
                L"引く",
                actual_converter.Convert(L"ひく").front().text);
            ExpectEqual(
                L"generated NDLSH preferred technical term",
                L"洋上風力発電",
                actual_converter.Convert(L"ようじょうふうりょくはつでん").front().text);
            const auto common_kanji = actual_converter.Convert(L"かんじ");
            ExpectTrue(
                L"common exact words outrank rare homophones",
                common_kanji.size() >= 2 &&
                (common_kanji[0].text == L"漢字" || common_kanji[0].text == L"感じ") &&
                (common_kanji[1].text == L"漢字" || common_kanji[1].text == L"感じ"));
            ExpectEqual(
                L"productive nominal compound survives neural reranking",
                L"低順位", actual_converter.Convert(L"ていじゅんい").front().text);
            const auto guarded_candidates = actual_converter.Convert(L"ていじゅんい");
            // The guard keeps the neural model from promoting an invalid split; the
            // split must still rank after every valid analysis ahead of it.
            const auto guarded_position = [&](std::wstring_view text) {
                return std::ranges::find(guarded_candidates, text, &commonime::ConversionCandidate::text) -
                       guarded_candidates.begin();
            };
            ExpectTrue(L"orphan inflection ranks after the valid analyses",
                guarded_position(L"貞順い") > guarded_position(L"低順位") &&
                guarded_position(L"貞順い") > guarded_position(L"体順位"));
            ExpectEqual(L"internal interjection analysis still permits natural continuation",
                L"今日いらして", actual_converter.Convert(L"きょういらして").front().text);
            ExpectEqual(L"internal kana continuation keeps context ranking",
                L"銘記いたし", actual_converter.Convert(L"めいきいたし", L"お言葉を心に").front().text);
            ExpectEqual(
                L"full adjective is not an orphan particle",
                L"黄色い", actual_converter.Convert(L"きいろい").front().text);
            const auto question_ending = actual_converter.Convert(L"いくかい");
            ExpectTrue(
                L"predicate question ending remains reachable",
                std::ranges::any_of(question_ending, [](const auto& candidate) {
                    return candidate.text == L"行くかい";
                }));
            ExpectEqual(
                L"generated NDLSH explicit synonym",
                L"海上風力発電",
                actual_converter.Convert(L"かいじょうふうりょくはつでん").front().text);
            ExpectEqual(
                L"generated NDLSH natural language processing term",
                L"自然言語処理",
                actual_converter.Convert(L"しぜんげんごしょり").front().text);
            ExpectEqual(
                L"generated NDLSH mixed-script technical term",
                L"量子コンピュータ",
                actual_converter.Convert(L"りょうしこんぴゅーた").front().text);
            const auto wikidata_person_candidates =
                actual_converter.Convert(L"たにおかだいご");
            ExpectTrue(
                L"generated Wikidata explicit person-name reading",
                std::ranges::any_of(
                    wikidata_person_candidates,
                    [](const commonime::ConversionCandidate& candidate) {
                        return candidate.text == L"谷岡大后";
                    }));
            const auto wikidata_station_candidates =
                actual_converter.Convert(L"おだいばかいひんこうえんえき");
            ExpectTrue(
                L"generated Wikidata explicit station-name reading",
                std::ranges::any_of(
                    wikidata_station_candidates,
                    [](const commonime::ConversionCandidate& candidate) {
                        return candidate.text == L"お台場海浜公園駅";
                    }));
            const auto generated_predictions = actual_converter.Predict(L"とうきょ");
            ExpectTrue(L"generated prefix predictions available", !generated_predictions.empty());
            if (!generated_predictions.empty()) {
                ExpectEqual(
                    L"generated Tokyo prefix prediction",
                    L"東京",
                    generated_predictions.front().text);
            }
            const auto generated_continuations =
                actual_converter.PredictContinuation(L"とうきょうに");
            ExpectTrue(
                L"generated continuation predictions available",
                !generated_continuations.empty());
            if (!generated_continuations.empty()) {
                ExpectTrue(
                    L"generated continuation keeps analyzed context",
                    generated_continuations.front().text.starts_with(L"東京に") &&
                        generated_continuations.front().text.size() > 3);
            }
            commonime::ConversionSession generated_continuation_session;
            ExpectTrue(
                L"generated continuation session begins through Tab path",
                generated_continuation_session.BeginPrediction(
                    L"とうきょうに", actual_converter));
            ExpectTrue(
                L"generated continuation session extends context",
                generated_continuation_session.DisplayText().starts_with(L"東京に") &&
                    generated_continuation_session.DisplayText().size() > 3);
            ExpectEqual(
                L"generated grammatical connection",
                L"今日は",
                actual_converter.Convert(L"きょうは").front().text);
            ExpectEqual(
                L"generated sentence conversion",
                L"今日は天気です",
                actual_converter.Convert(L"きょうはてんきです").front().text);
            const auto generated_segments =
                actual_converter.SegmentReading(L"きょうはてんきです");
            ExpectTrue(L"generated automatic segmentation", generated_segments.size() >= 2);
            if (generated_segments.size() >= 2) {
                const std::wstring generated_reading = L"きょうはてんきです";
                ExpectEqual(
                    L"generated first automatic segment",
                    L"きょうは",
                    std::wstring_view(generated_reading).substr(
                        generated_segments.front().start,
                        generated_segments.front().length));
            }
            expect_analysis(
                L"generated work sentence analysis",
                L"きょうはしごとです",
                {L"今日は", L"仕事です"});
            expect_analysis(
                L"generated reading sentence analysis",
                L"ほんをよむ",
                {L"本を", L"読む"});
            expect_analysis(
                L"generated dictionary sentence analysis",
                L"じしょをひく",
                {L"辞書を", L"引く"});
            expect_analysis(
                L"generated instrument sentence analysis",
                L"ぎたーをひく",
                {L"ギターを", L"弾く"});
            expect_analysis(
                L"generated bedding sentence analysis",
                L"ふとんをしく",
                {L"布団を", L"敷く"});
            expect_analysis(
                L"generated cold sentence analysis",
                L"かぜをひく",
                {L"風邪を", L"引く"});
            ExpectEqual(
                L"generated committed instrument context prefers play",
                L"弾く",
                actual_converter.Convert(L"ひく", L"ギターを").front().text);
            ExpectEqual(
                L"generated committed dictionary context prefers pull",
                L"引く",
                actual_converter.Convert(L"ひく", L"辞書を").front().text);
            commonime::ConversionSession committed_context_session;
            ExpectTrue(
                L"generated committed-context session begins",
                committed_context_session.Begin(
                    L"ひく", actual_converter, nullptr, L"ギターを"));
            ExpectEqual(
                L"generated committed-context session display",
                L"弾く",
                committed_context_session.DisplayText());
            commonime::ConversionSession contextual_sentence_session;
            ExpectTrue(
                L"generated contextual session begins",
                contextual_sentence_session.Begin(L"ぎたーをひく", actual_converter));
            ExpectEqual(
                L"generated contextual session display",
                L"ギターを弾く",
                contextual_sentence_session.DisplayText());
            {
                const std::array<std::wstring, 6> readings{
                    L"ぎたーをひく", L"じしょをひく", L"しゃしんをとる",
                    L"びょうきをなおす", L"ほんをよむ", L"えきにいく"};
                for (std::size_t i = 0; i < readings.size(); ++i) {
                    const auto path = learning_directory / (L"tail-" + std::to_wstring(i) + L".bin");
                    commonime::CandidateLearning learning{path, learning_mutex + L".tail"};
                    commonime::ConversionSession session;
                    ExpectTrue(L"tail learning begins", session.Begin(readings[i], actual_converter, &learning));
                    ExpectTrue(L"tail learning has two segments", session.SegmentCount() == 2);
                    const std::wstring head_reading{session.ActiveReading()};
                    const std::wstring head = session.ActiveCandidates()[session.SelectedCandidateIndex()].text;
                    ExpectTrue(L"move to unchanged head's tail", session.MoveActiveSegment(1));
                    ExpectTrue(L"choose alternative tail", session.SelectCandidate(1));
                    const std::wstring tail_reading{session.ActiveReading()};
                    const std::wstring tail = session.ActiveCandidates()[session.SelectedCandidateIndex()].text;
                    ExpectTrue(L"tail selection saved", session.LearnSelectedCandidates());
                    ExpectTrue(L"unchanged head is not learned", learning.LearnedCount(head_reading, head) == 0);
                    ExpectTrue(L"tail stored with unchanged head context", learning.LearnedCount(tail_reading, tail, head) == 1);
                    ExpectTrue(L"tail not learned globally", learning.LearnedCount(tail_reading, tail) == 0);
                    commonime::CandidateLearning reloaded{path, learning_mutex + L".tail"};
                    commonime::ConversionSession next;
                    ExpectTrue(L"persisted tail session begins", next.Begin(readings[i], actual_converter, &reloaded));
                    ExpectTrue(L"persisted tail focus", next.MoveActiveSegment(1));
                    ExpectEqual(L"persisted contextual tail ranks first", tail, next.ActiveCandidates().front().text);
                }
            }
            const std::filesystem::path contextual_learning_path =
                learning_directory / L"context-learning.bin";
            {
                commonime::CandidateLearning tail_learning{
                    learning_directory / L"tail-learning.bin", learning_mutex + L".Tail"};
                commonime::ConversionSession tail_session;
                ExpectTrue(L"tail-only learning begins", tail_session.Begin(
                    L"ぎたーをひく", actual_converter, &tail_learning));
                ExpectTrue(L"tail-only learning moves past unchanged prefix", tail_session.MoveActiveSegment(1));
                const auto& tail_candidates = tail_session.ActiveCandidates();
                const auto pull = std::ranges::find(tail_candidates, L"引く", &commonime::ConversionCandidate::text);
                ExpectTrue(L"tail alternative exists", pull != tail_candidates.end());
                if (pull != tail_candidates.end()) {
                    ExpectTrue(L"tail alternate selected", tail_session.SelectVisibleCandidate(
                        static_cast<std::size_t>(pull - tail_candidates.begin())));
                    ExpectTrue(L"tail-only correction learned", tail_session.LearnSelectedCandidates());
                    ExpectTrue(L"unchanged prefix supplies learning context",
                        tail_learning.LearnedCount(L"ひく", L"引く", L"ギターを") == 1);
                    ExpectTrue(L"tail correction is not global",
                        tail_learning.LearnedCount(L"ひく", L"引く") == 0);
                    ExpectTrue(L"unchanged prefix is not learned",
                        tail_learning.LearnedCount(L"ぎたーを", L"ギターを") == 0);
                    commonime::ConversionSession replay;
                    ExpectTrue(L"tail correction replays", replay.Begin(
                        L"ぎたーをひく", actual_converter, &tail_learning));
                    ExpectEqual(L"tail correction ranks first on replay", L"ギターを引く", replay.DisplayText());
                    auto other_context = actual_converter.Convert(L"ひく", L"ピアノを");
                    const auto other_default = other_context.front().text;
                    tail_learning.ReorderCached(L"ひく", other_context, L"ピアノを");
                    ExpectEqual(L"tail learning does not affect other context", other_default, other_context.front().text);
                }
            }
            commonime::CandidateLearning contextual_learning{
                contextual_learning_path, learning_mutex + L".Context"};
            const std::array<commonime::LearnedCandidate, 1> global_pull_learning{
                commonime::LearnedCandidate{L"ひく", L"引く"}};
            ExpectTrue(
                L"global pull learning saved",
                contextual_learning.Learn(global_pull_learning));
            auto contextual_preview = actual_converter.Convert(L"ひく", L"ギターを");
            contextual_learning.ReorderCached(L"ひく", contextual_preview, L"ギターを");
            ExpectEqual(L"cached preview protects semantic context from global learning",
                L"弾く", contextual_preview.front().text);
            commonime::ConversionSession globally_learned_contextual_session;
            ExpectTrue(
                L"globally learned contextual session begins",
                globally_learned_contextual_session.Begin(
                    L"ぎたーをひく", actual_converter, &contextual_learning));
            ExpectEqual(
                L"semantic context overrides unrelated global learning",
                L"ギターを弾く",
                globally_learned_contextual_session.DisplayText());
            const std::array<commonime::LearnedCandidate, 1> contextual_pull_learning{
                commonime::LearnedCandidate{L"ひく", L"引く", L"ギターを"}};
            ExpectTrue(
                L"contextual pull learning saved",
                contextual_learning.Learn(contextual_pull_learning));
            contextual_learning.ReorderCached(L"ひく", contextual_preview, L"ギターを");
            ExpectEqual(L"cached preview honors exact contextual learning",
                L"引く", contextual_preview.front().text);
            commonime::ConversionSession explicitly_learned_contextual_session;
            ExpectTrue(
                L"explicitly learned contextual session begins",
                explicitly_learned_contextual_session.Begin(
                    L"ぎたーをひく", actual_converter, &contextual_learning));
            ExpectEqual(
                L"explicit contextual learning overrides semantic default",
                L"ギターを引く",
                explicitly_learned_contextual_session.DisplayText());
            std::filesystem::remove_all(learning_directory, learning_error);
            expect_analysis(
                L"generated meeting sentence analysis",
                L"ともだちにあう",
                {L"友達に", L"会う"});
            expect_analysis(
                L"generated taking sentence analysis",
                L"しゃしんをとる",
                {L"写真を", L"撮る"});
            expect_analysis(
                L"generated fixing sentence analysis",
                L"びょうきをなおす",
                {L"病気を", L"治す"});
            expect_analysis(
                L"generated weather sentence analysis",
                L"あしたはあめです",
                {L"明日は", L"雨です"});
            expect_analysis(
                L"generated polite verb analysis",
                L"がっこうへいきます",
                {L"学校へ", L"行きます"});
            expect_analysis(
                L"generated negative past analysis",
                L"かれはこなかった",
                {L"彼は", L"来なかった"});
            commonime::ConversionSession negative_past_session;
            ExpectTrue(
                L"generated negative past session begins",
                negative_past_session.Begin(L"かれはこなかった", actual_converter));
            ExpectEqual(
                L"generated negative past session display",
                L"彼は来なかった",
                negative_past_session.DisplayText());
            expect_analysis(
                L"generated conjunctive dependent verb analysis",
                L"ほんをよんでいる",
                {L"本を", L"読んで", L"いる"});
            expect_analysis(
                L"generated adjectival noun analysis",
                L"しずかなへやです",
                {L"静かな", L"部屋です"});
            ExpectEqual(
                L"generated orphan na split penalty",
                L"女",
                actual_converter.Convert(L"おんな").front().text);
            ExpectEqual(
                L"generated orphan n split penalty",
                L"整頓",
                actual_converter.Convert(L"せいとん", L"はすっかり").front().text);
            ExpectEqual(
                L"generated sahen split penalty",
                L"反対した",
                actual_converter.Convert(L"はんたいした").front().text);
            ExpectEqual(
                L"generated productive sahen conversion",
                L"案内した",
                actual_converter.Convert(L"あんないした").front().text);
            ExpectEqual(
                L"generated volitional noun split penalty",
                L"上空を飛行中に私",
                actual_converter.Convert(
                    L"じょうくうをひこうちゅうにわたし").front().text);
            ExpectEqual(
                L"generated valid volitional construction",
                L"考えようと思う",
                actual_converter.Convert(L"かんがえようとおもう").front().text);
            expect_analysis(
                L"generated honorific request analysis",
                L"おねがいします",
                {L"お願いします"});
            expect_analysis(
                L"generated colloquial polite verb analysis",
                L"かいてます",
                {L"書いてます"});
            expect_analysis(
                L"generated ichidan connective polite analysis",
                L"たべてます",
                {L"食べてます"});
            expect_analysis(
                L"generated school term sentence analysis",
                L"あしたからにがっきのがっこうがはじまります",
                {L"明日から", L"二学期の", L"学校が", L"始まります"});
            expect_analysis(
                L"generated Tokyo concert sentence analysis",
                L"とうきょうにこんさーとをみにいった",
                // 観る is the usual kanji for watching a performance (2026-10-23 LM).
                {L"東京に", L"コンサートを", L"観に", L"行った"});
            expect_analysis(
                L"generated Kinokuniya bookstore sentence analysis",
                L"きのくにやしょてんでほんをたいりょうにかった",
                {L"紀伊國屋書店で", L"本を", L"大量に", L"買った"});
            expect_analysis(
                L"generated punctuation clause analysis",
                L"しゃしんをとる、びょうきをなおす。",
                {L"写真を", L"撮る、", L"病気を", L"治す。"});
            commonime::ConversionSession punctuation_session;
            ExpectTrue(
                L"punctuation conversion session begins",
                punctuation_session.Begin(
                    L"しゃしんをとる、びょうきをなおす。",
                    actual_converter));
            ExpectEqual(
                L"punctuation conversion session display",
                L"写真を撮る、病気を治す。",
                punctuation_session.DisplayText());
            const std::wstring long_reading =
                L"きょうはてんきですがあしたはがっこうへいきます"
                L"きょうはてんきですがあしたはがっこうへいきます"
                L"きょうはてんきですがあしたはがっこうへいきます"
                L"きょうはてんきですがあしたはがっこうへいきます";
            (void)actual_converter.SegmentReading(long_reading);
            const auto benchmark_start = std::chrono::steady_clock::now();
            std::vector<commonime::ReadingSegment> long_segments;
            for (int iteration = 0; iteration < 3; ++iteration) {
                long_segments = actual_converter.SegmentReading(long_reading);
            }
            const auto benchmark_milliseconds =
                std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now() - benchmark_start)
                    .count();
            std::size_t covered_length = 0;
            for (const commonime::ReadingSegment& segment : long_segments) {
                covered_length += segment.length;
            }
            ExpectTrue(
                L"long conversion covers complete reading",
                covered_length == long_reading.size());
            ExpectTrue(
                L"three warm long conversions finish within ten seconds",
                benchmark_milliseconds < 10000);
            std::wcout << L"Long conversion benchmark (3 warm runs): "
                       << benchmark_milliseconds << L" ms\n";
            commonime::ConversionSession honorific_request_session;
            ExpectTrue(
                L"generated honorific request session begins",
                honorific_request_session.Begin(L"おねがいします", actual_converter));
            ExpectEqual(
                L"generated honorific request session display",
                L"お願いします",
                honorific_request_session.DisplayText());
            commonime::ConversionSession generated_sentence_session;
            ExpectTrue(
                L"generated analyzed session begins",
                generated_sentence_session.Begin(L"あしたはあめです", actual_converter));
            ExpectEqual(
                L"generated analyzed session display",
                L"明日は雨です",
                generated_sentence_session.DisplayText());
            ExpectTrue(
                L"generated analyzed session segment count",
                generated_sentence_session.SegmentCount() == 2);

            // Real-dictionary same-line stem continuation tests.
            ExpectEqual(
                L"real dict: ku after sugo stays kana",
                L"く",
                actual_converter.Convert(L"く", L"すご").front().text);
            ExpectEqual(
                L"real dict: ku after sentence+sugo stays kana",
                L"く",
                actual_converter.Convert(L"く", L"今日はすご").front().text);
            ExpectEqual(
                L"real dict: ku after kanji stem 凄 stays kana",
                L"く",
                actual_converter.Convert(L"く", L"凄").front().text);
            ExpectEqual(
                L"real dict: ku after Shibuya still converts to 区",
                L"区",
                actual_converter.Convert(L"く", L"渋谷").front().text);
            ExpectEqual(
                L"real dict: i after tanoshi stays kana",
                L"い",
                actual_converter.Convert(L"い", L"たのし").front().text);
            commonime::ConversionSession live_continuation_session;
            ExpectTrue(
                L"real dict: live session after sugo begins",
                live_continuation_session.UpdateLive(L"く", actual_converter, nullptr, L"すご"));
            ExpectEqual(
                L"real dict: live session after sugo stays kana",
                L"く",
                live_continuation_session.DisplayText());

            // Short-katakana neural override guard regressions.
            ExpectEqual(
                L"real dict: herukamo converts to 減るかも",
                L"減るかも",
                actual_converter.Convert(L"へるかも").front().text);
            ExpectEqual(
                L"real dict: heru converts to 減る",
                L"減る",
                actual_converter.Convert(L"へる").front().text);
            ExpectEqual(
                L"real dict: neru converts to 寝る",
                L"寝る",
                actual_converter.Convert(L"ねる").front().text);
            ExpectEqual(
                L"real dict: nurukamo converts to 塗るかも",
                L"塗るかも",
                actual_converter.Convert(L"ぬるかも").front().text);
            ExpectEqual(
                L"real dict: horu converts to 掘る",
                L"掘る",
                actual_converter.Convert(L"ほる").front().text);
            ExpectEqual(
                L"real dict: basu still converts to バス",
                L"バス",
                actual_converter.Convert(L"ばす").front().text);
            ExpectEqual(
                L"real dict: biiruippaini still converts to ビール一杯に",
                L"ビール一杯に",
                actual_converter.Convert(L"びーるいっぱいに").front().text);
            ExpectEqual(
                L"real dict: taidona stays 態度な instead of タイド名",
                L"態度な",
                actual_converter.Convert(L"たいどな").front().text);

            // Clause-initial particle regressions without preceding context.
            ExpectEqual(
                L"real dict: wotooru without context starts with を",
                L"を通る",
                actual_converter.Convert(L"をとおる").front().text);
            ExpectEqual(
                L"real dict: wochikatte without context starts with を",
                L"を誓って",
                actual_converter.Convert(L"をちかって").front().text);
            ExpectEqual(
                L"real dict: noosusume without context starts with の",
                L"のおすすめ",
                actual_converter.Convert(L"のおすすめ").front().text);
            ExpectEqual(
                L"real dict: standalone を in SegmentReading stays を",
                L"を",
                actual_converter.SegmentReading(L"を").front().text);
            ExpectEqual(
                L"real dict: standalone です in SegmentReading stays です",
                L"です",
                actual_converter.SegmentReading(L"です").front().text);
            ExpectEqual(
                L"real dict: demiru without context stays で見る",
                L"で見る",
                actual_converter.Convert(L"でみる").front().text);
            ExpectEqual(
                L"real dict: madeiku without context stays まで行く",
                L"まで行く",
                actual_converter.Convert(L"までいく").front().text);
            ExpectEqual(
                L"real dict: kininaru uses 気 in Convert Top1",
                L"気になる",
                actual_converter.Convert(L"きになる").front().text);
            ExpectEqual(
                L"real dict: hawomigaku uses 歯 in Convert Top1",
                L"歯を磨く",
                actual_converter.Convert(L"はをみがく").front().text);
            ExpectEqual(
                L"real dict: tsukareta preserves verb stem 疲れ before た",
                L"疲れた",
                actual_converter.Convert(L"つかれた").front().text);
            ExpectEqual(
                L"real dict: hareta preserves verb stem 晴れ before た",
                L"晴れた",
                actual_converter.Convert(L"はれた").front().text);
            ExpectEqual(
                L"real dict: ooimashou avoids adjective + ましょう split",
                L"覆いましょう",
                actual_converter.Convert(L"おおいましょう").front().text);
            ExpectEqual(
                L"real dict: konnanna allows adjectival noun + な",
                L"困難な",
                actual_converter.Convert(L"こんなんな").front().text);
            ExpectEqual(
                L"real dict: amenanoni allows noun + な before の",
                L"雨なのに",
                actual_converter.Convert(L"あめなのに").front().text);
            ExpectEqual(
                L"real dict: shigotonandesu allows noun + な before ん",
                L"仕事なんです",
                actual_converter.Convert(L"しごとなんです").front().text);
            ExpectEqual(
                L"real dict: kaitemasu stays 書いてます",
                L"書いてます",
                actual_converter.Convert(L"かいてます").front().text);

            // UserSettings v3/v4 round-trip (hint delay, next-word prediction, UI language).
            {
                const std::filesystem::path temp_settings =
                    std::filesystem::temp_directory_path() / L"commonime_test_settings_v4.bin";
                std::error_code ec;
                std::filesystem::remove(temp_settings, ec);
                commonime::UserSettings custom;
                custom.live_conversion = true;
                custom.live_hint_delay_ms = 600;
                custom.next_word_prediction = false;
                custom.ui_language = 2;
                ExpectTrue(L"settings v4 save succeeds", custom.Save(temp_settings));
                const commonime::UserSettings loaded = commonime::UserSettings::Load(temp_settings);
                ExpectTrue(L"settings v4 round-trip matches", loaded == custom);
                ExpectTrue(L"ui_language=2 forces English UI", loaded.UseEnglishUi());
                commonime::UserSettings forced_ja = loaded;
                forced_ja.ui_language = 1;
                ExpectTrue(L"ui_language=1 forces Japanese UI", !forced_ja.UseEnglishUi());
                {
                    const std::array<std::uint32_t, 11> v3{3, 1, 1, 1, 3, 15, 0, 1, 1, 600, 0};
                    std::ofstream out(temp_settings, std::ios::binary | std::ios::trunc);
                    out.write(reinterpret_cast<const char*>(v3.data()), sizeof(v3));
                }
                const commonime::UserSettings loaded_v3 = commonime::UserSettings::Load(temp_settings);
                ExpectTrue(L"v3 settings remain readable with ui_language=0",
                           loaded_v3.live_conversion && loaded_v3.live_hint_delay_ms == 600 &&
                           !loaded_v3.next_word_prediction && loaded_v3.ui_language == 0);
                std::filesystem::remove(temp_settings, ec);
            }

            // UserDictionary exact conversion, prefix prediction, and TSV export/import.
            {
                const std::filesystem::path temp_dict =
                    std::filesystem::temp_directory_path() / L"commonime_test_userdict.tsv";
                const std::filesystem::path temp_export =
                    std::filesystem::temp_directory_path() / L"commonime_test_userdict_export.tsv";
                std::error_code ec;
                std::filesystem::remove(temp_dict, ec);
                std::filesystem::remove(temp_export, ec);
                {
                    commonime::UserDictionary user_dict(temp_dict, {});
                    ExpectTrue(
                        L"user dict adds custom entry",
                        user_dict.AddEntry({L"めーるあどれす", L"user@example.com", L"短縮よみ"}));
                    ExpectTrue(
                        L"user dict adds proper noun entry",
                        user_dict.AddEntry({L"まんぷく", L"満腹一郎", L"固有名詞"}));
                    actual_converter.SetUserDictionary(&user_dict);
                    ExpectEqual(
                        L"user dict exact convert hits #1",
                        L"user@example.com",
                        actual_converter.Convert(L"めーるあどれす").front().text);
                    const auto predicted = actual_converter.Predict(L"めーる", 4);
                    ExpectTrue(
                        L"user dict prefix prediction hits #1",
                        !predicted.empty() && predicted.front().text == L"user@example.com");
                    ExpectTrue(L"user dict export succeeds", user_dict.ExportTsv(temp_export));
                    ExpectTrue(
                        L"user dict removes entry",
                        user_dict.RemoveEntry(L"めーるあどれす", L"user@example.com"));
                    ExpectTrue(
                        L"user dict entry removed from lookup",
                        user_dict.LookupExact(L"めーるあどれす").empty());
                    std::size_t added = 0;
                    ExpectTrue(L"user dict import succeeds", user_dict.ImportTsv(temp_export, &added));
                    ExpectTrue(L"user dict import restored 1 entry", added == 1);
                    actual_converter.SetUserDictionary(nullptr);
                }
                std::filesystem::remove(temp_dict, ec);
                std::filesystem::remove(temp_export, ec);
            }

            // Post-commit next-word prediction.
            {
                const auto next_arigatou = actual_converter.PredictNext(L"ありがとう", 4);
                ExpectTrue(L"PredictNext returns candidates after ありがとう", !next_arigatou.empty());
                ExpectTrue(
                    L"PredictNext includes ございます after ありがとう",
                    std::ranges::any_of(next_arigatou, [](const auto& candidate) {
                        return candidate.text.starts_with(L"ございま");
                    }));
                ExpectTrue(
                    L"PredictNext returns empty after sentence period",
                    actual_converter.PredictNext(L"ありがとう。", 4).empty());
                ExpectTrue(
                    L"PredictNext returns empty after trailing space",
                    actual_converter.PredictNext(L"ありがとう ", 4).empty());
            }

            // Step 1 & 2: mid-sentence prefixes, unknown prolonged katakana, and long-clause refinement.
            ExpectEqual(
                L"real dict: mid-sentence prefix 不 in 議員の不逮捕特権",
                L"議員の不逮捕特権",
                actual_converter.Convert(L"ぎいんのふたいほとっけん").front().text);
            ExpectEqual(
                L"real dict: mid-sentence prefix 副 in 合併後は副市長",
                L"合併後は副市長",
                actual_converter.Convert(L"がっぺいごはふくしちょう").front().text);
            ExpectEqual(
                L"real dict: unknown katakana with prolonged mark ハーゾグ監督が",
                L"ハーゾグ監督が",
                actual_converter.Convert(L"はーぞぐかんとくが").front().text);
            const std::filesystem::path topic_path =
                std::filesystem::path(arguments[1]).parent_path() /
                L"commonime-topic-embeddings.bin";
            if (std::filesystem::exists(topic_path)) {
                const auto topic_bytes = ReadBinaryFile(topic_path);
                ExpectTrue(
                    L"topic embeddings load",
                    actual_converter.ResetTopicEmbeddings(
                        std::span<const std::byte>(topic_bytes)));
                ExpectTrue(
                    L"topic embeddings active",
                    actual_converter.HasTopicEmbeddings());
            }
            const std::filesystem::path transformer_path =
                std::filesystem::path(arguments[1]).parent_path() /
                L"commonime-transformer-reranker.bin";
            if (std::filesystem::exists(transformer_path)) {
                const auto transformer_bytes = ReadBinaryFile(transformer_path);
                ExpectTrue(
                    L"transformer reranker loads",
                    actual_converter.ResetTransformerReranker(
                        std::span<const std::byte>(transformer_bytes)));
                ExpectTrue(
                    L"transformer reranker active",
                    actual_converter.HasTransformerReranker());
                ExpectEqual(
                    L"distilled transformer preserves 議員の不逮捕特権",
                    L"議員の不逮捕特権",
                    actual_converter.Convert(L"ぎいんのふたいほとっけん").front().text);
                ExpectEqual(
                    L"distilled transformer preserves ハーゾグ監督が",
                    L"ハーゾグ監督が",
                    actual_converter.Convert(L"はーぞぐかんとくが").front().text);
                ExpectEqual(
                    L"unknown katakana does not swallow preceding particle の (友人のデニース)",
                    L"友人のデニース",
                    actual_converter.Convert(L"ゆうじんのでにーす").front().text);
                ExpectEqual(
                    L"unknown katakana does not swallow preceding particle の (友達のデニース)",
                    L"友達のデニース",
                    actual_converter.Convert(L"ともだちのでにーす").front().text);
                {
                    commonime::ConversionSession live_sess;
                    ExpectTrue(
                        L"UpdateLiveWhole converts punctuated sentence",
                        live_sess.UpdateLiveWhole(L"きょうは、いいてんきです。", actual_converter, nullptr, L"") &&
                        live_sess.DisplayText() != L"きょうは、いいてんきです。" &&
                        live_sess.DisplayText().ends_with(L"。"));
                    ExpectTrue(
                        L"UpdateLiveWhole uses preceding-sentence topic across 。",
                        live_sess.UpdateLiveWhole(
                            L"しこうがかわった。",
                            actual_converter,
                            nullptr,
                            L"年を取って甘いものより辛いものを好むようになった。") &&
                        live_sess.DisplayText() == L"嗜好が変わった。");
                }
                {
                    const auto kome = actual_converter.Convert(L"こめ");
                    ExpectTrue(
                        L"reading-to-symbol: こめ includes ※ on page 1 without displacing #1",
                        !kome.empty() && kome.front().text != L"※" &&
                        std::ranges::any_of(kome, [](const auto& c) { return c.text == L"※"; }));
                    const auto kakko = actual_converter.Convert(L"かっこ");
                    ExpectTrue(
                        L"reading-to-symbol: かっこ includes 【】",
                        std::ranges::any_of(kakko, [](const auto& c) { return c.text == L"【】"; }));
                    const auto ari = actual_converter.Suggest(
                        L"あり", actual_converter.Convert(L"あり"), {}, false);
                    ExpectTrue(
                        L"common phrase prediction: あり suggests ありがとうございます",
                        std::ranges::any_of(ari, [](const auto& c) {
                            return c.text == L"ありがとうございます";
                        }));
                    const auto yoro = actual_converter.Suggest(
                        L"よろし", actual_converter.Convert(L"よろし"), {}, false);
                    ExpectTrue(
                        L"common phrase prediction: よろし suggests よろしくお願いします",
                        std::ranges::any_of(yoro, [](const auto& c) {
                            return c.text == L"よろしくお願いします";
                        }));
                    commonime::ConversionSession live_phrase;
                    ExpectTrue(
                        L"live hint popup surfaces よろしくお願いします for よろ in top 4",
                        live_phrase.UpdateLiveWhole(L"よろ", actual_converter, nullptr, L"") &&
                        live_phrase.VisibleActiveCandidates().size() >= 3 &&
                        (live_phrase.VisibleActiveCandidates()[1].text == L"よろしくお願いします" ||
                         live_phrase.VisibleActiveCandidates()[2].text == L"よろしくお願いします"));
                }
                ExpectEqual(
                    L"distilled transformer preserves ギターを弾く",
                    L"弾く",
                    actual_converter.Convert(L"ひく", L"ギターを").front().text);
                const auto kyou = actual_converter.Convert(L"きょう");
                ExpectEqual(L"dynamic date preserves 今日 Top 1", L"今日", kyou.front().text);
                ExpectTrue(
                    L"dynamic date inserts YYYY年M月D日 on first page",
                    kyou.size() >= 4 &&
                        std::ranges::any_of(
                            std::span(kyou).first((std::min)(kyou.size(), std::size_t{5})),
                            [](const auto& c) {
                                return c.text.find(L"年") != std::wstring::npos &&
                                       c.text.find(L"月") != std::wstring::npos &&
                                       c.text.find(L"日") != std::wstring::npos;
                            }));
                const auto ima = actual_converter.Convert(L"いま");
                ExpectEqual(L"dynamic time preserves 今 Top 1", L"今", ima.front().text);
                ExpectTrue(
                    L"dynamic time inserts HH:MM on first page",
                    ima.size() >= 3 &&
                        std::ranges::any_of(
                            std::span(ima).first((std::min)(ima.size(), std::size_t{5})),
                            [](const auto& c) { return c.text.find(L':') != std::wstring::npos; }));
                const auto nichiji = actual_converter.Convert(L"にちじ");
                ExpectTrue(
                    L"dynamic datetime includes space-separated date and time",
                    std::ranges::any_of(nichiji, [](const auto& c) {
                        return c.text.find(L'/') != std::wstring::npos &&
                               c.text.find(L':') != std::wstring::npos;
                    }));
                for (const std::wstring_view finished : {
                         L"ありがとうございました", L"ありがとうございます", L"よろしくお願いします",
                         L"お疲れ様でした", L"確認しました", L"大丈夫です", L"いいですね", L"行くよ",
                         L"そうだね", L"分かりました", L"食べました", L"こんにちは", L"確認した",
                         L"ありがとう…", L"ありがとう😊"}) {
                    ExpectTrue(
                        L"next-word suppressed after sentence ending",
                        actual_converter.PredictNext(finished).empty());
                }
                const auto thanks_next = actual_converter.PredictNext(L"ありがとう");
                ExpectTrue(
                    L"next-word after ありがとう filters low-confidence noise",
                    std::ranges::none_of(thanks_next, [](const auto& c) {
                        return c.text == L"セール" || c.text == L"浜村";
                    }));
                const auto apology_next = actual_converter.PredictNext(L"申し訳");
                ExpectTrue(
                    L"next-word after 申し訳 suggests ありません/ございません",
                    std::ranges::any_of(apology_next, [](const auto& c) {
                        return c.text.starts_with(L"ありません") ||
                               c.text.starts_with(L"ございません");
                    }));
                commonime::ConversionSession live_whole;
                ExpectTrue(
                    L"whole-unit live conversion begins as single segment",
                    live_whole.UpdateLiveWhole(L"ぎいんのふたいほとっけん", actual_converter));
                ExpectTrue(
                    L"whole-unit live conversion keeps whole reading in one segment",
                    live_whole.SegmentCount() == 1 &&
                        live_whole.ActiveReading() == L"ぎいんのふたいほとっけん" &&
                        live_whole.DisplayText() == L"議員の不逮捕特権");
            }
        }
    }

    if (failures != 0) {
        std::wcerr << failures << L" test(s) failed.\n";
        return 1;
    }

    std::wcout << L"All RomajiComposer tests passed.\n";
    return 0;
}
