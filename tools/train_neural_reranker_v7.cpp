// Multi-domain Neural Reranker v7 (CINN0007) trainer in pure C++20.
// Compile: cl /O2 /std:c++20 /EHsc /W4 /utf-8 tools/train_neural_reranker_v7.cpp /Fe:build/rerank/train_neural_reranker_v7.exe

#define NOMINMAX
#include <Windows.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <cwctype>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <map>
#include <numeric>
#include <random>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace {

constexpr std::size_t kRerankerFeatureCount = 6;
constexpr std::size_t kNumericCount = 22;
constexpr std::size_t kGateFeatureCount = 12;
constexpr std::size_t kMaximumNeuralContextLength = 16;
constexpr std::uint32_t kNeuralGateProtectLinearKana = 1U;
constexpr std::uint32_t kNeuralGateLearnedCandidateGroup = 2U;
constexpr std::uint32_t kNeuralGateProtectWinnerAndRerankTail = 4U;
constexpr std::uint8_t kPosPrefix = 8;
constexpr std::uint8_t kPosNoun = 1;
constexpr std::uint8_t kDetailNounGeneral = 1;
constexpr std::uint8_t kDetailNounVerbal = 2;
constexpr std::uint8_t kDetailNounAdjectival = 3;
constexpr std::uint8_t kDetailNounProper = 4;

[[nodiscard]] bool IsNominalDetail(std::uint8_t detail) noexcept {
    return detail == kDetailNounGeneral || detail == kDetailNounVerbal ||
           detail == kDetailNounAdjectival || detail == kDetailNounProper;
}

[[nodiscard]] std::string HexDecode(std::string_view hex) {
    std::string out;
    out.reserve(hex.size() / 2);
    auto nibble = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return 0;
    };
    for (std::size_t i = 0; i + 1 < hex.size(); i += 2) {
        out.push_back(static_cast<char>((nibble(hex[i]) << 4) | nibble(hex[i + 1])));
    }
    return out;
}

[[nodiscard]] std::string ToUtf8(std::wstring_view text) {
    if (text.empty()) return {};
    const int src_len = static_cast<int>(text.size());
    const int req = WideCharToMultiByte(
        CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), src_len, nullptr, 0, nullptr, nullptr);
    if (req <= 0) return {};
    std::string out(static_cast<std::size_t>(req), '\0');
    if (WideCharToMultiByte(
            CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), src_len, out.data(), req, nullptr, nullptr) != req) {
        return {};
    }
    return out;
}

[[nodiscard]] std::wstring FromUtf8(std::string_view text) {
    if (text.empty()) return {};
    const int src_len = static_cast<int>(text.size());
    const int req = MultiByteToWideChar(
        CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), src_len, nullptr, 0);
    if (req <= 0) return {};
    std::wstring out(static_cast<std::size_t>(req), L'\0');
    if (MultiByteToWideChar(
            CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), src_len, out.data(), req) != req) {
        return {};
    }
    return out;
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
    for (std::size_t pos = 0; pos < encoded.size();) {
        const unsigned char lead = static_cast<unsigned char>(encoded[pos]);
        std::size_t width = 1;
        if ((lead & 0xf8U) == 0xf0U) width = 4;
        else if ((lead & 0xf0U) == 0xe0U) width = 3;
        else if ((lead & 0xe0U) == 0xc0U) width = 2;
        width = (std::min)(width, encoded.size() - pos);
        characters.emplace_back(encoded.substr(pos, width));
        pos += width;
    }
    characters.emplace_back("$");
    return characters;
}

template <typename Callback>
void ForEachCodePoint(std::wstring_view text, Callback callback) {
    for (std::size_t index = 0; index < text.size(); ++index) {
        std::uint32_t cp = static_cast<std::uint32_t>(text[index]);
        if (cp >= 0xd800U && cp <= 0xdbffU && index + 1 < text.size()) {
            const std::uint32_t low = static_cast<std::uint32_t>(text[index + 1]);
            if (low >= 0xdc00U && low <= 0xdfffU) {
                cp = 0x10000U + ((cp - 0xd800U) << 10U) + (low - 0xdc00U);
                ++index;
            }
        }
        callback(cp);
    }
}

[[nodiscard]] std::size_t UnicodeLength(std::wstring_view text) noexcept {
    std::size_t length = 0;
    ForEachCodePoint(text, [&length](std::uint32_t) { ++length; });
    return length;
}

[[nodiscard]] float KanjiRatio(std::wstring_view text) noexcept {
    std::size_t length = 0, kanji = 0;
    ForEachCodePoint(text, [&](std::uint32_t cp) {
        ++length;
        if ((cp >= 0x3400U && cp <= 0x4dbfU) || (cp >= 0x4e00U && cp <= 0x9fffU) ||
            (cp >= 0xf900U && cp <= 0xfaffU)) {
            ++kanji;
        }
    });
    return length == 0 ? 0.0F : static_cast<float>(kanji) / static_cast<float>(length);
}

[[nodiscard]] std::size_t MaximumKatakanaRun(std::wstring_view text) noexcept {
    std::size_t current = 0;
    std::size_t maximum = 0;
    for (wchar_t ch : text) {
        const std::uint32_t cp = static_cast<std::uint32_t>(ch);
        if ((cp >= 0x30a1U && cp <= 0x30faU) || cp == 0x30fcU) {
            ++current;
            maximum = (std::max)(maximum, current);
        } else {
            current = 0;
        }
    }
    return maximum;
}

[[nodiscard]] float KatakanaRatio(std::wstring_view text) noexcept {
    std::size_t length = 0, kata = 0;
    ForEachCodePoint(text, [&](std::uint32_t cp) {
        ++length;
        if ((cp >= 0x30a1U && cp <= 0x30faU) || cp == 0x30fcU) ++kata;
    });
    return length == 0 ? 0.0F : static_cast<float>(kata) / static_cast<float>(length);
}

[[nodiscard]] float HiraganaRatio(std::wstring_view text) noexcept {
    std::size_t length = 0, hira = 0;
    ForEachCodePoint(text, [&](std::uint32_t cp) {
        ++length;
        if (cp >= 0x3041U && cp <= 0x3096U) ++hira;
    });
    return length == 0 ? 0.0F : static_cast<float>(hira) / static_cast<float>(length);
}

[[nodiscard]] std::wstring_view RelevantContextSuffix(std::wstring_view text) noexcept {
    const std::size_t boundary = text.find_last_of(L"。！？!?；;\n\r\u2028\u2029");
    if (boundary != std::wstring_view::npos) {
        text.remove_prefix(boundary + 1);
    }
    while (!text.empty() && std::iswspace(text.back()) != 0) text.remove_suffix(1);
    while (!text.empty() && std::iswspace(text.front()) != 0) text.remove_prefix(1);
    return text;
}

[[nodiscard]] std::wstring_view NeuralContextSuffix(std::wstring_view text) noexcept {
    text = RelevantContextSuffix(text);
    if (text.size() > kMaximumNeuralContextLength) {
        text.remove_prefix(text.size() - kMaximumNeuralContextLength);
    }
    return text;
}

void AddHashedNgramsIndependent(
    std::vector<float>& values, char ns, std::wstring_view text) {
    const std::vector<std::string> chars = Utf8Characters(text);
    const std::size_t n = chars.size();
    const std::size_t count =
        (n >= 1 ? n : 0) + (n >= 2 ? n - 1 : 0) + (n >= 3 ? n - 2 : 0);
    if (count == 0) return;
    const float scale = 1.0F / std::sqrt(static_cast<float>(count));
    for (std::size_t w = 1; w <= 3; ++w) {
        if (n < w) continue;
        for (std::size_t s = 0; s + w <= n; ++s) {
            std::string tok;
            tok.reserve(16);
            tok.push_back(ns);
            tok.push_back(static_cast<char>('0' + w));
            tok.push_back(':');
            for (std::size_t i = s; i < s + w; ++i) tok.append(chars[i]);
            const std::uint32_t v = Crc32(tok);
            const std::uint32_t sg = Crc32("sign:" + tok);
            values[v % values.size()] += (sg & 1U) != 0 ? scale : -scale;
        }
    }
}

