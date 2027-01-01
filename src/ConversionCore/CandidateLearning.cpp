#include "CandidateLearning.h"
#include "RomajiComposer.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <fstream>
#include <iterator>
#include <limits>
#include <system_error>
#include <utility>

namespace commonime {
namespace {

constexpr std::array<char, 8> kMagic{'C', 'I', 'L', 'R', 'N', '0', '0', '1'};
constexpr std::uint32_t kFormatVersion = 3;
constexpr std::uint32_t kContextFormatVersion = 2;
constexpr std::uint32_t kLegacyFormatVersion = 1;
constexpr std::uint8_t kExplicitSelectionFlag = 0x01;
constexpr std::size_t kHeaderSize = 16;
constexpr std::size_t kMaximumFileSize = 8 * 1024 * 1024;
constexpr std::uint32_t kMaximumEntries = 50000;
constexpr std::size_t kMaximumFieldBytes = 1024;
constexpr std::uint32_t kMaximumCount = 1000000;
constexpr wchar_t kDefaultMutexName[] = L"Local\\CommonIME.CandidateLearning";

template <typename T>
[[nodiscard]] bool ReadValue(
    const std::vector<std::byte>& data, std::size_t offset, T& value) noexcept {
    if (offset > data.size() || sizeof(T) > data.size() - offset) {
        return false;
    }
    std::memcpy(&value, data.data() + offset, sizeof(T));
    return true;
}

template <typename T>
void AppendValue(std::vector<std::byte>& output, const T& value) {
    const std::size_t old_size = output.size();
    output.resize(old_size + sizeof(T));
    std::memcpy(output.data() + old_size, &value, sizeof(T));
}

[[nodiscard]] std::string ToUtf8(std::wstring_view text) {
    if (text.empty()) {
        return {};
    }
    const int required = WideCharToMultiByte(
        CP_UTF8,
        WC_ERR_INVALID_CHARS,
        text.data(),
        static_cast<int>(text.size()),
        nullptr,
        0,
        nullptr,
        nullptr);
    if (required <= 0) {
        return {};
    }
    std::string output(static_cast<std::size_t>(required), '\0');
    return WideCharToMultiByte(
               CP_UTF8,
               WC_ERR_INVALID_CHARS,
               text.data(),
               static_cast<int>(text.size()),
               output.data(),
               required,
               nullptr,
               nullptr) == required
               ? output
               : std::string{};
}

[[nodiscard]] std::wstring FromUtf8(const char* data, std::size_t size) {
    if (data == nullptr || size == 0) {
        return {};
    }
    const int required = MultiByteToWideChar(
        CP_UTF8, MB_ERR_INVALID_CHARS, data, static_cast<int>(size), nullptr, 0);
    if (required <= 0) {
        return {};
    }
    std::wstring output(static_cast<std::size_t>(required), L'\0');
    return MultiByteToWideChar(
               CP_UTF8,
               MB_ERR_INVALID_CHARS,
               data,
               static_cast<int>(size),
               output.data(),
               required) == required
               ? output
               : std::wstring{};
}

}  // namespace

CandidateLearning::CandidateLearning()
    : CandidateLearning(DefaultStoragePath(), kDefaultMutexName) {}

CandidateLearning::CandidateLearning(
    std::filesystem::path storage_path, std::wstring mutex_name)
    : storage_path_(std::move(storage_path)) {
    if (!storage_path_.empty() && !mutex_name.empty()) {
        mutex_ = CreateMutexW(nullptr, FALSE, mutex_name.c_str());
    }
}

CandidateLearning::~CandidateLearning() {
    if (mutex_ != nullptr) {
        CloseHandle(mutex_);
        mutex_ = nullptr;
    }
}

bool CandidateLearning::IsEnabled() const noexcept {
    return !storage_path_.empty() && mutex_ != nullptr;
}

void CandidateLearning::Reorder(
    std::wstring_view reading,
    std::vector<ConversionCandidate>& candidates,
    std::wstring_view context) {
    (void)Refresh();
    ReorderLoaded(reading, candidates, context);
}

bool CandidateLearning::Refresh() {
    // Another application saving learning must not stall interactive input.
    if (!IsEnabled() || !Lock(0)) {
        return false;
    }
    auto previous_counts = std::move(counts_);
    auto previous_explicit = std::move(explicit_keys_);
    const bool loaded = LoadLocked();
    if (!loaded) {
        counts_ = std::move(previous_counts);
        explicit_keys_ = std::move(previous_explicit);
    }
    Unlock();
    return loaded;
}

std::uint32_t CandidateLearning::ExplicitCountCached(
    std::wstring_view reading, std::wstring_view text, std::wstring_view context) const {
    return ExplicitCountLocked(reading, text, context);
}

void CandidateLearning::ReorderCached(
    std::wstring_view reading,
    std::vector<ConversionCandidate>& candidates,
    std::wstring_view context) const {
    if (candidates.empty()) return;
    const std::wstring preferred = context.empty() ? std::wstring{} : candidates.front().text;
    const std::wstring added = ReorderLoaded(reading, candidates, context);
    // Preserve the contextual winner unless this exact context was learned. A
    // learned word the converter cannot build at all (日高屋) outranks it anyway.
    if (!preferred.empty() && candidates.front().text != added &&
        ExplicitCountLocked(reading, candidates.front().text, context) == 0) {
        const auto found = std::ranges::find(candidates, preferred, &ConversionCandidate::text);
        std::rotate(candidates.begin(), found, std::next(found));
    }
}

std::wstring CandidateLearning::ReorderLoaded(
    std::wstring_view reading,
    std::vector<ConversionCandidate>& candidates,
    std::wstring_view context) const {
    if (!IsEnabled() || reading.empty()) {
        return {};
    }
    // F7 can explicitly select a literal absent from the dictionary, even when
    // the fixed katakana slot is disabled. Restore only that exact learned form.
    const std::wstring katakana = RomajiComposer::ToKatakana(reading);
    if (katakana != reading &&
        (ExplicitCountLocked(reading, katakana, {}) > 0 ||
         ExplicitCountLocked(reading, katakana, context) > 0) &&
        std::ranges::find(candidates, katakana, &ConversionCandidate::text) == candidates.end()) {
        ConversionCandidate candidate;
        candidate.text = katakana;
        candidate.ui_flags = kCandidateUiKana;
        if (!candidates.empty()) {
            candidate.score = candidates.front().score;
            candidate.comparison_cost = candidates.front().comparison_cost;
        }
        candidates.push_back(std::move(candidate));
    }
    // A word the user assembled from segments (日高 + 屋) is learned for the
    // whole reading. Restore it when the converter does not produce it.
    std::wstring added;
    for (const LearningKey& key : explicit_keys_) {
        if (key.reading.size() != reading.size() || key.reading != reading || !key.context.empty() ||
            std::ranges::find(candidates, key.text, &ConversionCandidate::text) != candidates.end()) {
            continue;
        }
        ConversionCandidate candidate;
        candidate.text = key.text;
        if (!candidates.empty()) {
            candidate.score = candidates.front().score;
            candidate.comparison_cost = candidates.front().comparison_cost;
        }
        candidates.push_back(std::move(candidate));
        if (added.empty()) added = key.text;
    }
    std::stable_sort(
        candidates.begin(),
        candidates.end(),
        [this, reading, context](const ConversionCandidate& left, const ConversionCandidate& right) {
            const std::uint32_t left_context = ExplicitCountLocked(reading, left.text, context);
            const std::uint32_t right_context = ExplicitCountLocked(reading, right.text, context);
            if (left_context != right_context) {
                return left_context > right_context;
            }
            return ExplicitCountLocked(reading, left.text, {}) >
                   ExplicitCountLocked(reading, right.text, {});
        });
    for (ConversionCandidate& candidate : candidates) {
        candidate.ui_flags &= ~kCandidateUiLearned;
        if (ExplicitCountLocked(reading, candidate.text, context) > 0 ||
            ExplicitCountLocked(reading, candidate.text, {}) > 0) {
            candidate.ui_flags |= kCandidateUiLearned;
        }
    }
    return added;
}

bool CandidateLearning::Learn(std::span<const LearnedCandidate> candidates) {
    if (!learning_enabled_ || !IsEnabled() || candidates.empty() || !Lock()) {
        return false;
    }
    (void)LoadLocked();
    bool changed = false;
    for (const LearnedCandidate& candidate : candidates) {
        const std::string reading = ToUtf8(candidate.reading);
        const std::string text = ToUtf8(candidate.text);
        const std::string context = ToUtf8(candidate.context);
        if (reading.empty() || text.empty() || reading.size() > kMaximumFieldBytes ||
            text.size() > kMaximumFieldBytes || context.size() > kMaximumFieldBytes) {
            continue;
        }
        const LearningKey key{candidate.reading, candidate.text, candidate.context};
        explicit_keys_.insert(key);
        std::uint32_t& count = counts_[key];
        if (count < kMaximumCount) {
            ++count;
            changed = true;
        }
    }
    if (counts_.size() > kMaximumEntries) {
        TrimLocked();
    }
    const bool saved = !changed || SaveLocked();
    Unlock();
    return changed && saved;
}

std::uint32_t CandidateLearning::LearnedCount(
    std::wstring_view reading, std::wstring_view text, std::wstring_view context) {
    if (!IsEnabled() || !Lock()) {
        return 0;
    }
    (void)LoadLocked();
    const std::uint32_t count = CountLocked(reading, text, context);
    Unlock();
    return count;
}

std::size_t CandidateLearning::LearningKeyHash::operator()(
    const LearningKey& key) const noexcept {
    const std::size_t first = std::hash<std::wstring>{}(key.reading);
    const std::size_t second = std::hash<std::wstring>{}(key.text);
    const std::size_t combined =
        first ^ (second + 0x9e3779b9U + (first << 6U) + (first >> 2U));
    const std::size_t third = std::hash<std::wstring>{}(key.context);
    return combined ^ (third + 0x9e3779b9U + (combined << 6U) + (combined >> 2U));
}

std::filesystem::path CandidateLearning::DefaultStoragePath() {
    const DWORD required = GetEnvironmentVariableW(L"LOCALAPPDATA", nullptr, 0);
    if (required <= 1) {
        return {};
    }
    std::wstring local_app_data(static_cast<std::size_t>(required), L'\0');
    const DWORD copied = GetEnvironmentVariableW(
        L"LOCALAPPDATA", local_app_data.data(), required);
    if (copied == 0 || copied >= required) {
        return {};
    }
    local_app_data.resize(copied);
    return std::filesystem::path(local_app_data) / L"CommonIME" / L"learning.bin";
}

bool CandidateLearning::Lock(DWORD timeout) {
    if (mutex_ == nullptr) {
        return false;
    }
    const DWORD result = WaitForSingleObject(mutex_, timeout);
    return result == WAIT_OBJECT_0 || result == WAIT_ABANDONED;
}

void CandidateLearning::Unlock() {
    if (mutex_ != nullptr) {
        ReleaseMutex(mutex_);
    }
}

bool CandidateLearning::LoadLocked() {
    counts_.clear();
    explicit_keys_.clear();
    std::error_code error;
    if (!std::filesystem::exists(storage_path_, error)) {
        return !error;
    }
    const std::uintmax_t file_size = std::filesystem::file_size(storage_path_, error);
    if (error || file_size < kHeaderSize || file_size > kMaximumFileSize) {
        return false;
    }

    std::ifstream input(storage_path_, std::ios::binary);
    if (!input) {
        return false;
    }
    std::vector<std::byte> data(static_cast<std::size_t>(file_size));
    input.read(reinterpret_cast<char*>(data.data()), static_cast<std::streamsize>(data.size()));
    if (!input || std::memcmp(data.data(), kMagic.data(), kMagic.size()) != 0) {
        return false;
    }

    std::uint32_t version = 0;
    std::uint32_t entry_count = 0;
    if (!ReadValue(data, 8, version) || !ReadValue(data, 12, entry_count) ||
        (version != kLegacyFormatVersion && version != kContextFormatVersion &&
         version != kFormatVersion) ||
        entry_count > kMaximumEntries) {
        return false;
    }

    std::size_t position = kHeaderSize;
    for (std::uint32_t index = 0; index < entry_count; ++index) {
        std::uint16_t reading_size = 0;
        std::uint16_t text_size = 0;
        std::uint16_t context_size = 0;
        std::uint32_t count = 0;
        std::uint8_t entry_flags = 0;
        const std::size_t record_header_size =
            version == kFormatVersion ? 11 :
            version == kContextFormatVersion ? 10 : 8;
        const bool header_valid = version == kFormatVersion
                                      ? ReadValue(data, position, context_size) &&
                                            ReadValue(data, position + 2, reading_size) &&
                                            ReadValue(data, position + 4, text_size) &&
                                            ReadValue(data, position + 6, count) &&
                                            ReadValue(data, position + 10, entry_flags)
                                      : version == kContextFormatVersion
                                      ? ReadValue(data, position, context_size) &&
                                            ReadValue(data, position + 2, reading_size) &&
                                            ReadValue(data, position + 4, text_size) &&
                                            ReadValue(data, position + 6, count)
                                      : ReadValue(data, position, reading_size) &&
                                            ReadValue(data, position + 2, text_size) &&
                                            ReadValue(data, position + 4, count);
        if (!header_valid ||
            reading_size == 0 || text_size == 0 ||
            context_size > static_cast<std::uint16_t>(kMaximumFieldBytes) ||
            reading_size > static_cast<std::uint16_t>(kMaximumFieldBytes) ||
            text_size > static_cast<std::uint16_t>(kMaximumFieldBytes) ||
            position + record_header_size > data.size() ||
            static_cast<std::size_t>(context_size) + static_cast<std::size_t>(reading_size) +
                    static_cast<std::size_t>(text_size) >
                data.size() - position - record_header_size) {
            counts_.clear();
            explicit_keys_.clear();
            return false;
        }
        position += record_header_size;
        std::wstring context;
        if (context_size != 0) {
            const auto* context_data = reinterpret_cast<const char*>(data.data() + position);
            context = FromUtf8(context_data, context_size);
            position += context_size;
            if (context.empty()) {
                counts_.clear();
                explicit_keys_.clear();
                return false;
            }
        }
        const auto* reading_data = reinterpret_cast<const char*>(data.data() + position);
        std::wstring reading = FromUtf8(reading_data, reading_size);
        position += reading_size;
        const auto* text_data = reinterpret_cast<const char*>(data.data() + position);
        std::wstring text = FromUtf8(text_data, text_size);
        position += text_size;
        if (reading.empty() || text.empty() || count == 0 || count > kMaximumCount) {
            counts_.clear();
            explicit_keys_.clear();
            return false;
        }
        LearningKey key{std::move(reading), std::move(text), std::move(context)};
        counts_[key] = count;
        if (version == kFormatVersion && (entry_flags & kExplicitSelectionFlag) != 0) {
            explicit_keys_.insert(std::move(key));
        }
    }
    return position == data.size();
}

bool CandidateLearning::Backup(const std::filesystem::path& destination) {
    if (destination.empty() || !IsEnabled() || !Lock()) return false;
    struct Guard { HANDLE h; ~Guard() { ReleaseMutex(h); } } guard{mutex_};
    CandidateLearning snapshot(storage_path_, L"");
    if (!snapshot.LoadLocked()) return false;
    snapshot.storage_path_ = destination;
    return snapshot.SaveLocked();
}

bool CandidateLearning::Restore(const std::filesystem::path& source) {
    std::error_code error;
    if (!std::filesystem::is_regular_file(source, error) || error || !IsEnabled() || !Lock()) return false;
    struct Guard { HANDLE h; ~Guard() { ReleaseMutex(h); } } guard{mutex_};
    CandidateLearning incoming(source, L"");
    if (!incoming.LoadLocked()) return false;
    incoming.storage_path_ = storage_path_;
    if (!incoming.SaveLocked()) return false;
    counts_.swap(incoming.counts_);
    explicit_keys_.swap(incoming.explicit_keys_);
    return true;
}

bool CandidateLearning::ClearLearning() {
    if (!IsEnabled() || !Lock()) return false;
    struct Guard { HANDLE h; ~Guard() { ReleaseMutex(h); } } guard{mutex_};
    CandidateLearning empty(storage_path_, L"");
    if (!empty.SaveLocked()) return false;
    counts_.clear();
    explicit_keys_.clear();
    return true;
}

bool CandidateLearning::SaveLocked() {
    std::vector<std::pair<LearningKey, std::uint32_t>> entries;
    entries.reserve(counts_.size());
    for (const auto& entry : counts_) {
        entries.push_back(entry);
    }
    std::ranges::sort(entries, [](const auto& left, const auto& right) {
        if (left.first.reading != right.first.reading) {
            return left.first.reading < right.first.reading;
        }
        if (left.first.text != right.first.text) {
            return left.first.text < right.first.text;
        }
        return left.first.context < right.first.context;
    });

    std::vector<std::byte> output;
    output.resize(kMagic.size());
    std::memcpy(output.data(), kMagic.data(), kMagic.size());
    AppendValue(output, kFormatVersion);
    AppendValue(output, static_cast<std::uint32_t>(entries.size()));
    for (const auto& [key, count] : entries) {
        const std::string reading = ToUtf8(key.reading);
        const std::string text = ToUtf8(key.text);
        const std::string context = ToUtf8(key.context);
        if (reading.empty() || text.empty() || reading.size() > kMaximumFieldBytes ||
            text.size() > kMaximumFieldBytes || context.size() > kMaximumFieldBytes ||
            context.size() > (std::numeric_limits<std::uint16_t>::max)() ||
            reading.size() > (std::numeric_limits<std::uint16_t>::max)() ||
            text.size() > (std::numeric_limits<std::uint16_t>::max)()) {
            return false;
        }
        AppendValue(output, static_cast<std::uint16_t>(context.size()));
        AppendValue(output, static_cast<std::uint16_t>(reading.size()));
        AppendValue(output, static_cast<std::uint16_t>(text.size()));
        AppendValue(output, count);
        AppendValue(
            output,
            static_cast<std::uint8_t>(explicit_keys_.contains(key) ? kExplicitSelectionFlag : 0));
        const std::size_t old_size = output.size();
        output.resize(old_size + context.size() + reading.size() + text.size());
        std::memcpy(output.data() + old_size, context.data(), context.size());
        std::memcpy(output.data() + old_size + context.size(), reading.data(), reading.size());
        std::memcpy(
            output.data() + old_size + context.size() + reading.size(),
            text.data(),
            text.size());
    }
    if (output.size() > kMaximumFileSize) {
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
        file.write(
            reinterpret_cast<const char*>(output.data()),
            static_cast<std::streamsize>(output.size()));
        file.flush();
        if (!file) {
            file.close();
            std::filesystem::remove(temporary, error);
            return false;
        }
    }
    if (!MoveFileExW(
            temporary.c_str(),
            storage_path_.c_str(),
            MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        std::filesystem::remove(temporary, error);
        return false;
    }
    return true;
}

void CandidateLearning::TrimLocked() {
    std::vector<std::pair<LearningKey, std::uint32_t>> ranked;
    ranked.reserve(counts_.size());
    for (const auto& entry : counts_) {
        ranked.push_back(entry);
    }
    std::ranges::sort(ranked, [](const auto& left, const auto& right) {
        if (left.second != right.second) {
            return left.second > right.second;
        }
        if (left.first.reading != right.first.reading) {
            return left.first.reading < right.first.reading;
        }
        if (left.first.text != right.first.text) {
            return left.first.text < right.first.text;
        }
        return left.first.context < right.first.context;
    });
    counts_.clear();
    const std::size_t keep = (std::min)(ranked.size(), static_cast<std::size_t>(kMaximumEntries));
    for (std::size_t index = 0; index < keep; ++index) {
        counts_.insert(std::move(ranked[index]));
    }
    std::erase_if(explicit_keys_, [this](const LearningKey& key) {
        return !counts_.contains(key);
    });
}

std::uint32_t CandidateLearning::CountLocked(
    std::wstring_view reading, std::wstring_view text, std::wstring_view context) const {
    const auto found = counts_.find(
        {std::wstring(reading), std::wstring(text), std::wstring(context)});
    return found == counts_.end() ? 0 : found->second;
}

std::uint32_t CandidateLearning::ExplicitCountLocked(
    std::wstring_view reading, std::wstring_view text, std::wstring_view context) const {
    const LearningKey key{
        std::wstring(reading), std::wstring(text), std::wstring(context)};
    return explicit_keys_.contains(key) ? CountLocked(reading, text, context) : 0;
}

}  // namespace commonime
