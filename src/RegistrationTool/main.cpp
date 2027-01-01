#include <Windows.h>
#include <msctf.h>

#include <array>
#include <cwchar>
#include <iomanip>
#include <iostream>
#include <string>
#include <string_view>

#include "../ImeTsf/Guids.h"

namespace {

inline constexpr CLSID kSupersededTextServiceClsid =
    {0x3263C779, 0xD3A8, 0x4B51, {0xB5, 0x62, 0xA1, 0x8D, 0x0A, 0x2A, 0xC9, 0xA9}};

inline constexpr GUID kSupersededLanguageProfileGuid =
    {0xA89F182C, 0xDA3E, 0x4757, {0x9C, 0xE8, 0x61, 0x73, 0xBA, 0x0C, 0x58, 0x0A}};

inline constexpr wchar_t kSupersededTipRegistryPath[] =
    L"SOFTWARE\\Microsoft\\CTF\\TIP\\{3263C779-D3A8-4B51-B562-A18D0A2AC9A9}";

inline constexpr wchar_t kSupersededClsidRegistryPath[] =
    L"CLSID\\{3263C779-D3A8-4B51-B562-A18D0A2AC9A9}";

const std::array<GUID, 8> kSupersededCategories = {
    GUID_TFCAT_TIP_KEYBOARD,
    GUID_TFCAT_TIPCAP_SECUREMODE,
    GUID_TFCAT_TIPCAP_COMLESS,
    GUID_TFCAT_TIPCAP_INPUTMODECOMPARTMENT,
    GUID_TFCAT_TIPCAP_IMMERSIVESUPPORT,
    GUID_TFCAT_TIPCAP_SYSTRAYSUPPORT,
    GUID_TFCAT_TIPCAP_UIELEMENTENABLED,
    GUID_TFCAT_DISPLAYATTRIBUTEPROVIDER,
};

HHOOK g_keyboard_hook = nullptr;

std::wstring WindowsError(DWORD error) {
    wchar_t* message = nullptr;
    const DWORD length = FormatMessageW(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr,
        error,
        0,
        reinterpret_cast<wchar_t*>(&message),
        0,
        nullptr);
    std::wstring result = length != 0 && message != nullptr ? std::wstring(message, length) : L"unknown error";
    if (message != nullptr) {
        LocalFree(message);
    }
    return result;
}

std::wstring GuidString(REFGUID guid) {
    wchar_t buffer[40]{};
    return StringFromGUID2(guid, buffer, static_cast<int>(std::size(buffer))) != 0
               ? std::wstring(buffer)
               : L"{invalid-guid}";
}

bool RegistryTreeMissing(HKEY root, const wchar_t* path) {
    HKEY key = nullptr;
    const LONG result = RegOpenKeyExW(root, path, 0, KEY_READ, &key);
    if (key != nullptr) {
        RegCloseKey(key);
    }
    return result == ERROR_FILE_NOT_FOUND || result == ERROR_PATH_NOT_FOUND;
}

bool DeleteRegistryTree(HKEY root, const wchar_t* path, LONG* result) {
    *result = RegDeleteTreeW(root, path);
    return *result == ERROR_SUCCESS || *result == ERROR_FILE_NOT_FOUND ||
           *result == ERROR_PATH_NOT_FOUND;
}

int RemoveSupersededRegistration() {
    const HRESULT initialize_result = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (FAILED(initialize_result)) {
        std::wcerr << L"CoInitializeEx HRESULT=0x" << std::uppercase << std::hex
                   << static_cast<unsigned long>(initialize_result) << L"\n";
        return 5;
    }

    HRESULT disable_result = E_FAIL;
    HRESULT legacy_unregister_result = E_FAIL;
    ITfInputProcessorProfiles* profiles = nullptr;
    HRESULT create_profiles_result = CoCreateInstance(
        CLSID_TF_InputProcessorProfiles,
        nullptr,
        CLSCTX_INPROC_SERVER,
        IID_PPV_ARGS(&profiles));
    if (SUCCEEDED(create_profiles_result)) {
        disable_result = profiles->EnableLanguageProfile(
            kSupersededTextServiceClsid,
            commonime::tsf::kJapaneseLanguageId,
            kSupersededLanguageProfileGuid,
            FALSE);
        legacy_unregister_result = profiles->Unregister(kSupersededTextServiceClsid);
        profiles->Release();
    }

    HRESULT unregister_profile_result = E_FAIL;
    ITfInputProcessorProfileMgr* profile_manager = nullptr;
    const HRESULT create_profile_manager_result = CoCreateInstance(
        CLSID_TF_InputProcessorProfiles,
        nullptr,
        CLSCTX_INPROC_SERVER,
        IID_PPV_ARGS(&profile_manager));
    if (SUCCEEDED(create_profile_manager_result)) {
        unregister_profile_result = profile_manager->UnregisterProfile(
            kSupersededTextServiceClsid,
            commonime::tsf::kJapaneseLanguageId,
            kSupersededLanguageProfileGuid,
            TF_URP_ALLPROFILES);
        profile_manager->Release();
    }

    unsigned int category_failures = 0;
    HRESULT create_category_manager_result = E_FAIL;
    ITfCategoryMgr* category_manager = nullptr;
    create_category_manager_result = CoCreateInstance(
        CLSID_TF_CategoryMgr,
        nullptr,
        CLSCTX_INPROC_SERVER,
        IID_PPV_ARGS(&category_manager));
    if (SUCCEEDED(create_category_manager_result)) {
        for (const GUID& category : kSupersededCategories) {
            if (FAILED(category_manager->UnregisterCategory(
                    kSupersededTextServiceClsid,
                    category,
                    kSupersededTextServiceClsid))) {
                ++category_failures;
            }
        }
        category_manager->Release();
    }
    CoUninitialize();

    LONG machine_tip_delete = ERROR_SUCCESS;
    LONG user_tip_delete = ERROR_SUCCESS;
    LONG clsid_delete = ERROR_SUCCESS;
    const bool machine_tip_deleted =
        DeleteRegistryTree(HKEY_LOCAL_MACHINE, kSupersededTipRegistryPath, &machine_tip_delete);
    const bool user_tip_deleted =
        DeleteRegistryTree(HKEY_CURRENT_USER, kSupersededTipRegistryPath, &user_tip_delete);
    const bool clsid_deleted =
        DeleteRegistryTree(HKEY_CLASSES_ROOT, kSupersededClsidRegistryPath, &clsid_delete);

    const bool machine_tip_missing =
        RegistryTreeMissing(HKEY_LOCAL_MACHINE, kSupersededTipRegistryPath);
    const bool user_tip_missing = RegistryTreeMissing(HKEY_CURRENT_USER, kSupersededTipRegistryPath);
    const bool clsid_missing = RegistryTreeMissing(HKEY_CLASSES_ROOT, kSupersededClsidRegistryPath);

    std::wcout << L"RemoveSupersededRegistration"
               << L" createProfiles=0x" << std::uppercase << std::hex
               << static_cast<unsigned long>(create_profiles_result)
               << L" disable=0x" << static_cast<unsigned long>(disable_result)
               << L" legacyUnregister=0x" << static_cast<unsigned long>(legacy_unregister_result)
               << L" createProfileMgr=0x"
               << static_cast<unsigned long>(create_profile_manager_result)
               << L" unregisterProfile=0x"
               << static_cast<unsigned long>(unregister_profile_result)
               << L" createCategoryMgr=0x"
               << static_cast<unsigned long>(create_category_manager_result)
               << L" categoryFailures=" << std::dec << category_failures
               << L" machineDelete=" << machine_tip_delete
               << L" userDelete=" << user_tip_delete
               << L" clsidDelete=" << clsid_delete
               << L" machineMissing=" << machine_tip_missing
               << L" userMissing=" << user_tip_missing
               << L" clsidMissing=" << clsid_missing << L"\n";

    return machine_tip_deleted && user_tip_deleted && clsid_deleted && machine_tip_missing &&
                   user_tip_missing && clsid_missing
               ? 0
               : 1;
}

void PrintActiveKeyboardProfile() {
    HWND foreground_window = GetForegroundWindow();
    DWORD process_id = 0;
    const DWORD thread_id = GetWindowThreadProcessId(foreground_window, &process_id);

    ITfInputProcessorProfileMgr* profile_manager = nullptr;
    const HRESULT create_result = CoCreateInstance(
        CLSID_TF_InputProcessorProfiles,
        nullptr,
        CLSCTX_INPROC_SERVER,
        IID_PPV_ARGS(&profile_manager));
    TF_INPUTPROCESSORPROFILE profile{};
    HRESULT profile_result = E_FAIL;
    if (SUCCEEDED(create_result)) {
        profile_result = profile_manager->GetActiveProfile(GUID_TFCAT_TIP_KEYBOARD, &profile);
        profile_manager->Release();
    }

    std::wcout << L" foregroundPid=" << std::dec << process_id
               << L" foregroundTid=" << thread_id
               << L" profileHr=0x" << std::uppercase << std::hex
               << static_cast<unsigned long>(profile_result);
    if (SUCCEEDED(profile_result)) {
        std::wcout << L" profileType=" << std::dec << profile.dwProfileType
                   << L" lang=0x" << std::uppercase << std::hex << profile.langid
                   << L" clsid=" << GuidString(profile.clsid)
                   << L" profile=" << GuidString(profile.guidProfile)
                   << L" flags=0x" << profile.dwFlags;
    }
}

LRESULT CALLBACK KeyboardHookProcedure(int code, WPARAM message, LPARAM data) {
    if (code == HC_ACTION &&
        (message == WM_KEYDOWN || message == WM_KEYUP || message == WM_SYSKEYDOWN ||
         message == WM_SYSKEYUP)) {
        const auto* key = reinterpret_cast<const KBDLLHOOKSTRUCT*>(data);
        std::wcout << L"key event="
                   << ((message == WM_KEYDOWN || message == WM_SYSKEYDOWN) ? L"down" : L"up")
                   << L" vk=0x" << std::uppercase << std::hex << std::setw(2)
                   << std::setfill(L'0') << key->vkCode
                   << L" scan=0x" << std::setw(2) << key->scanCode
                   << L" flags=0x" << std::setw(2) << key->flags
                   << L" time=" << std::dec << key->time;
        PrintActiveKeyboardProfile();
        std::wcout << L"\n" << std::flush;
        if (message == WM_KEYDOWN && key->vkCode == VK_ESCAPE) {
            PostQuitMessage(0);
        }
    }
    return CallNextHookEx(g_keyboard_hook, code, message, data);
}

int CaptureKeys(unsigned int seconds) {
    const HRESULT initialize_result = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (FAILED(initialize_result)) {
        std::wcerr << L"CoInitializeEx HRESULT=0x" << std::uppercase << std::hex
                   << static_cast<unsigned long>(initialize_result) << L"\n";
        return 5;
    }

    g_keyboard_hook = SetWindowsHookExW(
        WH_KEYBOARD_LL, KeyboardHookProcedure, GetModuleHandleW(nullptr), 0);
    if (g_keyboard_hook == nullptr) {
        const DWORD error = GetLastError();
        CoUninitialize();
        std::wcerr << L"SetWindowsHookEx failed. Win32=" << error << L" "
                   << WindowsError(error) << L"\n";
        return 6;
    }

    const UINT_PTR timer = SetTimer(nullptr, 0, seconds * 1000U, nullptr);
    if (timer == 0) {
        const DWORD error = GetLastError();
        UnhookWindowsHookEx(g_keyboard_hook);
        g_keyboard_hook = nullptr;
        CoUninitialize();
        std::wcerr << L"SetTimer failed. Win32=" << error << L" " << WindowsError(error) << L"\n";
        return 7;
    }

    std::wcout << L"Capturing virtual-key and scan codes for " << seconds
               << L" seconds. Press only the IME keys being diagnosed; Escape stops capture.\n"
               << std::flush;
    int exit_code = 0;
    MSG message{};
    for (;;) {
        const BOOL get_message_result = GetMessageW(&message, nullptr, 0, 0);
        if (get_message_result == -1) {
            exit_code = 8;
            break;
        }
        if (get_message_result == 0 || message.message == WM_TIMER) {
            break;
        }
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }

    KillTimer(nullptr, timer);
    UnhookWindowsHookEx(g_keyboard_hook);
    g_keyboard_hook = nullptr;
    CoUninitialize();
    std::wcout << L"Capture complete.\n";
    return exit_code;
}

int SetLanguageProfileEnabled(REFCLSID text_service_clsid, REFGUID profile_guid, bool enabled) {
    const HRESULT initialize_result = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (FAILED(initialize_result)) {
        std::wcerr << L"CoInitializeEx HRESULT=0x" << std::uppercase << std::hex
                   << static_cast<unsigned long>(initialize_result) << L"\n";
        return 5;
    }

    ITfInputProcessorProfiles* profiles = nullptr;
    HRESULT result = CoCreateInstance(
        CLSID_TF_InputProcessorProfiles,
        nullptr,
        CLSCTX_INPROC_SERVER,
        IID_PPV_ARGS(&profiles));
    if (SUCCEEDED(result)) {
        result = profiles->EnableLanguageProfile(
            text_service_clsid,
            commonime::tsf::kJapaneseLanguageId,
            profile_guid,
            enabled ? TRUE : FALSE);
    }

    BOOL actual_enabled = FALSE;
    HRESULT verify_result = E_FAIL;
    if (profiles != nullptr) {
        verify_result = profiles->IsEnabledLanguageProfile(
            text_service_clsid,
            commonime::tsf::kJapaneseLanguageId,
            profile_guid,
            &actual_enabled);
        profiles->Release();
    }

    HRESULT activate_result = S_OK;
    if (enabled && SUCCEEDED(result) && SUCCEEDED(verify_result) && actual_enabled != FALSE) {
        ITfInputProcessorProfileMgr* profile_manager = nullptr;
        activate_result = CoCreateInstance(
            CLSID_TF_InputProcessorProfiles,
            nullptr,
            CLSCTX_INPROC_SERVER,
            IID_PPV_ARGS(&profile_manager));
        if (SUCCEEDED(activate_result)) {
            activate_result = profile_manager->ActivateProfile(
                TF_PROFILETYPE_INPUTPROCESSOR,
                commonime::tsf::kJapaneseLanguageId,
                text_service_clsid,
                profile_guid,
                nullptr,
                TF_IPPMF_FORSESSION | TF_IPPMF_ENABLEPROFILE |
                    TF_IPPMF_DONTCARECURRENTINPUTLANGUAGE);
            profile_manager->Release();
        }
    }
    CoUninitialize();

    std::wcout << L"EnableLanguageProfile HRESULT=0x" << std::uppercase << std::hex
               << static_cast<unsigned long>(result)
               << L" IsEnabledLanguageProfile HRESULT=0x"
               << static_cast<unsigned long>(verify_result)
               << L" enabled=" << std::dec << (actual_enabled != FALSE)
               << L" ActivateProfile HRESULT=0x" << std::uppercase << std::hex
               << static_cast<unsigned long>(activate_result) << L"\n";
    return SUCCEEDED(result) && SUCCEEDED(verify_result) &&
                   (actual_enabled != FALSE) == enabled && SUCCEEDED(activate_result)
               ? 0
               : 1;
}

int VerifyLanguageProfileEnabled(
    REFCLSID text_service_clsid, REFGUID profile_guid, bool expected_enabled) {
    const HRESULT initialize_result = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (FAILED(initialize_result)) {
        std::wcerr << L"CoInitializeEx HRESULT=0x" << std::uppercase << std::hex
                   << static_cast<unsigned long>(initialize_result) << L"\n";
        return 5;
    }

    ITfInputProcessorProfiles* profiles = nullptr;
    const HRESULT create_result = CoCreateInstance(
        CLSID_TF_InputProcessorProfiles,
        nullptr,
        CLSCTX_INPROC_SERVER,
        IID_PPV_ARGS(&profiles));
    BOOL actual_enabled = FALSE;
    HRESULT verify_result = E_FAIL;
    if (SUCCEEDED(create_result)) {
        verify_result = profiles->IsEnabledLanguageProfile(
            text_service_clsid,
            commonime::tsf::kJapaneseLanguageId,
            profile_guid,
            &actual_enabled);
    }
    if (profiles != nullptr) {
        profiles->Release();
    }
    CoUninitialize();

    std::wcout << L"CoCreateInputProcessorProfiles HRESULT=0x" << std::uppercase << std::hex
               << static_cast<unsigned long>(create_result)
               << L" IsEnabledLanguageProfile HRESULT=0x"
               << static_cast<unsigned long>(verify_result)
               << L" enabled=" << std::dec << (actual_enabled != FALSE) << L"\n";
    return SUCCEEDED(create_result) && SUCCEEDED(verify_result) &&
                   (actual_enabled != FALSE) == expected_enabled
               ? 0
               : 1;
}

}  // namespace