void AddCrossBoundaryHashes(
    std::vector<float>& values,
    const std::vector<std::string>& ctx_chars,
    std::wstring_view surface) {
    if (ctx_chars.size() <= 2 || surface.empty()) return;
    const std::vector<std::string> surf_chars = Utf8Characters(surface);
    if (surf_chars.size() <= 2) return;
    const std::size_t clen = ctx_chars.size() - 2;
    const std::size_t slen = surf_chars.size() - 2;
    const std::size_t mc = (std::min)(clen, std::size_t{2});
    const std::size_t ms = (std::min)(slen, std::size_t{2});
    const float scale = 1.0F / std::sqrt(static_cast<float>(mc * ms));
    for (std::size_t cl = 1; cl <= mc; ++cl) {
        for (std::size_t sl = 1; sl <= ms; ++sl) {
            std::string tok("x:");
            for (std::size_t ci = 1 + clen - cl; ci <= clen; ++ci) tok.append(ctx_chars[ci]);
            tok.push_back('|');
            for (std::size_t si = 1; si <= sl; ++si) tok.append(surf_chars[si]);
            const std::uint32_t v = Crc32(tok);
            const std::uint32_t sg = Crc32("sign:" + tok);
            values[v % values.size()] += (sg & 1U) != 0 ? scale : -scale;
        }
    }
}

[[nodiscard]] bool IsNominalCompoundStructure(std::wstring_view structure) noexcept {
    if (structure.size() != 22 || structure[0] != 0xe002) return false;
    return structure[7] == 0xef01 && structure[8] == 0xe140 + kPosPrefix &&
           structure[9] == 0xe140 + kPosNoun && structure[10] == 0xef02 &&
           IsNominalDetail(static_cast<std::uint8_t>(structure[12] - 0xe180));
}

struct SparseEntry {
    std::uint16_t index;
    float value;
};

struct Candidate {
    std::wstring surface;
    std::wstring structure;
    std::array<std::int64_t, kRerankerFeatureCount> raw_features{};
    std::array<float, kNumericCount> numeric{};
    std::vector<SparseEntry> sparse_hash;
    float linear_score = 0.0F;
    bool nominal_compound = false;
    bool equals_reading = false;
    float kanji_ratio = 0.0F;
    std::size_t unicode_len = 0;
};

struct Group {
    std::string split;
    std::string domain;
    std::wstring reading;
    std::wstring context;
    std::size_t target_idx = 0;
    std::size_t linear_winner = 0;
    float sample_weight = 1.0F;
    std::size_t reading_ulen = 0;
    std::size_t context_ulen = 0;
    std::vector<Candidate> candidates;
};

struct LinearModel {
    std::array<float, kRerankerFeatureCount> weights{1.0F, 1.0F, 1.0F, 1.0F, 1.0F, 1.0F};
};

LinearModel LoadLinearReranker(const std::string& path) {
    LinearModel model;
    std::ifstream in(path, std::ios::binary);
    if (!in) return model;
    std::vector<char> buf((std::istreambuf_iterator<char>(in)), {});
    if (buf.size() >= 28 && std::memcmp(buf.data(), "CIRANK01", 8) == 0) {
        for (std::size_t i = 0; i < kRerankerFeatureCount; ++i) {
            std::int16_t w = 256;
            std::memcpy(&w, buf.data() + 16 + i * 2, 2);
            model.weights[i] = static_cast<float>(w) / 256.0F;
        }
    }
    return model;
}

void SaveLinearReranker(const std::string& path, const std::array<std::int16_t, kRerankerFeatureCount>& q) {
    std::ofstream out(path, std::ios::binary);
    const char magic[8] = {'C', 'I', 'R', 'A', 'N', 'K', '0', '1'};
    const std::uint32_t ver = 1;
    const std::uint32_t count = static_cast<std::uint32_t>(kRerankerFeatureCount);
    out.write(magic, 8);
    out.write(reinterpret_cast<const char*>(&ver), 4);
    out.write(reinterpret_cast<const char*>(&count), 4);
    out.write(reinterpret_cast<const char*>(q.data()), sizeof(std::int16_t) * kRerankerFeatureCount);
}

std::vector<std::string_view> Split(std::string_view s, char delim) {
    std::vector<std::string_view> parts;
    std::size_t start = 0;
    while (true) {
        const std::size_t pos = s.find(delim, start);
        if (pos == std::string_view::npos) {
            parts.push_back(s.substr(start));
            break;
        }
        parts.push_back(s.substr(start, pos - start));
        start = pos + 1;
    }
    return parts;
}

std::vector<Group> LoadDataset(const std::string& path) {
    std::vector<Group> groups;
    std::ifstream in(path);
    if (!in) {
        std::cerr << "Failed to open dataset: " << path << "\n";
        return groups;
    }
    std::string line;
    while (std::getline(in, line)) {
        if (line.empty()) continue;
        auto cols = Split(line, '\t');
        if (cols.size() < 6) continue;
        Group g;
        g.split = std::string(cols[0]);
        g.domain = std::string(cols[1]);
        g.reading = FromUtf8(HexDecode(cols[2]));
        g.context = FromUtf8(HexDecode(cols[3]));
        g.target_idx = static_cast<std::size_t>(std::stoull(std::string(cols[4])));
        g.reading_ulen = UnicodeLength(g.reading);
        g.context_ulen = UnicodeLength(NeuralContextSuffix(g.context));
        g.candidates.reserve(cols.size() - 5);
        for (std::size_t i = 5; i < cols.size(); ++i) {
            auto parts = Split(cols[i], ':');
            if (parts.size() < 3) continue;
            Candidate c;
            c.surface = FromUtf8(HexDecode(parts[0]));
            c.structure = FromUtf8(HexDecode(parts[2]));
            auto fparts = Split(parts[1], ',');
            if (fparts.size() != kRerankerFeatureCount) continue;
            for (std::size_t f = 0; f < kRerankerFeatureCount; ++f) {
                c.raw_features[f] = std::stoll(std::string(fparts[f]));
            }
            c.nominal_compound = IsNominalCompoundStructure(c.structure);
            c.equals_reading = (c.surface == g.reading);
            c.kanji_ratio = KanjiRatio(c.surface);
            c.unicode_len = UnicodeLength(c.surface);
            g.candidates.push_back(std::move(c));
        }
        if (g.candidates.empty() || g.target_idx >= g.candidates.size()) continue;
        if (g.candidates.size() < 2 && g.split != "regression") continue;

        float w = 1.0F;
        if (g.domain == "supplemental" || g.domain == "daily") w = 1.35F;
        else if (g.domain == "regression") w = 2.5F;
        if (!NeuralContextSuffix(g.context).empty()) w *= 1.15F;
        g.sample_weight = w;

        groups.push_back(std::move(g));
    }
    return groups;
}

float ComputeLinearBaseScale(
    const std::vector<Group>& groups,
    const std::vector<std::size_t>& train_indices,
    const std::array<float, kRerankerFeatureCount>& lin_w) {
    double sum = 0.0, sum_sq = 0.0;
    std::size_t n = 0;
    for (std::size_t gi : train_indices) {
        for (const Candidate& c : groups[gi].candidates) {
            double s = 0.0;
            for (std::size_t f = 0; f < kRerankerFeatureCount; ++f) {
                s += static_cast<double>(c.raw_features[f]) * lin_w[f];
            }
            sum += s;
            sum_sq += s * s;
            ++n;
        }
    }
    const double mean = sum / std::max<std::size_t>(1, n);
    const double var = std::max(1.0, sum_sq / std::max<std::size_t>(1, n) - mean * mean);
    return static_cast<float>(std::clamp(std::sqrt(var), 1000.0, 50000.0));
}

