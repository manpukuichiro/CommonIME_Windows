#include "RomajiComposer.h"

#include <Windows.h>

#include <algorithm>
#include <array>
#include <cwctype>
#include <vector>

namespace commonime {
namespace {

struct Mapping final {
    std::wstring_view romaji;
    std::wstring_view kana;
};

constexpr wchar_t kCommittedN = L'\uE000';

// Approximate staggered QWERTY key centers in quarter-key units. Precompute
// squared distances so correction searches only need a small table lookup.
constexpr auto kQwertyReplacementPenalties = [] {
    struct KeyPosition { int x; int y; };
    std::array<KeyPosition, 26> positions{};
    constexpr std::wstring_view rows[]{L"qwertyuiop", L"asdfghjkl", L"zxcvbnm"};
    constexpr int offsets[]{0, 1, 3};
    for (int row = 0; row < 3; ++row) {
        for (std::size_t column = 0; column < rows[row].size(); ++column) {
            positions[rows[row][column] - L'a'] = {4 * static_cast<int>(column) + offsets[row], 4 * row};
        }
    }
    std::array<std::array<std::int64_t, 26>, 26> penalties{};
    for (std::size_t from = 0; from < positions.size(); ++from) {
        for (std::size_t to = 0; to < positions.size(); ++to) {
            const int dx = positions[from].x - positions[to].x;
            const int dy = positions[from].y - positions[to].y;
            const int distance_squared = dx * dx + dy * dy;
            // Retain only immediate neighbors (at most 1.25 key pitches).
            // Horizontal neighbors keep the original 4000 penalty; diagonal
            // neighbors cost progressively more. Zero means not eligible.
            if (distance_squared > 0 && distance_squared <= 25) {
                penalties[from][to] = 2000 + 125 * distance_squared;
            }
        }
    }
    return penalties;
}();

[[nodiscard]] std::int64_t QwertyReplacementPenalty(wchar_t from, wchar_t to) noexcept {
    if (from < L'a' || from > L'z' || to < L'a' || to > L'z') return 0;
    return kQwertyReplacementPenalties[from - L'a'][to - L'a'];
}

struct InputChunk final {
    std::size_t start = 0;
    std::size_t end = 0;
    bool contextual_n = false;
};

constexpr Mapping kMappings[] = {
    {L"xtsu", L"っ"}, {L"ltsu", L"っ"},
    {L"kya", L"きゃ"}, {L"kyu", L"きゅ"}, {L"kyo", L"きょ"},
    {L"gya", L"ぎゃ"}, {L"gyu", L"ぎゅ"}, {L"gyo", L"ぎょ"},
    {L"sha", L"しゃ"}, {L"shu", L"しゅ"}, {L"sho", L"しょ"},
    {L"sya", L"しゃ"}, {L"syu", L"しゅ"}, {L"syo", L"しょ"},
    {L"she", L"しぇ"},
    {L"jya", L"じゃ"}, {L"jyu", L"じゅ"}, {L"jyo", L"じょ"},
    {L"zya", L"じゃ"}, {L"zyu", L"じゅ"}, {L"zyo", L"じょ"},
    {L"cha", L"ちゃ"}, {L"chu", L"ちゅ"}, {L"cho", L"ちょ"},
    {L"cya", L"ちゃ"}, {L"cyu", L"ちゅ"}, {L"cyo", L"ちょ"},
    {L"tya", L"ちゃ"}, {L"tyu", L"ちゅ"}, {L"tyo", L"ちょ"},
    {L"che", L"ちぇ"},
    {L"nya", L"にゃ"}, {L"nyu", L"にゅ"}, {L"nyo", L"にょ"},
    {L"hya", L"ひゃ"}, {L"hyu", L"ひゅ"}, {L"hyo", L"ひょ"},
    {L"bya", L"びゃ"}, {L"byu", L"びゅ"}, {L"byo", L"びょ"},
    {L"pya", L"ぴゃ"}, {L"pyu", L"ぴゅ"}, {L"pyo", L"ぴょ"},
    {L"mya", L"みゃ"}, {L"myu", L"みゅ"}, {L"myo", L"みょ"},
    {L"rya", L"りゃ"}, {L"ryu", L"りゅ"}, {L"ryo", L"りょ"},
    {L"dya", L"ぢゃ"}, {L"dyu", L"ぢゅ"}, {L"dyo", L"ぢょ"},
    {L"tsa", L"つぁ"}, {L"tsi", L"つぃ"}, {L"tse", L"つぇ"}, {L"tso", L"つぉ"},
    {L"tha", L"てゃ"}, {L"thi", L"てぃ"}, {L"thu", L"てゅ"}, {L"the", L"てぇ"}, {L"tho", L"てょ"},
    {L"dha", L"でゃ"}, {L"dhi", L"でぃ"}, {L"dhu", L"でゅ"}, {L"dhe", L"でぇ"}, {L"dho", L"でょ"},
    {L"fa", L"ふぁ"}, {L"fi", L"ふぃ"}, {L"fe", L"ふぇ"}, {L"fo", L"ふぉ"}, {L"fyu", L"ふゅ"},
    {L"va", L"ヴぁ"}, {L"vi", L"ヴぃ"}, {L"vu", L"ヴ"}, {L"ve", L"ヴぇ"}, {L"vo", L"ヴぉ"},
    {L"kwa", L"くぁ"}, {L"kwi", L"くぃ"}, {L"kwe", L"くぇ"}, {L"kwo", L"くぉ"},
    {L"gwa", L"ぐぁ"}, {L"gwi", L"ぐぃ"}, {L"gwe", L"ぐぇ"}, {L"gwo", L"ぐぉ"},
    {L"xya", L"ゃ"}, {L"xyu", L"ゅ"}, {L"xyo", L"ょ"},
    {L"lya", L"ゃ"}, {L"lyu", L"ゅ"}, {L"lyo", L"ょ"},
    {L"tsu", L"つ"}, {L"shi", L"し"}, {L"chi", L"ち"},
    {L"ja", L"じゃ"}, {L"ji", L"じ"}, {L"ju", L"じゅ"}, {L"je", L"じぇ"}, {L"jo", L"じょ"},
    {L"ka", L"か"}, {L"ki", L"き"}, {L"ku", L"く"}, {L"ke", L"け"}, {L"ko", L"こ"},
    {L"ga", L"が"}, {L"gi", L"ぎ"}, {L"gu", L"ぐ"}, {L"ge", L"げ"}, {L"go", L"ご"},
    {L"sa", L"さ"}, {L"si", L"し"}, {L"su", L"す"}, {L"se", L"せ"}, {L"so", L"そ"},
    {L"za", L"ざ"}, {L"zi", L"じ"}, {L"zu", L"ず"}, {L"ze", L"ぜ"}, {L"zo", L"ぞ"},
    {L"ta", L"た"}, {L"ti", L"ち"}, {L"tu", L"つ"}, {L"te", L"て"}, {L"to", L"と"},
    {L"da", L"だ"}, {L"di", L"ぢ"}, {L"du", L"づ"}, {L"de", L"で"}, {L"do", L"ど"},
    {L"na", L"な"}, {L"ni", L"に"}, {L"nu", L"ぬ"}, {L"ne", L"ね"}, {L"no", L"の"},
    {L"ha", L"は"}, {L"hi", L"ひ"}, {L"hu", L"ふ"}, {L"fu", L"ふ"}, {L"he", L"へ"}, {L"ho", L"ほ"},
    {L"ba", L"ば"}, {L"bi", L"び"}, {L"bu", L"ぶ"}, {L"be", L"べ"}, {L"bo", L"ぼ"},
    {L"pa", L"ぱ"}, {L"pi", L"ぴ"}, {L"pu", L"ぷ"}, {L"pe", L"ぺ"}, {L"po", L"ぽ"},
    {L"ma", L"ま"}, {L"mi", L"み"}, {L"mu", L"む"}, {L"me", L"め"}, {L"mo", L"も"},
    {L"ya", L"や"}, {L"yu", L"ゆ"}, {L"yo", L"よ"},
    {L"ra", L"ら"}, {L"ri", L"り"}, {L"ru", L"る"}, {L"re", L"れ"}, {L"ro", L"ろ"},
    {L"wa", L"わ"}, {L"wi", L"うぃ"}, {L"we", L"うぇ"}, {L"wo", L"を"},
    {L"xa", L"ぁ"}, {L"xi", L"ぃ"}, {L"xu", L"ぅ"}, {L"xe", L"ぇ"}, {L"xo", L"ぉ"},
    {L"la", L"ぁ"}, {L"li", L"ぃ"}, {L"lu", L"ぅ"}, {L"le", L"ぇ"}, {L"lo", L"ぉ"},
    {L"xtu", L"っ"}, {L"ltu", L"っ"}, {L"xwa", L"ゎ"}, {L"lwa", L"ゎ"},
    {L"a", L"あ"}, {L"i", L"い"}, {L"u", L"う"}, {L"e", L"え"}, {L"o", L"お"},
    {L"-", L"ー"}, {L",", L"、"}, {L".", L"。"}, {L"/", L"・"}, {L"[", L"「"}, {L"]", L"」"},
    {L"!", L"！"}, {L"\"", L"＂"}, {L"#", L"＃"}, {L"$", L"＄"},
    {L"%", L"％"}, {L"&", L"＆"}, {L"'", L"＇"}, {L"(", L"（"},
    {L")", L"）"}, {L"=", L"＝"}, {L"~", L"～"}, {L"|", L"｜"},
    {L"`", L"｀"}, {L"{", L"｛"}, {L"+", L"＋"}, {L"*", L"＊"},
    {L"}", L"｝"}, {L"<", L"＜"}, {L">", L"＞"}, {L"?", L"？"},
    {L"_", L"＿"}, {L":", L"："}, {L"@", L"＠"}, {L"^", L"＾"},
};

[[nodiscard]] bool IsVowelOrY(const wchar_t character) noexcept {
    return character == L'a' || character == L'i' || character == L'u' || character == L'e' ||
           character == L'o' || character == L'y';
}

[[nodiscard]] bool IsConsonant(const wchar_t character) noexcept {
    return character >= L'a' && character <= L'z' && !IsVowelOrY(character);
}

[[nodiscard]] bool StartsWith(std::wstring_view text, std::wstring_view prefix) noexcept {
    return text.size() >= prefix.size() && text.substr(0, prefix.size()) == prefix;
}

[[nodiscard]] bool CouldBecomeMapping(std::wstring_view pending) noexcept {
    return std::ranges::any_of(kMappings, [pending](const Mapping& mapping) {
        return mapping.romaji.size() > pending.size() && StartsWith(mapping.romaji, pending);
    });
}

[[nodiscard]] const Mapping* BestMapping(std::wstring_view remaining) noexcept {
    const Mapping* best = nullptr;
    for (const Mapping& mapping : kMappings) {
        if (StartsWith(remaining, mapping.romaji) &&
            (best == nullptr || mapping.romaji.size() > best->romaji.size())) {
            best = &mapping;
        }
    }
    return best;
}

[[nodiscard]] std::vector<InputChunk> TokenizeInput(std::wstring_view raw_input) {
    std::vector<InputChunk> chunks;
    std::size_t index = 0;
    while (index < raw_input.size()) {
        const std::size_t start = index;
        const wchar_t current = raw_input[index];

        if (current == kCommittedN) {
            chunks.push_back({start, ++index, false});
            continue;
        }
        if (current == L'n') {
            if (index + 1 == raw_input.size()) {
                chunks.push_back({start, ++index, false});
                continue;
            }
            const wchar_t next = raw_input[index + 1];
            if (next == L'\'') {
                index += 2;
                chunks.push_back({start, index, false});
                continue;
            }
            if (next == L'n') {
                index += 2;
                chunks.push_back({start, index, false});
                continue;
            }
            if (!IsVowelOrY(next)) {
                ++index;
                chunks.push_back({start, index, true});
                continue;
            }
        }

        if (index + 1 < raw_input.size() && current == raw_input[index + 1] &&
            IsConsonant(current) && current != L'n') {
            chunks.push_back({start, ++index, false});
            continue;
        }

        const std::wstring_view remaining = raw_input.substr(index);
        const Mapping* best = BestMapping(remaining);
        if (best != nullptr) {
            index += best->romaji.size();
            chunks.push_back({start, index, false});
            continue;
        }
        if (CouldBecomeMapping(remaining)) {
            while (index < raw_input.size()) {
                chunks.push_back({index, index + 1, false});
                ++index;
            }
            break;
        }
        chunks.push_back({start, ++index, false});
    }
    return chunks;
}

[[nodiscard]] std::wstring MapWidth(std::wstring_view input, DWORD flags) {
    if (input.empty()) {
        return {};
    }

    const int source_length = static_cast<int>(input.size());
    const int required = LCMapStringEx(
        L"ja-JP", flags, input.data(), source_length, nullptr, 0, nullptr, nullptr, 0);
    if (required <= 0) {
        return std::wstring(input);
    }

    std::wstring output(static_cast<std::size_t>(required), L'\0');
    const int written = LCMapStringEx(
        L"ja-JP", flags, input.data(), source_length, output.data(), required, nullptr, nullptr, 0);
    if (written <= 0) {
        return std::wstring(input);
    }
    output.resize(static_cast<std::size_t>(written));
    return output;
}

}  // namespace

void RomajiComposer::Push(wchar_t character) {
    raw_input_.push_back(static_cast<wchar_t>(std::towlower(character)));
}

bool RomajiComposer::Pop() {
    if (raw_input_.empty()) {
        return false;
    }
    const std::vector<InputChunk> chunks = TokenizeInput(raw_input_);
    if (chunks.empty()) {
        raw_input_.clear();
        return true;
    }
    raw_input_.resize(chunks.back().start);
    if (chunks.size() >= 2 && chunks[chunks.size() - 2].contextual_n &&
        !raw_input_.empty() && raw_input_.back() == L'n') {
        raw_input_.back() = kCommittedN;
    }
    return true;
}

void RomajiComposer::Clear() {
    raw_input_.clear();
}

bool RomajiComposer::Empty() const noexcept {
    return raw_input_.empty();
}

std::wstring RomajiComposer::RawInput() const {
    std::wstring input = raw_input_;
    std::ranges::replace(input, kCommittedN, L'n');
    return input;
}

std::wstring RomajiComposer::CurrentText() const {
    return settings_.Punctuate(Render(false));
}

std::wstring RomajiComposer::CorrectionInput() const {
    return raw_input_;
}

bool RomajiComposer::CanCorrectRomaji(bool finalize) const {
    if (raw_input_.size() < 5 || raw_input_.size() > 64 ||
        !std::ranges::all_of(raw_input_, [](wchar_t character) {
            return (character >= L'a' && character <= L'z') || character == L'-' ||
                   character == L'\'' || character == kCommittedN;
        })) {
        return false;
    }
    if (!finalize) {
        const auto current = CurrentText();
        std::size_t start = current.size();
        while (start != 0 && current[start - 1] >= L'a' && current[start - 1] <= L'z') --start;
        const auto suffix = std::wstring_view(current).substr(start);
        // A valid unfinished syllable is not evidence of a typing error.
        if (suffix == L"n" || (!suffix.empty() && CouldBecomeMapping(suffix))) return false;
    }
    return true;
}

std::unordered_map<std::wstring, std::int64_t> RomajiComposer::CorrectionReadings(
    std::wstring_view input, bool finalize) {
    RomajiComposer original;
    for (const auto character : input) original.Push(character);
    if (!original.CanCorrectRomaji(finalize)) return {};
    const auto& raw = original.raw_input_;
    const auto unchanged = original.Render(finalize);
    std::unordered_map<std::wstring, std::int64_t> readings;
    const auto add = [&](std::wstring spelling, std::int64_t penalty) {
        RomajiComposer corrected;
        corrected.raw_input_ = std::move(spelling);
        auto reading = corrected.Render(finalize);
        if (reading == unchanged || reading.size() < 3 || reading.size() > 24 ||
            !std::ranges::all_of(reading, [](wchar_t character) {
                return (character >= L'ぁ' && character <= L'ゖ') || character == L'ー';
            })) return;
        const auto [iterator, inserted] = readings.try_emplace(std::move(reading), penalty);
        if (!inserted) iterator->second = (std::min)(iterator->second, penalty);
    };
    for (std::size_t position = 0; position < raw.size(); ++position) {
        // The private marker represents an already committed 'n'. Neither it
        // nor its syllable boundary may be changed by a one-key correction.
        if (raw[position] == kCommittedN) continue;
        auto spelling = raw;
        spelling.erase(position, 1);
        const bool repeated_letter = raw[position] >= L'a' && raw[position] <= L'z' &&
            ((position > 0 && raw[position - 1] == raw[position]) ||
             (position + 1 < raw.size() && raw[position + 1] == raw[position]));
        // A repeat is only evidence for ranking a correction, never a reason
        // to rewrite ordinary input such as gakkou, shinnyou, or ookii.
        add(std::move(spelling), repeated_letter ? 5000 : 9000);
        if (position + 1 < raw.size() && raw[position + 1] != kCommittedN &&
            raw[position] != raw[position + 1]) {
            spelling = raw;
            std::swap(spelling[position], spelling[position + 1]);
            add(std::move(spelling), 6000);
        }
    }
    constexpr std::wstring_view alphabet = L"abcdefghijklmnopqrstuvwxyz-'";
    for (std::size_t position = 0; position <= raw.size(); ++position) {
        for (const auto character : alphabet) {
            auto spelling = raw;
            spelling.insert(position, 1, character);
            add(std::move(spelling), 9000);
            const auto replacement_penalty = position < raw.size()
                ? QwertyReplacementPenalty(raw[position], character) : 0;
            if (replacement_penalty != 0) {
                spelling = raw;
                spelling[position] = character;
                add(std::move(spelling), replacement_penalty);
            }
        }
    }
    return readings;
}

std::wstring RomajiComposer::FinalizedHiragana() const {
    return settings_.Punctuate(Render(true));
}

std::wstring RomajiComposer::ToKatakana(std::wstring_view hiragana) {
    std::wstring output(hiragana);
    for (wchar_t& character : output) {
        if (character >= L'ぁ' && character <= L'ゖ') {
            character = static_cast<wchar_t>(character + 0x60);
        }
    }
    return output;
}

std::wstring RomajiComposer::ToHalfwidthKatakana(std::wstring_view hiragana) {
    return MapWidth(ToKatakana(hiragana), LCMAP_KATAKANA | LCMAP_HALFWIDTH);
}

std::wstring RomajiComposer::ToFullwidthLatin(std::wstring_view latin) {
    return MapWidth(latin, LCMAP_FULLWIDTH);
}

std::wstring RomajiComposer::Render(bool finalize) const {
    std::wstring output;
    output.reserve(raw_input_.size());

    std::size_t index = 0;
    while (index < raw_input_.size()) {
        const wchar_t current = raw_input_[index];

        if (current == kCommittedN) {
            output.append(L"ん");
            ++index;
            continue;
        }

        if (current == L'n') {
            if (index + 1 == raw_input_.size()) {
                output.append(finalize ? L"ん" : L"n");
                ++index;
                continue;
            }

            const wchar_t next = raw_input_[index + 1];
            if (next == L'\'') {
                output.append(L"ん");
                index += 2;
                continue;
            }
            if (next == L'n') {
                output.append(L"ん");
                index += 2;
                continue;
            }
            if (!IsVowelOrY(next)) {
                output.append(L"ん");
                ++index;
                continue;
            }
        }

        if (index + 1 < raw_input_.size() && current == raw_input_[index + 1] &&
            IsConsonant(current) && current != L'n') {
            output.append(L"っ");
            ++index;
            continue;
        }

        const std::wstring_view remaining(raw_input_.data() + index, raw_input_.size() - index);
        const Mapping* best = BestMapping(remaining);

        if (best != nullptr) {
            output.append(best->kana);
            index += best->romaji.size();
            continue;
        }

        if (!finalize && CouldBecomeMapping(remaining)) {
            output.append(remaining);
            break;
        }

        output.push_back(current);
        ++index;
    }

    return output;
}

}  // namespace commonime
