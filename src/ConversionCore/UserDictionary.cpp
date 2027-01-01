#include "UserDictionary.h"

#include <algorithm>
#include <cstring>
#include <fstream>
#include <limits>
#include <optional>
#include <sstream>
#include <unordered_set>

namespace commonime {

namespace {

std::string ToUtf8(std::wstring_view text) {
    if (text.empty()) {
        return {};
    }
    const int required = WideCharToMultiByte(
        CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    if (required <= 0) {
        return {};
    }
    std::string out(static_cast<std::size_t>(required), '\0');
    WideCharToMultiByte(
        CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), required, nullptr, nullptr);
    return out;
}

std::wstring FromUtf8(std::string_view text) {
    if (text.empty()) {
        return {};
    }
    const int required = MultiByteToWideChar(
        CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    if (required <= 0) {
        return {};
    }
    std::wstring out(static_cast<std::size_t>(required), L'\0');
    MultiByteToWideChar(
        CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), required);
    return out;
}

std::wstring NormalizePos(std::wstring_view pos) {
    if (pos == L"固有名詞" || pos == L"短縮よみ" || pos == L"名詞") {
        return std::wstring(pos);
    }
    return L"名詞";
}

bool QueryFileStamp(
    const std::filesystem::path& path, std::uint64_t& write_stamp, std::uint64_t& file_size) noexcept {
    WIN32_FILE_ATTRIBUTE_DATA data{};
    if (GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &data) == 0) {
        write_stamp = 0;
        file_size = 0;
        return false;
    }
    write_stamp = (static_cast<std::uint64_t>(data.ftLastWriteTime.dwHighDateTime) << 32U) |
                  static_cast<std::uint64_t>(data.ftLastWriteTime.dwLowDateTime);
    file_size = (static_cast<std::uint64_t>(data.nFileSizeHigh) << 32U) |
                static_cast<std::uint64_t>(data.nFileSizeLow);
    return true;
}

std::string DecodeStreamToUtf8(std::istream& stream) {
    std::string raw(
        (std::istreambuf_iterator<char>(stream)),
        std::istreambuf_iterator<char>());
    if (raw.size() >= 2 &&
        static_cast<unsigned char>(raw[0]) == 0xFFU &&
        static_cast<unsigned char>(raw[1]) == 0xFEU) {
        // UTF-16LE BOM (e.g. Microsoft IME dictionary export)
        const std::size_t wchar_count = (raw.size() - 2) / 2;
        std::wstring wide(wchar_count, L'\0');
        std::memcpy(wide.data(), raw.data() + 2, wchar_count * 2);
        return ToUtf8(wide);
    }
    if (raw.size() >= 3 &&
        static_cast<unsigned char>(raw[0]) == 0xEFU &&
        static_cast<unsigned char>(raw[1]) == 0xBBU &&
        static_cast<unsigned char>(raw[2]) == 0xBFU) {
        raw.erase(0, 3);
    }
    return raw;
}

std::optional<std::vector<UserDictionaryEntry>> TryParseJsonArray(std::string_view text) {
    std::size_t pos = 0;
    const auto skip_ws = [&]() {
        while (pos < text.size() &&
               (text[pos] == ' ' || text[pos] == '\t' || text[pos] == '\r' || text[pos] == '\n')) {
            ++pos;
        }
    };
    const auto parse_string = [&]() -> std::optional<std::string> {
        skip_ws();
        if (pos >= text.size() || text[pos] != '"') return std::nullopt;
        ++pos;
        std::string out;
        while (pos < text.size()) {
            const char ch = text[pos++];
            if (ch == '"') return out;
            if (ch == '\\') {
                if (pos >= text.size()) return std::nullopt;
                const char esc = text[pos++];
                switch (esc) {
                case '"': case '\\': case '/': out.push_back(esc); break;
                case 'b': out.push_back('\b'); break;
                case 'f': out.push_back('\f'); break;
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
                case 'u': {
                    if (pos + 4 > text.size()) return std::nullopt;
                    unsigned int code = 0;
                    for (int i = 0; i < 4; ++i) {
                        const char h = text[pos++];
                        code <<= 4;
                        if (h >= '0' && h <= '9') code |= static_cast<unsigned int>(h - '0');
                        else if (h >= 'a' && h <= 'f') code |= static_cast<unsigned int>(h - 'a' + 10);
                        else if (h >= 'A' && h <= 'F') code |= static_cast<unsigned int>(h - 'A' + 10);
                        else return std::nullopt;
                    }
                    const wchar_t wc = static_cast<wchar_t>(code);
                    out.append(ToUtf8(std::wstring_view(&wc, 1)));
                    break;
                }
                default: return std::nullopt;
                }
            } else {
                out.push_back(ch);
            }
        }
        return std::nullopt;
    };
    const auto skip_value = [&](auto&& self) -> bool {
        skip_ws();
        if (pos >= text.size()) return false;
        const char ch = text[pos];
        if (ch == '"') return parse_string().has_value();
        if (ch == '{') {
            ++pos;
            skip_ws();
            if (pos < text.size() && text[pos] == '}') { ++pos; return true; }
            while (pos < text.size()) {
                if (!parse_string().has_value()) return false;
                skip_ws();
                if (pos >= text.size() || text[pos++] != ':') return false;
                if (!self(self)) return false;
                skip_ws();
                if (pos < text.size() && text[pos] == ',') { ++pos; continue; }
                if (pos < text.size() && text[pos] == '}') { ++pos; return true; }
                return false;
            }
            return false;
        }
        if (ch == '[') {
            ++pos;
            skip_ws();
            if (pos < text.size() && text[pos] == ']') { ++pos; return true; }
            while (pos < text.size()) {
                if (!self(self)) return false;
                skip_ws();
                if (pos < text.size() && text[pos] == ',') { ++pos; continue; }
                if (pos < text.size() && text[pos] == ']') { ++pos; return true; }
                return false;
            }
            return false;
        }
        while (pos < text.size() && text[pos] != ',' && text[pos] != '}' &&
               text[pos] != ']' && text[pos] != ' ' && text[pos] != '\t' &&
               text[pos] != '\r' && text[pos] != '\n') {
            ++pos;
        }
        return true;
    };

    skip_ws();
    if (pos >= text.size() || text[pos] != '[') return std::nullopt;
    ++pos;
    std::vector<UserDictionaryEntry> parsed;
    skip_ws();
    if (pos < text.size() && text[pos] == ']') return parsed;
    while (pos < text.size()) {
        skip_ws();
        if (pos >= text.size() || text[pos++] != '{') return std::nullopt;
        std::wstring reading;
        std::wstring surface;
        std::wstring pos_tag = L"名詞";
        skip_ws();
        if (pos < text.size() && text[pos] != '}') {
            while (pos < text.size()) {
                const auto key = parse_string();
                if (!key.has_value()) return std::nullopt;
                skip_ws();
                if (pos >= text.size() || text[pos++] != ':') return std::nullopt;
                if (*key == "reading") {
                    const auto val = parse_string();
                    if (!val.has_value()) return std::nullopt;
                    reading = FromUtf8(*val);
                } else if (*key == "surface" || *key == "word") {
                    const auto val = parse_string();
                    if (!val.has_value()) return std::nullopt;
                    surface = FromUtf8(*val);
                } else if (*key == "pos") {
                    const auto val = parse_string();
                    if (!val.has_value()) return std::nullopt;
                    pos_tag = NormalizePos(FromUtf8(*val));
                } else {
                    if (!skip_value(skip_value)) return std::nullopt;
                }
                skip_ws();
                if (pos < text.size() && text[pos] == ',') { ++pos; continue; }
                if (pos < text.size() && text[pos] == '}') { ++pos; break; }
                return std::nullopt;
            }
        } else if (pos < text.size()) {
            ++pos;
        }
        if (!reading.empty() && !surface.empty()) {
            parsed.push_back({std::move(reading), std::move(surface), std::move(pos_tag)});
        }
        skip_ws();
        if (pos < text.size() && text[pos] == ',') { ++pos; continue; }
        if (pos < text.size() && text[pos] == ']') return parsed;
        return std::nullopt;
    }
    return std::nullopt;
}

std::vector<UserDictionaryEntry> ParseTsvStream(std::istream& stream) {
    const std::string decoded = DecodeStreamToUtf8(stream);
    if (const auto json_entries = TryParseJsonArray(decoded); json_entries.has_value()) {
        return *json_entries;
    }
    std::istringstream iss(decoded);
    std::vector<UserDictionaryEntry> parsed;
    std::string line;
    while (std::getline(iss, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        if (line.empty() || line[0] == '#' || line[0] == '!') {
            continue;
        }
        const std::size_t first_tab = line.find('\t');
        if (first_tab == std::string::npos) {
            continue;
        }
        const std::size_t second_tab = line.find('\t', first_tab + 1);
        std::wstring reading = FromUtf8(std::string_view(line).substr(0, first_tab));
        std::wstring surface = FromUtf8(
            second_tab == std::string::npos
                ? std::string_view(line).substr(first_tab + 1)
                : std::string_view(line).substr(first_tab + 1, second_tab - first_tab - 1));
        std::wstring pos = second_tab == std::string::npos
                               ? L"名詞"
                               : NormalizePos(FromUtf8(std::string_view(line).substr(second_tab + 1)));
        if (reading.empty() || surface.empty()) {
            continue;
        }
        parsed.push_back({std::move(reading), std::move(surface), std::move(pos)});
    }
    return parsed;
}

}  // namespace

std::filesystem::path UserDictionary::DefaultStoragePath() {
    const DWORD size = GetEnvironmentVariableW(L"LOCALAPPDATA", nullptr, 0);
    if (!size) {
        return {};
    }
    std::wstring folder(size, L'\0');
    const DWORD copied = GetEnvironmentVariableW(L"LOCALAPPDATA", folder.data(), size);
    if (!copied || copied >= size) {
        return {};
    }
    folder.resize(copied);
    return std::filesystem::path(folder) / L"CommonIME" / L"user-dictionary.tsv";
}

UserDictionary::UserDictionary()
    : UserDictionary(DefaultStoragePath(), L"Local\\CommonIME.UserDictionary") {}

UserDictionary::UserDictionary(std::filesystem::path storage_path, std::wstring mutex_name)
    : storage_path_(std::move(storage_path)) {
    if (!mutex_name.empty()) {
        mutex_ = CreateMutexW(nullptr, FALSE, mutex_name.c_str());
    }
    Refresh();
}

UserDictionary::~UserDictionary() {
    if (mutex_ != nullptr) {
        CloseHandle(mutex_);
        mutex_ = nullptr;
    }
}

bool UserDictionary::Lock(DWORD timeout) const {
    if (mutex_ == nullptr) {
        return true;
    }
    const DWORD wait = WaitForSingleObject(mutex_, timeout);
    return wait == WAIT_OBJECT_0 || wait == WAIT_ABANDONED;
}

void UserDictionary::Unlock() const {
    if (mutex_ != nullptr) {
        ReleaseMutex(mutex_);
    }
}

bool UserDictionary::IsValidField(std::wstring_view value) noexcept {
    if (value.empty() || value.size() > 128) {
        return false;
    }
    return std::ranges::none_of(value, [](wchar_t ch) {
        return ch == L'\t' || ch == L'\r' || ch == L'\n';
    });
}

void UserDictionary::RebuildIndex() {
    by_reading_.clear();
    for (std::size_t i = 0; i < entries_.size(); ++i) {
        by_reading_[entries_[i].reading].push_back(i);
    }
}

bool UserDictionary::LoadLocked() {
    std::uint64_t stamp = 0;
    std::uint64_t size = 0;
    const bool exists = QueryFileStamp(storage_path_, stamp, size);
    if (loaded_once_ && stamp == last_write_stamp_ && size == last_file_size_) {
        return false;
    }
    loaded_once_ = true;
    last_write_stamp_ = stamp;
    last_file_size_ = size;
    if (!exists) {
        const bool had_entries = !entries_.empty();
        entries_.clear();
        by_reading_.clear();
        return had_entries;
    }
    std::ifstream file(storage_path_, std::ios::binary);
    if (!file) {
        return false;
    }
    auto parsed = ParseTsvStream(file);
    std::vector<UserDictionaryEntry> deduped;
    deduped.reserve(parsed.size());
    for (auto& entry : parsed) {
        if (!IsValidField(entry.reading) || !IsValidField(entry.surface)) {
            continue;
        }
        const auto existing = std::ranges::find_if(deduped, [&](const UserDictionaryEntry& item) {
            return item.reading == entry.reading && item.surface == entry.surface;
        });
        if (existing != deduped.end()) {
            existing->pos = std::move(entry.pos);
        } else {
            deduped.push_back(std::move(entry));
        }
    }
    const bool changed = deduped != entries_;
    entries_ = std::move(deduped);
    RebuildIndex();
    return changed;
}

bool UserDictionary::SaveLocked() const {
    if (storage_path_.empty()) {
        return false;
    }
    std::error_code error;
    std::filesystem::create_directories(storage_path_.parent_path(), error);
    if (error) {
        return false;
    }
    const std::filesystem::path temporary =
        storage_path_.wstring() + L".tmp." + std::to_wstring(GetCurrentProcessId());
    {
        std::ofstream file(temporary, std::ios::binary | std::ios::trunc);
        if (!file) {
            return false;
        }
        for (const auto& entry : entries_) {
            file << ToUtf8(entry.reading) << '\t' << ToUtf8(entry.surface) << '\t'
                 << ToUtf8(NormalizePos(entry.pos)) << '\n';
        }
        file.flush();
        if (!file) {
            file.close();
            std::filesystem::remove(temporary, error);
            return false;
        }
    }
    if (MoveFileExW(
            temporary.c_str(),
            storage_path_.c_str(),
            MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0) {
        return true;
    }
    std::filesystem::remove(temporary, error);
    return false;
}

bool UserDictionary::Refresh() {
    if (storage_path_.empty()) {
        return false;
    }
    if (!Lock()) {
        return false;
    }
    const bool changed = LoadLocked();
    Unlock();
    return changed;
}

std::vector<UserDictionaryEntry> UserDictionary::Entries() const {
    return entries_;
}

bool UserDictionary::AddEntry(UserDictionaryEntry entry) {
    if (!IsValidField(entry.reading) || !IsValidField(entry.surface)) {
        return false;
    }
    entry.pos = NormalizePos(entry.pos);
    if (!Lock()) {
        return false;
    }
    LoadLocked();
    const auto existing = std::ranges::find_if(entries_, [&](const UserDictionaryEntry& item) {
        return item.reading == entry.reading && item.surface == entry.surface;
    });
    if (existing != entries_.end()) {
        existing->pos = entry.pos;
    } else {
        entries_.push_back(std::move(entry));
    }
    RebuildIndex();
    const bool saved = SaveLocked();
    if (saved) {
        QueryFileStamp(storage_path_, last_write_stamp_, last_file_size_);
        loaded_once_ = true;
    }
    Unlock();
    return saved;
}

bool UserDictionary::RemoveEntry(std::wstring_view reading, std::wstring_view surface) {
    if (!Lock()) {
        return false;
    }
    LoadLocked();
    const std::size_t before = entries_.size();
    std::erase_if(entries_, [&](const UserDictionaryEntry& item) {
        return item.reading == reading && item.surface == surface;
    });
    if (entries_.size() == before) {
        Unlock();
        return false;
    }
    RebuildIndex();
    const bool saved = SaveLocked();
    if (saved) {
        QueryFileStamp(storage_path_, last_write_stamp_, last_file_size_);
        loaded_once_ = true;
    }
    Unlock();
    return saved;
}

bool UserDictionary::ImportTsv(const std::filesystem::path& source, std::size_t* added_count) {
    if (added_count != nullptr) {
        *added_count = 0;
    }
    std::ifstream input(source, std::ios::binary);
    if (!input) {
        return false;
    }
    auto parsed = ParseTsvStream(input);
    if (!Lock()) {
        return false;
    }
    LoadLocked();
    std::size_t added = 0;
    for (auto& entry : parsed) {
        if (!IsValidField(entry.reading) || !IsValidField(entry.surface)) {
            continue;
        }
        entry.pos = NormalizePos(entry.pos);
        const auto existing = std::ranges::find_if(entries_, [&](const UserDictionaryEntry& item) {
            return item.reading == entry.reading && item.surface == entry.surface;
        });
        if (existing != entries_.end()) {
            existing->pos = entry.pos;
        } else {
            entries_.push_back(std::move(entry));
            ++added;
        }
    }
    RebuildIndex();
    const bool saved = SaveLocked();
    if (saved) {
        QueryFileStamp(storage_path_, last_write_stamp_, last_file_size_);
        loaded_once_ = true;
        if (added_count != nullptr) {
            *added_count = added;
        }
    }
    Unlock();
    return saved;
}

bool UserDictionary::ExportTsv(const std::filesystem::path& destination) const {
    if (destination.empty()) {
        return false;
    }
    std::ofstream file(destination, std::ios::binary | std::ios::trunc);
    if (!file) {
        return false;
    }
    for (const auto& entry : entries_) {
        file << ToUtf8(entry.reading) << '\t' << ToUtf8(entry.surface) << '\t'
             << ToUtf8(NormalizePos(entry.pos)) << '\n';
    }
    file.flush();
    return static_cast<bool>(file);
}

std::vector<UserDictionaryEntry> UserDictionary::LookupExact(std::wstring_view reading) const {
    std::vector<UserDictionaryEntry> result;
    const auto it = by_reading_.find(std::wstring(reading));
    if (it == by_reading_.end()) {
        return result;
    }
    result.reserve(it->second.size());
    for (const std::size_t index : it->second) {
        result.push_back(entries_[index]);
    }
    return result;
}

std::vector<ConversionCandidate> UserDictionary::PredictPrefix(
    std::wstring_view prefix, std::size_t maximum_candidates) const {
    std::vector<ConversionCandidate> results;
    if (prefix.empty() || maximum_candidates == 0 || entries_.empty()) {
        return results;
    }
    std::unordered_set<std::wstring> seen;
    for (const auto& entry : entries_) {
        if (entry.reading.size() <= prefix.size() || !entry.reading.starts_with(prefix)) {
            continue;
        }
        if (!seen.insert(entry.surface).second) {
            continue;
        }
        ConversionCandidate candidate;
        candidate.text = entry.surface;
        candidate.score = -100000 + static_cast<std::int64_t>(results.size());
        candidate.ui_flags = kCandidateUiPrediction | kCandidateUiLearned |
                             (entry.pos == L"固有名詞" ? kCandidateUiProperNoun : kCandidateUiNone);
        candidate.exact_dictionary_match = true;
        results.push_back(std::move(candidate));
        if (results.size() >= maximum_candidates) {
            break;
        }
    }
    return results;
}

void UserDictionary::InjectExactCandidates(
    std::wstring_view reading, std::vector<ConversionCandidate>& candidates) const {
    const auto matches = LookupExact(reading);
    if (matches.empty()) {
        return;
    }
    std::int64_t lead_score = 0;
    for (const auto& candidate : candidates) {
        if (candidate.score != (std::numeric_limits<std::int64_t>::max)()) {
            lead_score = candidate.score;
            break;
        }
    }
    std::vector<ConversionCandidate> injected;
    injected.reserve(matches.size());
    std::unordered_set<std::wstring> matched_surfaces;
    for (std::size_t i = 0; i < matches.size(); ++i) {
        const auto& entry = matches[i];
        if (!matched_surfaces.insert(entry.surface).second) {
            continue;
        }
        ConversionCandidate candidate;
        candidate.text = entry.surface;
        candidate.score = lead_score - 10000 + static_cast<std::int64_t>(i);
        candidate.ui_flags = kCandidateUiLearned |
                             (entry.pos == L"固有名詞" ? kCandidateUiProperNoun : kCandidateUiNone);
        candidate.exact_dictionary_match = true;
        injected.push_back(std::move(candidate));
    }
    std::erase_if(candidates, [&](const ConversionCandidate& candidate) {
        return matched_surfaces.contains(candidate.text);
    });
    candidates.insert(candidates.begin(), injected.begin(), injected.end());
}

}  // namespace commonime