void OptimizeLinearWeights(
    const std::vector<Group>& groups,
    const std::vector<std::size_t>& train_indices,
    const std::vector<std::size_t>& val_indices,
    LinearModel& model,
    const std::string& save_path) {
    auto eval_linear = [&](const std::vector<std::size_t>& idxs,
                           const std::array<float, kRerankerFeatureCount>& w) {
        std::size_t ok = 0;
        for (std::size_t gi : idxs) {
            const Group& g = groups[gi];
            std::size_t best = 0;
            float best_s = std::numeric_limits<float>::infinity();
            for (std::size_t k = 0; k < g.candidates.size(); ++k) {
                float s = 0.0F;
                for (std::size_t f = 0; f < kRerankerFeatureCount; ++f) {
                    s += static_cast<float>(g.candidates[k].raw_features[f]) * w[f];
                }
                if (s < best_s || (s == best_s && g.candidates[k].surface < g.candidates[best].surface)) {
                    best_s = s;
                    best = k;
                }
            }
            if (best == g.target_idx) ++ok;
        }
        return static_cast<double>(ok) / std::max<std::size_t>(1, idxs.size());
    };

    const double base_val = eval_linear(val_indices, model.weights);
    std::cout << std::fixed << std::setprecision(4)
              << "[Linear] Initial val Top1 = " << base_val * 100.0 << "% weights=[";
    for (std::size_t f = 0; f < kRerankerFeatureCount; ++f) {
        if (f) std::cout << ", ";
        std::cout << model.weights[f];
    }
    std::cout << "]\n";

    std::array<float, kRerankerFeatureCount> w = model.weights;
    std::array<float, kRerankerFeatureCount> m{}, v{};
    const float scale = 1.0F / 6000.0F;
    const float lr = 0.02F;
    const float reg = 0.05F;
    std::array<float, kRerankerFeatureCount> best_w = w;
    double best_val = base_val;

    for (int step = 1; step <= 250; ++step) {
        std::array<double, kRerankerFeatureCount> grad{};
        double total_w = 0.0;
        for (std::size_t gi : train_indices) {
            const Group& g = groups[gi];
            std::vector<double> logits(g.candidates.size());
            double max_l = -1e30;
            for (std::size_t k = 0; k < g.candidates.size(); ++k) {
                double s = 0.0;
                for (std::size_t f = 0; f < kRerankerFeatureCount; ++f) {
                    s += static_cast<double>(g.candidates[k].raw_features[f]) * w[f] * scale;
                }
                logits[k] = -s;
                max_l = (std::max)(max_l, logits[k]);
            }
            double sum_exp = 0.0;
            for (double& l : logits) {
                l = std::exp(l - max_l);
                sum_exp += l;
            }
            const double sw = g.sample_weight;
            total_w += sw;
            for (std::size_t k = 0; k < g.candidates.size(); ++k) {
                const double p = logits[k] / sum_exp;
                const double coeff = sw * ((k == g.target_idx ? 1.0 : 0.0) - p) * scale;
                for (std::size_t f = 0; f < kRerankerFeatureCount; ++f) {
                    grad[f] += coeff * static_cast<double>(g.candidates[k].raw_features[f]);
                }
            }
        }
        for (std::size_t f = 0; f < kRerankerFeatureCount; ++f) {
            float gf = static_cast<float>(grad[f] / std::max(1.0, total_w)) +
                       reg * (w[f] - model.weights[f]);
            m[f] = 0.9F * m[f] + 0.1F * gf;
            v[f] = 0.999F * v[f] + 0.001F * gf * gf;
            const float mh = m[f] / (1.0F - std::pow(0.9F, static_cast<float>(step)));
            const float vh = v[f] / (1.0F - std::pow(0.999F, static_cast<float>(step)));
            w[f] = std::clamp(w[f] - lr * mh / (std::sqrt(vh) + 1e-8F), 0.15F, 4.0F);
        }
        // Keep weight[0] normalized near 1.0 to preserve score scale
        const float norm = w[0];
        if (norm > 0.0F) {
            for (float& x : w) x /= norm;
        }
        if (step % 25 == 0) {
            std::array<std::int16_t, kRerankerFeatureCount> q{};
            std::array<float, kRerankerFeatureCount> qf{};
            for (std::size_t f = 0; f < kRerankerFeatureCount; ++f) {
                q[f] = static_cast<std::int16_t>(std::clamp(std::lround(w[f] * 256.0F), 32L, 1024L));
                qf[f] = static_cast<float>(q[f]) / 256.0F;
            }
            const double val_acc = eval_linear(val_indices, qf);
            if (val_acc > best_val + 0.0015) {
                best_val = val_acc;
                best_w = qf;
            }
        }
    }
    if (best_val > base_val + 0.0015) {
        std::array<std::int16_t, kRerankerFeatureCount> q{};
        for (std::size_t f = 0; f < kRerankerFeatureCount; ++f) {
            q[f] = static_cast<std::int16_t>(std::lround(best_w[f] * 256.0F));
        }
        if (!save_path.empty()) SaveLinearReranker(save_path, q);
        model.weights = best_w;
        std::cout << "[Linear] Adopted improved val Top1 = " << best_val * 100.0
                  << "% (+" << (best_val - base_val) * 100.0 << "pt) weights=[";
        for (std::size_t f = 0; f < kRerankerFeatureCount; ++f) {
            if (f) std::cout << ", ";
            std::cout << model.weights[f];
        }
        std::cout << "]\n";
    } else {
        std::cout << "[Linear] Kept existing weights (candidate best=" << best_val * 100.0 << "%)\n";
    }
}

