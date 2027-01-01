#include "UserSettings.h"
#include <Windows.h>
#include <array>
#include <cstdint>
#include <fstream>

namespace commonime {
std::filesystem::path UserSettings::DefaultPath() {
    const DWORD size = GetEnvironmentVariableW(L"LOCALAPPDATA", nullptr, 0);
    if (!size) return {};
    std::wstring folder(size, L'\0');
    const DWORD copied = GetEnvironmentVariableW(L"LOCALAPPDATA", folder.data(), size);
    if (!copied || copied >= size) return {};
    folder.resize(copied);
    return std::filesystem::path(folder) / L"CommonIME" / L"settings.bin";
}
UserSettings UserSettings::Load(const std::filesystem::path& path) {
    std::array<std::uint32_t, 12> data{};
    std::ifstream file(path, std::ios::binary);
    if (!file) return {};
    file.read(reinterpret_cast<char*>(data.data()), sizeof(std::uint32_t) * 8);
    if (file.gcount() != static_cast<std::streamsize>(sizeof(std::uint32_t) * 8)) return {};
    const bool valid_common =
        data[1] <= 1 && data[2] <= 1 && data[3] <= 1 && data[7] <= 1 &&
        (data[4] == 0 || data[4] == 2 || data[4] == 3) &&
        (data[5] == 13 || data[5] == 15 || data[5] == 19) && data[6] <= 3;
    if (!valid_common) return {};
    if (data[0] == 1) {
        if (file.peek() != EOF) return {};
        return {data[1] != 0, data[2] != 0, data[3] != 0,
                static_cast<int>(data[4]), static_cast<int>(data[5]),
                static_cast<int>(data[6]), data[7] != 0, false, 400, false, 0};
    }
    if (data[0] == 2) {
        file.read(reinterpret_cast<char*>(&data[8]), sizeof(std::uint32_t));
        if (file.gcount() != static_cast<std::streamsize>(sizeof(std::uint32_t)) ||
            file.peek() != EOF || data[8] > 1) return {};
        return {data[1] != 0, data[2] != 0, data[3] != 0,
                static_cast<int>(data[4]), static_cast<int>(data[5]),
                static_cast<int>(data[6]), data[7] != 0, data[8] != 0, 400, false, 0};
    }
    if (data[0] == 3) {
        file.read(reinterpret_cast<char*>(&data[8]), sizeof(std::uint32_t) * 3);
        const bool valid_hint = data[9] == 0 || data[9] == 400 || data[9] == 600 ||
                                data[9] == 800 || data[9] == 1000;
        if (file.gcount() != static_cast<std::streamsize>(sizeof(std::uint32_t) * 3) ||
            file.peek() != EOF || data[8] > 1 || !valid_hint || data[10] > 1) return {};
        return {data[1] != 0, data[2] != 0, data[3] != 0,
                static_cast<int>(data[4]), static_cast<int>(data[5]),
                static_cast<int>(data[6]), data[7] != 0, data[8] != 0,
                static_cast<int>(data[9]), data[10] != 0, 0};
    }
    if (data[0] == 4) {
        file.read(reinterpret_cast<char*>(&data[8]), sizeof(std::uint32_t) * 4);
        const bool valid_hint = data[9] == 0 || data[9] == 400 || data[9] == 600 ||
                                data[9] == 800 || data[9] == 1000;
        if (file.gcount() != static_cast<std::streamsize>(sizeof(std::uint32_t) * 4) ||
            file.peek() != EOF || data[8] > 1 || !valid_hint || data[10] > 1 ||
            data[11] > 2) return {};
        return {data[1] != 0, data[2] != 0, data[3] != 0,
                static_cast<int>(data[4]), static_cast<int>(data[5]),
                static_cast<int>(data[6]), data[7] != 0, data[8] != 0,
                static_cast<int>(data[9]), data[10] != 0, static_cast<int>(data[11])};
    }
    return {};
}
bool UserSettings::Save(const std::filesystem::path& path) const {
    const bool valid_hint = live_hint_delay_ms == 0 || live_hint_delay_ms == 400 ||
                            live_hint_delay_ms == 600 || live_hint_delay_ms == 800 ||
                            live_hint_delay_ms == 1000;
    if (path.empty() || (katakana_rank != 0 && katakana_rank != 2 && katakana_rank != 3) ||
        (font_size != 13 && font_size != 15 && font_size != 19) || punctuation < 0 ||
        punctuation > 3 || !valid_hint || ui_language < 0 || ui_language > 2) return false;
    const std::array<std::uint32_t, 12> data{4, incremental, prediction, correction,
        static_cast<std::uint32_t>(katakana_rank), static_cast<std::uint32_t>(font_size),
        static_cast<std::uint32_t>(punctuation), learn, live_conversion,
        static_cast<std::uint32_t>(live_hint_delay_ms), next_word_prediction,
        static_cast<std::uint32_t>(ui_language)};
    std::error_code error;
    std::filesystem::create_directories(path.parent_path(), error);
    if (error) return false;
    const std::filesystem::path temporary = path.wstring() + L".tmp." + std::to_wstring(GetCurrentProcessId());
    {
        std::ofstream file(temporary, std::ios::binary | std::ios::trunc);
        file.write(reinterpret_cast<const char*>(data.data()), sizeof(data));
        file.flush();
        if (!file) { file.close(); std::filesystem::remove(temporary, error); return false; }
    }
    if (MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return true;
    std::filesystem::remove(temporary, error);
    return false;
}
std::wstring UserSettings::Punctuate(std::wstring text) const {
    for (auto& ch : text) {
        if (ch == L'、' && (punctuation == 1 || punctuation == 2)) ch = L'，';
        if (ch == L'。' && punctuation >= 2) ch = L'．';
    }
    return text;
}
bool UserSettings::IsSystemJapanese() noexcept {
    return PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_JAPANESE;
}
bool UserSettings::UseEnglishUi() const noexcept {
    if (ui_language == 1) return false;
    if (ui_language == 2) return true;
    return !IsSystemJapanese();
}
}
