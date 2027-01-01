#pragma once

#include <Windows.h>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "KanaKanjiConverter.h"

namespace commonime {

struct LearnedCandidate final {
    std::wstring reading;
    std::wstring text;
    std::wstring context;
};

class CandidateLearning final {
public:
    CandidateLearning();
    CandidateLearning(std::filesystem::path storage_path, std::wstring mutex_name);
    ~CandidateLearning();

    CandidateLearning(const CandidateLearning&) = delete;
    CandidateLearning& operator=(const CandidateLearning&) = delete;

    [[nodiscard]] bool IsEnabled() const noexcept;
    // Refresh at input/session boundaries; cached ranking performs no disk I/O.
    bool Refresh();
    [[nodiscard]] std::uint32_t ExplicitCountCached(
        std::wstring_view reading,
        std::wstring_view text,
        std::wstring_view context = {}) const;
    void ReorderCached(
        std::wstring_view reading,
        std::vector<ConversionCandidate>& candidates,
        std::wstring_view context = {}) const;
    void Reorder(
        std::wstring_view reading,
        std::vector<ConversionCandidate>& candidates,
        std::wstring_view context = {});
    bool Learn(std::span<const LearnedCandidate> candidates);
    void SetLearningEnabled(bool enabled) noexcept { learning_enabled_ = enabled; }
    bool Backup(const std::filesystem::path& destination);
    bool Restore(const std::filesystem::path& source);
    bool ClearLearning();
    [[nodiscard]] std::uint32_t LearnedCount(
        std::wstring_view reading,
        std::wstring_view text,
        std::wstring_view context = {});

private:
    struct LearningKey final {
        std::wstring reading;
        std::wstring text;
        std::wstring context;

        bool operator==(const LearningKey&) const = default;
    };

    struct LearningKeyHash final {
        [[nodiscard]] std::size_t operator()(const LearningKey& key) const noexcept;
    };

    [[nodiscard]] static std::filesystem::path DefaultStoragePath();
    [[nodiscard]] bool Lock(DWORD timeout = 5000);
    void Unlock();
    bool LoadLocked();
    bool SaveLocked();
    // Returns the text of a learned candidate it had to add, if any.
    std::wstring ReorderLoaded(
        std::wstring_view reading,
        std::vector<ConversionCandidate>& candidates,
        std::wstring_view context) const;
    void TrimLocked();
    [[nodiscard]] std::uint32_t CountLocked(
        std::wstring_view reading,
        std::wstring_view text,
        std::wstring_view context) const;
    [[nodiscard]] std::uint32_t ExplicitCountLocked(
        std::wstring_view reading,
        std::wstring_view text,
        std::wstring_view context) const;

    std::filesystem::path storage_path_;
    HANDLE mutex_ = nullptr;
    bool learning_enabled_ = true;
    std::unordered_map<LearningKey, std::uint32_t, LearningKeyHash> counts_;
    std::unordered_set<LearningKey, LearningKeyHash> explicit_keys_;
};

}  // namespace commonime