void ExtractFeatures(
    std::vector<Group>& groups,
    const std::vector<std::size_t>& train_mlp_indices,
    const std::array<float, kRerankerFeatureCount>& lin_w,
    float base_scale,
    std::uint32_t hash_dim,
    std::array<float, kNumericCount>& out_mean,
    std::array<float, kNumericCount>& out_std) {
    std::vector<float> shared_hash(hash_dim, 0.0F);
    std::vector<float> cand_hash(hash_dim, 0.0F);

    for (Group& g : groups) {
        const std::size_t n = g.candidates.size();
        std::array<std::int64_t, kRerankerFeatureCount> min_feat;
        min_feat.fill((std::numeric_limits<std::int64_t>::max)());
        for (std::size_t k = 0; k < n; ++k) {
            float installed = 0.0F;
            for (std::size_t f = 0; f < kRerankerFeatureCount; ++f) {
                installed += static_cast<float>(g.candidates[k].raw_features[f]) * lin_w[f];
                min_feat[f] = (std::min)(min_feat[f], g.candidates[k].raw_features[f]);
            }
            g.candidates[k].linear_score = installed / base_scale;
        }
        std::vector<std::size_t> order(n);
        std::iota(order.begin(), order.end(), 0);
        std::ranges::sort(order, [&](std::size_t a, std::size_t b) {
            if (g.candidates[a].linear_score != g.candidates[b].linear_score) {
                return g.candidates[a].linear_score < g.candidates[b].linear_score;
            }
            return g.candidates[a].surface < g.candidates[b].surface;
        });
        g.linear_winner = order.front();
        const float min_linear = g.candidates[g.linear_winner].linear_score;
        const std::size_t win_len = g.candidates[g.linear_winner].unicode_len;
        std::vector<float> rank_norm(n, 0.0F);
        if (n > 1) {
            const float denom = static_cast<float>(n - 1);
            for (std::size_t r = 0; r < n; ++r) rank_norm[order[r]] = static_cast<float>(r) / denom;
        }

        const float rlen_feat =
            static_cast<float>((std::min)(g.reading_ulen, std::size_t{48})) / 24.0F;
        const std::wstring_view nctx = NeuralContextSuffix(g.context);
        const std::vector<std::string> ctx_chars =
            nctx.empty() ? std::vector<std::string>{} : Utf8Characters(nctx);

        std::fill(shared_hash.begin(), shared_hash.end(), 0.0F);
        AddHashedNgramsIndependent(shared_hash, 'r', g.reading);
        if (!nctx.empty()) AddHashedNgramsIndependent(shared_hash, 'p', nctx);

        for (std::size_t k = 0; k < n; ++k) {
            Candidate& c = g.candidates[k];
            float base_s = 0.0F;
            for (std::size_t f = 0; f < kRerankerFeatureCount; ++f) {
                c.numeric[f] = static_cast<float>(c.raw_features[f]);
                base_s += c.numeric[f];
                c.numeric[11 + f] = static_cast<float>(c.raw_features[f] - min_feat[f]);
            }
            c.numeric[6] = base_s;
            c.numeric[7] = rlen_feat;
            c.numeric[8] = static_cast<float>((std::min)(c.unicode_len, std::size_t{48})) / 24.0F;
            c.numeric[9] = c.equals_reading ? 1.0F : 0.0F;
            c.numeric[10] = c.kanji_ratio;
            c.numeric[17] = c.linear_score - min_linear;
            c.numeric[18] = KatakanaRatio(c.surface);
            c.numeric[19] = HiraganaRatio(c.surface);
            c.numeric[20] =
                (static_cast<float>(c.unicode_len) - static_cast<float>(win_len)) / 12.0F;
            c.numeric[21] = rank_norm[k];

            std::copy(shared_hash.begin(), shared_hash.end(), cand_hash.begin());
            AddHashedNgramsIndependent(cand_hash, 'c', c.surface);
            if (!c.structure.empty()) AddHashedNgramsIndependent(cand_hash, 'm', c.structure);
            if (!ctx_chars.empty()) AddCrossBoundaryHashes(cand_hash, ctx_chars, c.surface);

            c.sparse_hash.clear();
            for (std::uint32_t h = 0; h < hash_dim; ++h) {
                if (cand_hash[h] != 0.0F) {
                    c.sparse_hash.push_back({static_cast<std::uint16_t>(h), cand_hash[h]});
                }
            }
        }
    }

    // Compute mean and std on train_mlp only
    std::array<double, kNumericCount> sum{}, sum_sq{};
    std::size_t total_cands = 0;
    for (std::size_t gi : train_mlp_indices) {
        for (const Candidate& c : groups[gi].candidates) {
            for (std::size_t i = 0; i < kNumericCount; ++i) {
                sum[i] += c.numeric[i];
                sum_sq[i] += static_cast<double>(c.numeric[i]) * c.numeric[i];
            }
            ++total_cands;
        }
    }
    const double inv_n = 1.0 / std::max<std::size_t>(1, total_cands);
    for (std::size_t i = 0; i < kNumericCount; ++i) {
        const double m = sum[i] * inv_n;
        const double v = std::max(0.0, sum_sq[i] * inv_n - m * m);
        out_mean[i] = static_cast<float>(m);
        out_std[i] = static_cast<float>((std::max)(std::sqrt(v), 1e-4));
    }

    // Standardize and clamp to [-8, 8] in place
    for (Group& g : groups) {
        for (Candidate& c : g.candidates) {
            for (std::size_t i = 0; i < kNumericCount; ++i) {
                c.numeric[i] = std::clamp(
                    (c.numeric[i] - out_mean[i]) / out_std[i], -8.0F, 8.0F);
            }
        }
    }
}

struct MlpWeights {
    std::uint32_t input_size = 0;
    std::uint32_t hidden_size = 0;
    std::vector<float> w1;  // [input_size * hidden_size]
    std::vector<float> b1;  // [hidden_size]
    std::vector<float> w2;  // [hidden_size]
};

struct QuantizedMlp {
    std::uint32_t input_size = 0;
    std::uint32_t hidden_size = 0;
    float first_scale = 1.0F;
    float output_scale = 1.0F;
    std::vector<std::int8_t> w1;
    std::vector<float> b1;
    std::vector<std::int8_t> w2;
};

QuantizedMlp Quantize(const MlpWeights& m) {
    QuantizedMlp q;
    q.input_size = m.input_size;
    q.hidden_size = m.hidden_size;
    q.b1 = m.b1;
    float max_w1 = 1e-6F;
    for (float v : m.w1) max_w1 = (std::max)(max_w1, std::fabs(v));
    float max_w2 = 1e-6F;
    for (float v : m.w2) max_w2 = (std::max)(max_w2, std::fabs(v));
    q.first_scale = max_w1 / 127.0F;
    q.output_scale = max_w2 / 127.0F;
    q.w1.resize(m.w1.size());
    for (std::size_t i = 0; i < m.w1.size(); ++i) {
        q.w1[i] = static_cast<std::int8_t>(
            std::clamp<long>(std::lround(m.w1[i] / q.first_scale), -127L, 127L));
    }
    q.w2.resize(m.w2.size());
    for (std::size_t i = 0; i < m.w2.size(); ++i) {
        q.w2[i] = static_cast<std::int8_t>(
            std::clamp<long>(std::lround(m.w2[i] / q.output_scale), -127L, 127L));
    }
    return q;
}

float ForwardQuantized(const QuantizedMlp& q, const Candidate& c, std::vector<float>& hidden) {
    const std::size_t H = q.hidden_size;
    std::copy(q.b1.begin(), q.b1.end(), hidden.begin());
    for (std::size_t i = 0; i < kNumericCount; ++i) {
        const float val = c.numeric[i];
        if (val == 0.0F) continue;
        const float scaled = val * q.first_scale;
        const std::int8_t* row = q.w1.data() + i * H;
        for (std::size_t h = 0; h < H; ++h) hidden[h] += scaled * static_cast<float>(row[h]);
    }
    for (const SparseEntry& e : c.sparse_hash) {
        const float scaled = e.value * q.first_scale;
        const std::int8_t* row = q.w1.data() + (kNumericCount + e.index) * H;
        for (std::size_t h = 0; h < H; ++h) hidden[h] += scaled * static_cast<float>(row[h]);
    }
    float res = 0.0F;
    for (std::size_t h = 0; h < H; ++h) {
        res += std::tanh(hidden[h]) * static_cast<float>(q.w2[h]) * q.output_scale;
    }
    return res;
}

struct GateParams {
    std::array<float, kGateFeatureCount> mean{};
    std::array<float, kGateFeatureCount> std_dev{};
    std::array<float, kGateFeatureCount> weights{};
    float bias = 0.0F;
    float threshold = 0.0F;
    std::uint32_t flags = kNeuralGateLearnedCandidateGroup | kNeuralGateProtectWinnerAndRerankTail;
};

struct GroupScoreResult {
    std::vector<float> neural;
    std::size_t neural_winner = 0;
};

GroupScoreResult ScoreGroupQuantized(const QuantizedMlp& q, const Group& g, std::vector<float>& hidden) {
    GroupScoreResult r;
    const std::size_t n = g.candidates.size();
    r.neural.resize(n);
    std::size_t best = 0;
    for (std::size_t k = 0; k < n; ++k) {
        const float res = ForwardQuantized(q, g.candidates[k], hidden);
        r.neural[k] = g.candidates[k].linear_score + res;
        if (k > 0) {
            if (r.neural[k] < r.neural[best] ||
                (r.neural[k] == r.neural[best] && g.candidates[k].surface < g.candidates[best].surface)) {
                best = k;
            }
        }
    }
    r.neural_winner = best;
    return r;
}

std::array<float, kGateFeatureCount> ComputeGateFeatures(
    const Group& g, const std::vector<float>& neural_scores, std::size_t neural_winner) {
    const std::size_t lw = g.linear_winner;
    const std::size_t nw = neural_winner;
    const float neural_gain = neural_scores[lw] - neural_scores[nw];
    const float linear_penalty = g.candidates[nw].linear_score - g.candidates[lw].linear_score;
    auto winner_margin = [&](std::size_t w, bool is_neural) {
        float second = std::numeric_limits<float>::infinity();
        for (std::size_t k = 0; k < g.candidates.size(); ++k) {
            if (k == w) continue;
            const float val = is_neural ? neural_scores[k] : g.candidates[k].linear_score;
            second = (std::min)(second, val);
        }
        if (!std::isfinite(second)) return 0.0F;
        const float first = is_neural ? neural_scores[w] : g.candidates[w].linear_score;
        return (std::max)(0.0F, second - first);
    };
    return {
        (std::max)(0.0F, neural_gain),
        (std::max)(0.0F, linear_penalty),
        winner_margin(nw, true),
        winner_margin(lw, false),
        static_cast<float>((std::min)(g.candidates.size(), std::size_t{24})) / 24.0F,
        static_cast<float>((std::min)(g.reading_ulen, std::size_t{48})) / 24.0F,
        static_cast<float>((std::min)(g.context_ulen, std::size_t{16})) / 16.0F,
        static_cast<float>((std::min)(g.candidates[lw].unicode_len, std::size_t{48})) / 24.0F,
        static_cast<float>((std::min)(g.candidates[nw].unicode_len, std::size_t{48})) / 24.0F,
        g.candidates[lw].equals_reading ? 1.0F : 0.0F,
        g.candidates[nw].equals_reading ? 1.0F : 0.0F,
        g.candidates[nw].kanji_ratio - g.candidates[lw].kanji_ratio,
    };
}

