#pragma once
#include <filesystem>
#include <string>

namespace commonime {
struct UserSettings final {
    bool incremental = true;
    bool prediction = true;
    bool correction = true;
    int katakana_rank = 3; // 0: no promotion
    int font_size = 15;   // logical pixels at 96 DPI
    int punctuation = 0; // 、。 / ，。 / ，． / 、．
    bool learn = true;
    bool live_conversion = false;
    int live_hint_delay_ms = 800; // 0: off, 400 / 600 / 800 / 1000
    bool next_word_prediction = true;
    int ui_language = 0; // 0: auto (OS UI language), 1: Japanese, 2: English
    bool operator==(const UserSettings&) const = default;
    [[nodiscard]] static std::filesystem::path DefaultPath();
    [[nodiscard]] static UserSettings Load(const std::filesystem::path& path = DefaultPath());
    [[nodiscard]] bool Save(const std::filesystem::path& path = DefaultPath()) const;
    [[nodiscard]] std::wstring Punctuate(std::wstring text) const;
    [[nodiscard]] static bool IsSystemJapanese() noexcept;
    [[nodiscard]] bool UseEnglishUi() const noexcept;
};
}
