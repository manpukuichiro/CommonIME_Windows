#pragma once

#include <Windows.h>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "KanaKanjiConverter.h"

namespace commonime {

struct UserDictionaryEntry final {
    std::wstring reading;
    std::wstring surface;
    std::wstring pos;

    bool operator==(const UserDictionaryEntry&) const = default;
};

class UserDictionary final {
public:
    UserDictionary();
    UserDictionary(std::filesystem::path storage_path, std::wstring mutex_name);
    ~UserDictionary();

    UserDictionary(const UserDictionary&) = delete;
    UserDictionary& operator=(const UserDictionary&) = delete;

    [[nodiscard]] static std::filesystem::path DefaultStoragePath();

    // Returns true if entries changed on reload.
    bool Refresh();
    [[nodiscard]] std::vector<UserDictionaryEntry> Entries() const;
    bool AddEntry(UserDictionaryEntry entry);
    bool RemoveEntry(std::wstring_view reading, std::wstring_view surface);
    bool ImportTsv(const std::filesystem::path& source, std::size_t* added_count = nullptr);
    bool ExportTsv(const std::filesystem::path& destination) const;

    [[nodiscard]] std::vector<UserDictionaryEntry> LookupExact(std::wstring_view reading) const;
    [[nodiscard]] std::vector<ConversionCandidate> PredictPrefix(
        std::wstring_view prefix, std::size_t maximum_candidates = 4) const;
    void InjectExactCandidates(
        std::wstring_view reading, std::vector<ConversionCandidate>& candidates) const;

private:
    bool Lock(DWORD timeout = 5000) const;
    void Unlock() const;
    bool LoadLocked();
    bool SaveLocked() const;
    void RebuildIndex();
    [[nodiscard]] static bool IsValidField(std::wstring_view value) noexcept;

    std::filesystem::path storage_path_;
    HANDLE mutex_ = nullptr;
    std::uint64_t last_write_stamp_ = 0;
    std::uint64_t last_file_size_ = 0;
    bool loaded_once_ = false;
    std::vector<UserDictionaryEntry> entries_;
    std::unordered_map<std::wstring, std::vector<std::size_t>> by_reading_;
};

}  // namespace commonime