bool GateAllows(
    const GateParams& gate,
    const Group& g,
    const std::vector<float>& neural_scores,
    std::size_t neural_winner) {
    if (g.linear_winner == neural_winner) return true;
    if (g.candidates[g.linear_winner].nominal_compound &&
        !g.candidates[neural_winner].nominal_compound) {
        return false;
    }
    if ((gate.flags & kNeuralGateProtectLinearKana) != 0 &&
        g.candidates[g.linear_winner].equals_reading) {
        return false;
    }
    if (MaximumKatakanaRun(g.candidates[g.linear_winner].surface) == 0) {
        const std::size_t neural_katakana_run =
            MaximumKatakanaRun(g.candidates[neural_winner].surface);
        const float katakana_linear_penalty =
            g.candidates[neural_winner].linear_score - g.candidates[g.linear_winner].linear_score;
        if ((neural_katakana_run > 0 && neural_katakana_run <= 2) ||
            (neural_katakana_run >= 3 && katakana_linear_penalty > 0.50F &&
             g.candidates[neural_winner].kanji_ratio < g.candidates[g.linear_winner].kanji_ratio)) {
            return false;
        }
    }
    const auto feats = ComputeGateFeatures(g, neural_scores, neural_winner);
    float conf = gate.bias;
    for (std::size_t i = 0; i < kGateFeatureCount; ++i) {
        conf += (feats[i] - gate.mean[i]) / gate.std_dev[i] * gate.weights[i];
    }
    return conf >= gate.threshold;
}

struct EvalMetrics {
    double acc = 0.0;
    double nll = 0.0;
    std::size_t correct = 0;
    std::size_t total = 0;
};

EvalMetrics EvaluateQuantized(
    const QuantizedMlp& q,
    const std::vector<Group>& groups,
    const std::vector<std::size_t>& indices,
    const GateParams* gate = nullptr) {
    EvalMetrics m;
    std::vector<float> hidden(q.hidden_size);
    double nll_sum = 0.0;
    for (std::size_t gi : indices) {
        const Group& g = groups[gi];
        const auto sr = ScoreGroupQuantized(q, g, hidden);
        bool use_nn = true;
        if (gate != nullptr) {
            use_nn = GateAllows(*gate, g, sr.neural, sr.neural_winner);
        }
        const std::size_t pred = use_nn ? sr.neural_winner : g.linear_winner;
        if (pred == g.target_idx) ++m.correct;
        ++m.total;

        // NLL of neural scores
        double max_l = -1e30;
        for (float s : sr.neural) max_l = (std::max)(max_l, static_cast<double>(-s));
        double sum_exp = 0.0;
        for (float s : sr.neural) sum_exp += std::exp(static_cast<double>(-s) - max_l);
        const double log_p = (static_cast<double>(-sr.neural[g.target_idx]) - max_l) - std::log(sum_exp);
        nll_sum -= log_p;
    }
    m.acc = static_cast<double>(m.correct) / std::max<std::size_t>(1, m.total);
    m.nll = nll_sum / std::max<std::size_t>(1, m.total);
    return m;
}

GateParams TrainGate(
    const QuantizedMlp& q,
    const std::vector<Group>& groups,
    const std::vector<std::size_t>& gate_indices,
    const std::vector<std::size_t>& regression_indices) {
    struct GateSample {
        std::array<float, kGateFeatureCount> x{};
        float y = 0.0F;
        float w = 1.0F;
        bool linear_kana = false;
    };

    std::vector<float> hidden(q.hidden_size);
    std::vector<GateSample> samples;
    std::vector<GroupScoreResult> gate_scores;
    gate_scores.reserve(gate_indices.size());
    for (std::size_t gi : gate_indices) {
        const Group& g = groups[gi];
        auto sr = ScoreGroupQuantized(q, g, hidden);
        const bool blocked_nominal =
            g.candidates[g.linear_winner].nominal_compound &&
            !g.candidates[sr.neural_winner].nominal_compound;
        if (sr.neural_winner != g.linear_winner && !blocked_nominal) {
            const bool nn_ok = (sr.neural_winner == g.target_idx);
            const bool lin_ok = (g.linear_winner == g.target_idx);
            if (nn_ok || lin_ok) {
                GateSample s;
                s.x = ComputeGateFeatures(g, sr.neural, sr.neural_winner);
                s.y = nn_ok ? 1.0F : 0.0F;
                s.w = g.sample_weight;
                s.linear_kana = g.candidates[g.linear_winner].equals_reading;
                samples.push_back(s);
            }
        }
        gate_scores.push_back(std::move(sr));
    }
    // Also add regression disagreements with strong weight so gate learns to protect them
    std::vector<GroupScoreResult> reg_scores;
    for (std::size_t gi : regression_indices) {
        const Group& g = groups[gi];
        auto sr = ScoreGroupQuantized(q, g, hidden);
        if (sr.neural_winner != g.linear_winner) {
            const bool nn_ok = (sr.neural_winner == g.target_idx);
            const bool lin_ok = (g.linear_winner == g.target_idx);
            if (nn_ok || lin_ok) {
                GateSample s;
                s.x = ComputeGateFeatures(g, sr.neural, sr.neural_winner);
                s.y = nn_ok ? 1.0F : 0.0F;
                s.w = 4.0F;
                s.linear_kana = g.candidates[g.linear_winner].equals_reading;
                samples.push_back(s);
            }
        }
        reg_scores.push_back(std::move(sr));
    }

    GateParams gate;
    gate.std_dev.fill(1.0F);
    if (samples.size() < 10) {
        gate.threshold = -10.0F;  // always allow
        return gate;
    }

    std::array<double, kGateFeatureCount> sum{}, sum_sq{};
    for (const auto& s : samples) {
        for (std::size_t i = 0; i < kGateFeatureCount; ++i) {
            sum[i] += s.x[i];
            sum_sq[i] += static_cast<double>(s.x[i]) * s.x[i];
        }
    }
    const double inv_n = 1.0 / static_cast<double>(samples.size());
    for (std::size_t i = 0; i < kGateFeatureCount; ++i) {
        const double m = sum[i] * inv_n;
        const double v = std::max(0.0, sum_sq[i] * inv_n - m * m);
        gate.mean[i] = static_cast<float>(m);
        gate.std_dev[i] = static_cast<float>((std::max)(std::sqrt(v), 1e-4));
    }

    // L2-regularized logistic regression with Adam
    std::array<float, kGateFeatureCount> mw{}, vw{};
    float mb = 0.0F, vb = 0.0F;
    const float lr = 0.05F;
    const float l2 = 0.02F;
    for (int step = 1; step <= 400; ++step) {
        std::array<double, kGateFeatureCount> gw{};
        double gb = 0.0, tw = 0.0;
        for (const auto& s : samples) {
            double z = gate.bias;
            for (std::size_t i = 0; i < kGateFeatureCount; ++i) {
                z += static_cast<double>((s.x[i] - gate.mean[i]) / gate.std_dev[i]) * gate.weights[i];
            }
            const double p = 1.0 / (1.0 + std::exp(-std::clamp(z, -20.0, 20.0)));
            const double diff = s.w * (p - s.y);
            gb += diff;
            for (std::size_t i = 0; i < kGateFeatureCount; ++i) {
                gw[i] += diff * static_cast<double>((s.x[i] - gate.mean[i]) / gate.std_dev[i]);
            }
            tw += s.w;
        }
        const double inv_tw = 1.0 / std::max(1.0, tw);
        for (std::size_t i = 0; i < kGateFeatureCount; ++i) {
            const float g = static_cast<float>(gw[i] * inv_tw) + l2 * gate.weights[i];
            mw[i] = 0.9F * mw[i] + 0.1F * g;
            vw[i] = 0.999F * vw[i] + 0.001F * g * g;
            const float mh = mw[i] / (1.0F - std::pow(0.9F, static_cast<float>(step)));
            const float vh = vw[i] / (1.0F - std::pow(0.999F, static_cast<float>(step)));
            gate.weights[i] -= lr * mh / (std::sqrt(vh) + 1e-8F);
        }
        {
            const float g = static_cast<float>(gb * inv_tw);
            mb = 0.9F * mb + 0.1F * g;
            vb = 0.999F * vb + 0.001F * g * g;
            const float mh = mb / (1.0F - std::pow(0.9F, static_cast<float>(step)));
            const float vh = vb / (1.0F - std::pow(0.999F, static_cast<float>(step)));
            gate.bias -= lr * mh / (std::sqrt(vh) + 1e-8F);
        }
    }

    // Sweep threshold and protect_linear_kana flag on train_gate + regression anchors
    double best_score = -1e18;
    float best_thresh = 0.0F;
    std::uint32_t best_flags = gate.flags;
    for (int protect_kana = 0; protect_kana <= 1; ++protect_kana) {
        const std::uint32_t flags =
            kNeuralGateLearnedCandidateGroup | kNeuralGateProtectWinnerAndRerankTail |
            (protect_kana ? kNeuralGateProtectLinearKana : 0U);
        gate.flags = flags;
        for (int ti = -60; ti <= 60; ++ti) {
            gate.threshold = static_cast<float>(ti) * 0.05F;
            double ok = 0.0;
            for (std::size_t j = 0; j < gate_indices.size(); ++j) {
                const Group& g = groups[gate_indices[j]];
                const auto& sr = gate_scores[j];
                const bool use_nn = GateAllows(gate, g, sr.neural, sr.neural_winner);
                const std::size_t pred = use_nn ? sr.neural_winner : g.linear_winner;
                if (pred == g.target_idx) ok += g.sample_weight;
            }
            double reg_pen = 0.0;
            for (std::size_t j = 0; j < regression_indices.size(); ++j) {
                const Group& g = groups[regression_indices[j]];
                const auto& sr = reg_scores[j];
                const bool use_nn = GateAllows(gate, g, sr.neural, sr.neural_winner);
                const std::size_t pred = use_nn ? sr.neural_winner : g.linear_winner;
                if (pred != g.target_idx && g.linear_winner == g.target_idx) reg_pen += 50.0;
                else if (pred == g.target_idx && g.linear_winner != g.target_idx) reg_pen -= 10.0;
            }
            const double obj = ok - reg_pen;
            if (obj > best_score) {
                best_score = obj;
                best_thresh = gate.threshold;
                best_flags = flags;
            }
        }
    }
    gate.threshold = best_thresh;
    gate.flags = best_flags;
    std::cout << "[Gate] Samples=" << samples.size()
              << " best_threshold=" << gate.threshold
              << " flags=" << gate.flags << "\n";
    return gate;
}

