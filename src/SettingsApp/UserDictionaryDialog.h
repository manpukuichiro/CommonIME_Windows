#pragma once

#include <Windows.h>

namespace commonime::settings {

// Shows a modal window to add, remove, import, and export UserDictionary entries.
// Returns true if the dictionary was modified.
bool ShowUserDictionaryDialog(
    HWND owner, HINSTANCE instance, UINT dpi, bool dark_mode, bool english_ui = false);

}  // namespace commonime::settings
