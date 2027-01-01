#pragma once

#include <string>
#include <string_view>
#include <cstdint>
#include <unordered_map>
#include "UserSettings.h"

namespace commonime {

class RomajiComposer final {
public:
    void Push(wchar_t character);
    bool Pop();
    void Clear();
    void SetSettings(const UserSettings& settings) { settings_ = settings; }

    [[nodiscard]] bool Empty() const noexcept;
    [[nodiscard]] std::wstring RawInput() const;
    // Retains committed-n boundaries after Backspace; not a display string.
    [[nodiscard]] std::wstring CorrectionInput() const;
    [[nodiscard]] bool CanCorrectRomaji(bool finalize = false) const;
    [[nodiscard]] static std::unordered_map<std::wstring, std::int64_t> CorrectionReadings(
        std::wstring_view input, bool finalize = false);
    [[nodiscard]] std::wstring CurrentText() const;
    [[nodiscard]] std::wstring FinalizedHiragana() const;

    [[nodiscard]] static std::wstring ToKatakana(std::wstring_view hiragana);
    [[nodiscard]] static std::wstring ToHalfwidthKatakana(std::wstring_view hiragana);
    [[nodiscard]] static std::wstring ToFullwidthLatin(std::wstring_view latin);

private:
    [[nodiscard]] std::wstring Render(bool finalize) const;

    std::wstring raw_input_;
    UserSettings settings_;
};

}  // namespace commonime