void SaveV7Binary(
    const std::string& path,
    std::uint32_t hash_dim,
    const std::array<float, kNumericCount>& num_mean,
    const std::array<float, kNumericCount>& num_std,
    const std::array<float, kRerankerFeatureCount>& lin_w,
    float base_scale,
    const QuantizedMlp& q,
    const GateParams& gate) {
    std::ofstream out(path, std::ios::binary);
    const char magic[8] = {'C', 'I', 'N', 'N', '0', '0', '0', '7'};
    const std::uint32_t version = 7;
    const std::uint32_t num_count = static_cast<std::uint32_t>(kNumericCount);
    const std::uint32_t hidden_size = q.hidden_size;
    const float gate_min_gain = 0.0F;
    const float gate_max_pen = 0.0F;

    out.write(magic, 8);
    out.write(reinterpret_cast<const char*>(&version), 4);
    out.write(reinterpret_cast<const char*>(&num_count), 4);
    out.write(reinterpret_cast<const char*>(&hash_dim), 4);
    out.write(reinterpret_cast<const char*>(&hidden_size), 4);
    out.write(reinterpret_cast<const char*>(&q.first_scale), 4);
    out.write(reinterpret_cast<const char*>(&q.output_scale), 4);
    out.write(reinterpret_cast<const char*>(&base_scale), 4);
    out.write(reinterpret_cast<const char*>(&gate_min_gain), 4);
    out.write(reinterpret_cast<const char*>(&gate_max_pen), 4);
    out.write(reinterpret_cast<const char*>(&gate.flags), 4);

    out.write(reinterpret_cast<const char*>(num_mean.data()), sizeof(float) * kNumericCount);
    out.write(reinterpret_cast<const char*>(num_std.data()), sizeof(float) * kNumericCount);
    out.write(reinterpret_cast<const char*>(lin_w.data()), sizeof(float) * kRerankerFeatureCount);
    out.write(reinterpret_cast<const char*>(q.w1.data()), q.w1.size());
    out.write(reinterpret_cast<const char*>(q.b1.data()), sizeof(float) * hidden_size);
    out.write(reinterpret_cast<const char*>(q.w2.data()), q.w2.size());

    out.write(reinterpret_cast<const char*>(gate.mean.data()), sizeof(float) * kGateFeatureCount);
    out.write(reinterpret_cast<const char*>(gate.std_dev.data()), sizeof(float) * kGateFeatureCount);
    out.write(reinterpret_cast<const char*>(gate.weights.data()), sizeof(float) * kGateFeatureCount);
    out.write(reinterpret_cast<const char*>(&gate.bias), 4);
    out.write(reinterpret_cast<const char*>(&gate.threshold), 4);

    const std::streampos bytes = out.tellp();
    std::cout << "Saved CINN0007 model to " << path << " (" << bytes << " bytes)\n";
}

void PrintDomainBreakdown(
    const char* label,
    const QuantizedMlp& q,
    const std::vector<Group>& groups,
    const std::vector<std::size_t>& indices,
    const GateParams* gate) {
    struct Stat { std::size_t lin_ok = 0, nn_ok = 0, total = 0; };
    std::map<std::string, Stat> by_domain;
    Stat all, with_ctx, no_ctx;
    std::vector<float> hidden(q.hidden_size);
    for (std::size_t gi : indices) {
        const Group& g = groups[gi];
        const auto sr = ScoreGroupQuantized(q, g, hidden);
        const bool use_nn = gate ? GateAllows(*gate, g, sr.neural, sr.neural_winner) : true;
        const std::size_t pred = use_nn ? sr.neural_winner : g.linear_winner;
        const bool lin_hit = (g.linear_winner == g.target_idx);
        const bool nn_hit = (pred == g.target_idx);
        auto add = [&](Stat& st) {
            st.lin_ok += lin_hit ? 1 : 0;
            st.nn_ok += nn_hit ? 1 : 0;
            ++st.total;
        };
        add(all);
        add(by_domain[g.domain]);
        if (g.context_ulen > 0) add(with_ctx); else add(no_ctx);
    }
    auto fmt = [](const std::string& name, const Stat& st) {
        const double l = 100.0 * st.lin_ok / std::max<std::size_t>(1, st.total);
        const double n = 100.0 * st.nn_ok / std::max<std::size_t>(1, st.total);
        std::cout << "  " << std::left << std::setw(14) << name
                  << " n=" << std::setw(5) << st.total
                  << " linear=" << std::fixed << std::setprecision(2) << l << "%"
                  << " -> neural=" << n << "%"
                  << " (" << std::showpos << (n - l) << std::noshowpos << "pt)\n";
    };
    std::cout << "=== " << label << " ===\n";
    fmt("ALL", all);
    for (const auto& [dom, st] : by_domain) fmt(dom, st);
    fmt("with_context", with_ctx);
    fmt("no_context", no_ctx);
}

}  // namespace