int wmain(int argument_count, wchar_t** arguments) {
    if (argument_count == 2 &&
        std::wstring_view(arguments[1]) == L"remove-superseded-registration") {
        return RemoveSupersededRegistration();
    }
    if ((argument_count == 2 || argument_count == 3) &&
        std::wstring_view(arguments[1]) == L"capture-keys") {
        unsigned long seconds = 15;
        if (argument_count == 3) {
            wchar_t* end = nullptr;
            seconds = std::wcstoul(arguments[2], &end, 10);
            if (end == arguments[2] || *end != L'\0' || seconds < 3 || seconds > 60) {
                std::wcerr << L"capture-keys duration must be between 3 and 60 seconds.\n";
                return 2;
            }
        }
        return CaptureKeys(static_cast<unsigned int>(seconds));
    }
    if (argument_count == 2 && std::wstring_view(arguments[1]) == L"enable-profile") {
        return SetLanguageProfileEnabled(
            commonime::tsf::kTextServiceClsid, commonime::tsf::kLanguageProfileGuid, true);
    }
    if (argument_count == 2 && std::wstring_view(arguments[1]) == L"disable-profile") {
        return SetLanguageProfileEnabled(
            commonime::tsf::kTextServiceClsid, commonime::tsf::kLanguageProfileGuid, false);
    }
    if (argument_count == 2 && std::wstring_view(arguments[1]) == L"verify-profile") {
        return VerifyLanguageProfileEnabled(
            commonime::tsf::kTextServiceClsid, commonime::tsf::kLanguageProfileGuid, true);
    }
    if (argument_count == 2 &&
        std::wstring_view(arguments[1]) == L"disable-superseded-profile") {
        return SetLanguageProfileEnabled(
            kSupersededTextServiceClsid, kSupersededLanguageProfileGuid, false);
    }
    if (argument_count == 2 &&
        std::wstring_view(arguments[1]) == L"verify-superseded-profile-disabled") {
        return VerifyLanguageProfileEnabled(
            kSupersededTextServiceClsid, kSupersededLanguageProfileGuid, false);
    }
    if (argument_count < 2 || argument_count > 3) {
        std::wcerr << L"Usage: RegistrationTool.exe <dll-path> [unregister]\n"
                   << L"       RegistrationTool.exe <enable-profile|disable-profile|verify-profile>\n"
                   << L"       RegistrationTool.exe <disable-superseded-profile|"
                      L"verify-superseded-profile-disabled|remove-superseded-registration>\n"
                   << L"       RegistrationTool.exe capture-keys [seconds]\n";
        return 2;
    }

    const bool unregister = argument_count == 3 && std::wstring_view(arguments[2]) == L"unregister";
    HMODULE module = LoadLibraryW(arguments[1]);
    if (module == nullptr) {
        const DWORD error = GetLastError();
        std::wcerr << L"LoadLibrary failed. Win32=" << error << L" " << WindowsError(error) << L"\n";
        return 3;
    }

    const char* export_name = unregister ? "DllUnregisterServer" : "DllRegisterServer";
    const FARPROC address = GetProcAddress(module, export_name);
    if (address == nullptr) {
        const DWORD error = GetLastError();
        std::wcerr << L"GetProcAddress failed. Win32=" << error << L" " << WindowsError(error) << L"\n";
        FreeLibrary(module);
        return 4;
    }

    using RegistrationFunction = HRESULT(STDAPICALLTYPE*)();
    const auto function = reinterpret_cast<RegistrationFunction>(address);
    const HRESULT result = function();
    std::wcout << (unregister ? L"DllUnregisterServer" : L"DllRegisterServer")
               << L" HRESULT=0x" << std::uppercase << std::hex
               << static_cast<unsigned long>(result) << L"\n";
    FreeLibrary(module);
    return SUCCEEDED(result) ? 0 : 1;
}