int main(int argc, char** argv) {
    std::string data_path = "build/rerank/v7-candidates.tsv";
    std::string linear_in = "assets/commonime-reranker.bin";
    std::string linear_out = "build/rerank/linear-v7.bin";
    std::string neural_out = "build/rerank/neural-v7.bin";
    std::uint32_t hash_dim = 512;
    std::uint32_t hidden_size = 64;
    int epochs = 22;
    float base_lr = 0.0025F;
    float weight_decay = 2e-4F;
    float residual_l2 = 1e-3F;
    float dropout = 0.10F;
    bool optimize_linear = false;

    for (int i = 1; i < argc; ++i) {
        std::string_view arg(argv[i]);
        if (arg == "--data" && i + 1 < argc) data_path = argv[++i];
        else if (arg == "--linear-in" && i + 1 < argc) linear_in = argv[++i];
        else if (arg == "--linear-out" && i + 1 < argc) linear_out = argv[++i];
        else if (arg == "--out" && i + 1 < argc) neural_out = argv[++i];
        else if (arg == "--hash-dim" && i + 1 < argc) hash_dim = static_cast<std::uint32_t>(std::stoul(argv[++i]));
        else if (arg == "--hidden" && i + 1 < argc) hidden_size = static_cast<std::uint32_t>(std::stoul(argv[++i]));
        else if (arg == "--epochs" && i + 1 < argc) epochs = std::stoi(argv[++i]);
        else if (arg == "--lr" && i + 1 < argc) base_lr = std::stof(argv[++i]);
        else if (arg == "--wd" && i + 1 < argc) weight_decay = std::stof(argv[++i]);
        else if (arg == "--res-l2" && i + 1 < argc) residual_l2 = std::stof(argv[++i]);
        else if (arg == "--dropout" && i + 1 < argc) dropout = std::stof(argv[++i]);
        else if (arg == "--optimize-linear") optimize_linear = true;
    }

    std::cout << "Loading dataset: " << data_path << "\n";
    auto groups = LoadDataset(data_path);
    if (groups.empty()) return 1;

    std::vector<std::size_t> all_train, val_indices, reg_indices;
    for (std::size_t i = 0; i < groups.size(); ++i) {
        if (groups[i].split == "train") all_train.push_back(i);
        else if (groups[i].split == "validation") val_indices.push_back(i);
        else if (groups[i].split == "regression") reg_indices.push_back(i);
    }

    // Deterministic 88% train_mlp / 12% train_gate split
    std::mt19937 rng(20261203U);
    std::shuffle(all_train.begin(), all_train.end(), rng);
    const std::size_t gate_count = all_train.size() * 12 / 100;
    std::vector<std::size_t> train_gate(all_train.begin(), all_train.begin() + gate_count);
    std::vector<std::size_t> train_mlp(all_train.begin() + gate_count, all_train.end());

    std::cout << "Loaded groups: train_mlp=" << train_mlp.size()
              << " train_gate=" << train_gate.size()
              << " val=" << val_indices.size()
              << " regression=" << reg_indices.size() << "\n";

    LinearModel linear = LoadLinearReranker(linear_in);
    if (optimize_linear) {
        OptimizeLinearWeights(groups, train_mlp, val_indices, linear, linear_out);
    }

    const float base_scale = ComputeLinearBaseScale(groups, train_mlp, linear.weights);
    std::cout << "base_scale=" << base_scale << " hash_dim=" << hash_dim
              << " hidden=" << hidden_size << "\n";

    std::array<float, kNumericCount> num_mean{}, num_std{};
    ExtractFeatures(groups, train_mlp, linear.weights, base_scale, hash_dim, num_mean, num_std);
    std::cout << "Feature extraction complete.\n";

    const std::uint32_t input_size = static_cast<std::uint32_t>(kNumericCount) + hash_dim;
    MlpWeights model;
    model.input_size = input_size;
    model.hidden_size = hidden_size;
    model.w1.resize(static_cast<std::size_t>(input_size) * hidden_size);
    model.b1.assign(hidden_size, 0.0F);
    model.w2.resize(hidden_size);

    std::normal_distribution<float> init_w1(0.0F, std::sqrt(1.0F / static_cast<float>(input_size)));
    std::normal_distribution<float> init_w2(0.0F, 0.05F);
    for (float& v : model.w1) v = init_w1(rng);
    for (float& v : model.w2) v = init_w2(rng);

    std::vector<float> m_w1(model.w1.size(), 0.0F), v_w1(model.w1.size(), 0.0F);
    std::vector<float> m_b1(model.b1.size(), 0.0F), v_b1(model.b1.size(), 0.0F);
    std::vector<float> m_w2(model.w2.size(), 0.0F), v_w2(model.w2.size(), 0.0F);
    std::vector<float> g_w1(model.w1.size(), 0.0F);
    std::vector<float> g_b1(model.b1.size(), 0.0F);
    std::vector<float> g_w2(model.w2.size(), 0.0F);
    std::vector<std::uint8_t> dirty_row(input_size, 0);
    std::vector<std::uint32_t> touched_rows;
    touched_rows.reserve(input_size);

    const std::size_t batch_size = 64;
    const std::size_t steps_per_epoch = (train_mlp.size() + batch_size - 1) / batch_size;
    const std::size_t total_steps = steps_per_epoch * static_cast<std::size_t>(epochs);
    std::size_t global_step = 0;

    QuantizedMlp best_q = Quantize(model);
    double best_val_acc = -1.0;
    double best_val_nll = 1e9;
    int best_epoch = 0;

    std::vector<float> pre_act(hidden_size);
    std::vector<float> act(hidden_size);
    std::vector<float> drop_mask(hidden_size);
    std::vector<std::vector<float>> group_acts;
    std::vector<std::vector<float>> group_masks;
    std::vector<float> group_res;
    std::vector<double> group_probs;
    std::uniform_real_distribution<float> uni01(0.0F, 1.0F);

    for (int epoch = 1; epoch <= epochs; ++epoch) {
        std::shuffle(train_mlp.begin(), train_mlp.end(), rng);
        double epoch_loss = 0.0;
        std::size_t epoch_count = 0;

        for (std::size_t bstart = 0; bstart < train_mlp.size(); bstart += batch_size) {
            const std::size_t bend = (std::min)(bstart + batch_size, train_mlp.size());
            ++global_step;
            const float progress = static_cast<float>(global_step) / static_cast<float>(total_steps);
            const float lr = 1e-4F + 0.5F * (base_lr - 1e-4F) * (1.0F + std::cos(3.14159265F * progress));

            touched_rows.clear();
            std::fill(g_b1.begin(), g_b1.end(), 0.0F);
            std::fill(g_w2.begin(), g_w2.end(), 0.0F);
            double batch_w = 0.0;

            for (std::size_t bi = bstart; bi < bend; ++bi) {
                const Group& g = groups[train_mlp[bi]];
                const std::size_t nc = g.candidates.size();
                group_acts.resize(nc);
                group_masks.resize(nc);
                group_res.resize(nc);
                group_probs.resize(nc);

                double max_logit = -1e30;
                for (std::size_t k = 0; k < nc; ++k) {
                    const Candidate& c = g.candidates[k];
                    std::copy(model.b1.begin(), model.b1.end(), pre_act.begin());
                    for (std::size_t i = 0; i < kNumericCount; ++i) {
                        const float val = c.numeric[i];
                        if (val == 0.0F) continue;
                        const float* row = model.w1.data() + i * hidden_size;
                        for (std::size_t h = 0; h < hidden_size; ++h) pre_act[h] += val * row[h];
                    }
                    for (const SparseEntry& e : c.sparse_hash) {
                        const float* row = model.w1.data() + (kNumericCount + e.index) * hidden_size;
                        for (std::size_t h = 0; h < hidden_size; ++h) pre_act[h] += e.value * row[h];
                    }
                    group_acts[k].resize(hidden_size);
                    group_masks[k].resize(hidden_size);
                    float res = 0.0F;
                    const float keep = 1.0F - dropout;
                    const float inv_keep = 1.0F / keep;
                    for (std::size_t h = 0; h < hidden_size; ++h) {
                        const float th = std::tanh(pre_act[h]);
                        const float mk = (dropout > 0.0F && uni01(rng) < dropout) ? 0.0F : inv_keep;
                        group_acts[k][h] = th;
                        group_masks[k][h] = mk;
                        res += (th * mk) * model.w2[h];
                    }
                    group_res[k] = res;
                    const double logit = -static_cast<double>(c.linear_score + res);
                    group_probs[k] = logit;
                    max_logit = (std::max)(max_logit, logit);
                }

                double sum_exp = 0.0;
                for (std::size_t k = 0; k < nc; ++k) {
                    group_probs[k] = std::exp(group_probs[k] - max_logit);
                    sum_exp += group_probs[k];
                }
                const double p_y = group_probs[g.target_idx] / sum_exp;
                epoch_loss -= std::log((std::max)(p_y, 1e-12));
                ++epoch_count;
                const float sw = g.sample_weight;
                batch_w += sw;

                for (std::size_t k = 0; k < nc; ++k) {
                    const float p = static_cast<float>(group_probs[k] / sum_exp);
                    const float d_res = sw * (((k == g.target_idx) ? 1.0F : 0.0F) - p + residual_l2 * group_res[k]);
                    const auto& th = group_acts[k];
                    const auto& mk = group_masks[k];
                    std::array<float, 256> d_pre{};
                    for (std::size_t h = 0; h < hidden_size; ++h) {
                        g_w2[h] += d_res * (th[h] * mk[h]);
                        const float dh = d_res * model.w2[h] * mk[h] * (1.0F - th[h] * th[h]);
                        d_pre[h] = dh;
                        g_b1[h] += dh;
                    }
                    const Candidate& c = g.candidates[k];
                    for (std::size_t i = 0; i < kNumericCount; ++i) {
                        const float val = c.numeric[i];
                        if (val == 0.0F) continue;
                        if (!dirty_row[i]) {
                            dirty_row[i] = 1;
                            touched_rows.push_back(static_cast<std::uint32_t>(i));
                            std::fill_n(g_w1.data() + i * hidden_size, hidden_size, 0.0F);
                        }
                        float* grow = g_w1.data() + i * hidden_size;
                        for (std::size_t h = 0; h < hidden_size; ++h) grow[h] += val * d_pre[h];
                    }
                    for (const SparseEntry& e : c.sparse_hash) {
                        const std::uint32_t row_idx = static_cast<std::uint32_t>(kNumericCount) + e.index;
                        if (!dirty_row[row_idx]) {
                            dirty_row[row_idx] = 1;
                            touched_rows.push_back(row_idx);
                            std::fill_n(g_w1.data() + row_idx * hidden_size, hidden_size, 0.0F);
                        }
                        float* grow = g_w1.data() + row_idx * hidden_size;
                        for (std::size_t h = 0; h < hidden_size; ++h) grow[h] += e.value * d_pre[h];
                    }
                }
            }

            const float inv_bw = 1.0F / static_cast<float>(std::max(1.0, batch_w));
            const float bc1 = 1.0F - std::pow(0.9F, static_cast<float>(global_step));
            const float bc2 = 1.0F - std::pow(0.999F, static_cast<float>(global_step));
            const float wd_scale = 1.0F - lr * weight_decay;

            for (std::size_t h = 0; h < hidden_size; ++h) {
                {
                    const float g = g_w2[h] * inv_bw;
                    m_w2[h] = 0.9F * m_w2[h] + 0.1F * g;
                    v_w2[h] = 0.999F * v_w2[h] + 0.001F * g * g;
                    model.w2[h] = model.w2[h] * wd_scale -
                        lr * (m_w2[h] / bc1) / (std::sqrt(v_w2[h] / bc2) + 1e-8F);
                }
                {
                    const float g = g_b1[h] * inv_bw;
                    m_b1[h] = 0.9F * m_b1[h] + 0.1F * g;
                    v_b1[h] = 0.999F * v_b1[h] + 0.001F * g * g;
                    model.b1[h] -= lr * (m_b1[h] / bc1) / (std::sqrt(v_b1[h] / bc2) + 1e-8F);
                }
            }
            for (std::uint32_t r : touched_rows) {
                dirty_row[r] = 0;
                const std::size_t off = static_cast<std::size_t>(r) * hidden_size;
                for (std::size_t h = 0; h < hidden_size; ++h) {
                    const std::size_t idx = off + h;
                    const float g = g_w1[idx] * inv_bw;
                    m_w1[idx] = 0.9F * m_w1[idx] + 0.1F * g;
                    v_w1[idx] = 0.999F * v_w1[idx] + 0.001F * g * g;
                    model.w1[idx] = model.w1[idx] * wd_scale -
                        lr * (m_w1[idx] / bc1) / (std::sqrt(v_w1[idx] / bc2) + 1e-8F);
                }
            }
        }

        const QuantizedMlp q = Quantize(model);
        const EvalMetrics val_m = EvaluateQuantized(q, groups, val_indices);
        const EvalMetrics reg_m = EvaluateQuantized(q, groups, reg_indices);
        std::cout << "Epoch " << std::setw(2) << epoch
                  << " | train_loss=" << std::fixed << std::setprecision(4) << (epoch_loss / std::max<std::size_t>(1, epoch_count))
                  << " | val_acc=" << std::setprecision(2) << val_m.acc * 100.0 << "%"
                  << " | val_nll=" << std::setprecision(4) << val_m.nll
                  << " | reg=" << reg_m.correct << "/" << reg_m.total << "\n" << std::flush;

        if (val_m.acc > best_val_acc + 1e-6 ||
            (std::fabs(val_m.acc - best_val_acc) <= 1e-6 && val_m.nll < best_val_nll)) {
            best_val_acc = val_m.acc;
            best_val_nll = val_m.nll;
            best_q = q;
            best_epoch = epoch;
        }
    }

    std::cout << "\nSelected best epoch=" << best_epoch
              << " (val_acc=" << std::fixed << std::setprecision(2) << best_val_acc * 100.0
              << "%, val_nll=" << std::setprecision(4) << best_val_nll << ")\n";

    PrintDomainBreakdown("Validation (Ungated int8 v7)", best_q, groups, val_indices, nullptr);

    const GateParams gate = TrainGate(best_q, groups, train_gate, reg_indices);
    PrintDomainBreakdown("Validation (Gated int8 v7)", best_q, groups, val_indices, &gate);
    const EvalMetrics reg_gated = EvaluateQuantized(best_q, groups, reg_indices, &gate);
    std::cout << "Regression anchors (Gated): " << reg_gated.correct << "/" << reg_gated.total << "\n";

    // Print any failing regression anchors
    std::vector<float> hidden(best_q.hidden_size);
    for (std::size_t gi : reg_indices) {
        const Group& g = groups[gi];
        const auto sr = ScoreGroupQuantized(best_q, g, hidden);
        const bool use_nn = GateAllows(gate, g, sr.neural, sr.neural_winner);
        const std::size_t pred = use_nn ? sr.neural_winner : g.linear_winner;
        if (pred != g.target_idx) {
            std::cout << "  REG MISS: reading=" << ToUtf8(g.reading)
                      << " ctx=" << ToUtf8(g.context)
                      << " expected=" << ToUtf8(g.candidates[g.target_idx].surface)
                      << " pred=" << ToUtf8(g.candidates[pred].surface)
                      << " linear=" << ToUtf8(g.candidates[g.linear_winner].surface)
                      << " use_nn=" << use_nn << "\n";
        }
    }

    SaveV7Binary(neural_out, hash_dim, num_mean, num_std, linear.weights, base_scale, best_q, gate);
    return 0;
}
