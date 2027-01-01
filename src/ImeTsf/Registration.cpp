#include "Registration.h"

#include <msctf.h>
#include <strsafe.h>

#include <array>
#include <string>

#include "Guids.h"
#include "Module.h"

namespace commonime::tsf {
namespace {

const std::array<GUID, 8> kSupportedCategories = {
    GUID_TFCAT_TIP_KEYBOARD,
    GUID_TFCAT_TIPCAP_SECUREMODE,
    GUID_TFCAT_TIPCAP_COMLESS,
    GUID_TFCAT_TIPCAP_INPUTMODECOMPARTMENT,
    GUID_TFCAT_TIPCAP_IMMERSIVESUPPORT,
    GUID_TFCAT_TIPCAP_SYSTRAYSUPPORT,
    GUID_TFCAT_TIPCAP_UIELEMENTENABLED,
    GUID_TFCAT_DISPLAYATTRIBUTEPROVIDER,
};

[[nodiscard]] std::wstring GuidString(REFGUID guid) {
    wchar_t buffer[40]{};
    if (StringFromGUID2(guid, buffer, static_cast<int>(std::size(buffer))) == 0) {
        return {};
    }
    return buffer;
}

[[nodiscard]] std::wstring ModulePath() {
    std::wstring path(MAX_PATH, L'\0');
    for (;;) {
        const DWORD copied = GetModuleFileNameW(
            g_module_instance, path.data(), static_cast<DWORD>(path.size()));
        if (copied == 0) {
            return {};
        }
        if (copied < path.size() - 1) {
            path.resize(copied);
            return path;
        }
        path.resize(path.size() * 2);
    }
}

HRESULT SetDefaultString(HKEY key, const wchar_t* value) {
    const DWORD bytes = static_cast<DWORD>((wcslen(value) + 1) * sizeof(wchar_t));
    return HRESULT_FROM_WIN32(RegSetValueExW(
        key, nullptr, 0, REG_SZ, reinterpret_cast<const BYTE*>(value), bytes));
}

[[nodiscard]] bool IsLanguageProfileRegistered() {
    const std::wstring clsid = GuidString(kTextServiceClsid);
    const std::wstring profile = GuidString(kLanguageProfileGuid);
    if (clsid.empty() || profile.empty()) {
        return false;
    }

    wchar_t language[16]{};
    if (FAILED(StringCchPrintfW(
            language, std::size(language), L"0x%08x", static_cast<unsigned int>(kJapaneseLanguageId)))) {
        return false;
    }
    const std::wstring path =
        L"SOFTWARE\\Microsoft\\CTF\\TIP\\" + clsid + L"\\LanguageProfile\\" + language + L"\\" + profile;
    HKEY key = nullptr;
    const LONG status = RegOpenKeyExW(
        HKEY_LOCAL_MACHINE, path.c_str(), 0, KEY_READ | KEY_WOW64_64KEY, &key);
    if (key != nullptr) {
        RegCloseKey(key);
    }
    return status == ERROR_SUCCESS;
}

HRESULT RegisterComServer() {
    const std::wstring clsid = GuidString(kTextServiceClsid);
    const std::wstring module_path = ModulePath();
    if (clsid.empty() || module_path.empty()) {
        return E_FAIL;
    }

    const std::wstring class_key_path = L"CLSID\\" + clsid;
    HKEY class_key = nullptr;
    LONG status = RegCreateKeyExW(
        HKEY_CLASSES_ROOT, class_key_path.c_str(), 0, nullptr, REG_OPTION_NON_VOLATILE,
        KEY_WRITE, nullptr, &class_key, nullptr);
    if (status != ERROR_SUCCESS) {
        return HRESULT_FROM_WIN32(status);
    }

    HRESULT result = SetDefaultString(class_key, kServiceDescription);
    HKEY server_key = nullptr;
    if (SUCCEEDED(result)) {
        status = RegCreateKeyExW(
            class_key, L"InprocServer32", 0, nullptr, REG_OPTION_NON_VOLATILE,
            KEY_WRITE, nullptr, &server_key, nullptr);
        result = HRESULT_FROM_WIN32(status);
    }
    if (SUCCEEDED(result)) {
        result = SetDefaultString(server_key, module_path.c_str());
    }
    if (SUCCEEDED(result)) {
        const wchar_t threading_model[] = L"Apartment";
        const DWORD bytes = sizeof(threading_model);
        status = RegSetValueExW(
            server_key, L"ThreadingModel", 0, REG_SZ,
            reinterpret_cast<const BYTE*>(threading_model), bytes);
        result = HRESULT_FROM_WIN32(status);
    }

    if (server_key != nullptr) {
        RegCloseKey(server_key);
    }
    RegCloseKey(class_key);
    return result;
}

void UnregisterComServer() {
    const std::wstring clsid = GuidString(kTextServiceClsid);
    if (!clsid.empty()) {
        const std::wstring class_key_path = L"CLSID\\" + clsid;
        RegDeleteTreeW(HKEY_CLASSES_ROOT, class_key_path.c_str());
    }
}

HRESULT RegisterProfile() {
    ITfInputProcessorProfileMgr* profile_manager = nullptr;
    HRESULT result = CoCreateInstance(
        CLSID_TF_InputProcessorProfiles, nullptr, CLSCTX_INPROC_SERVER,
        IID_PPV_ARGS(&profile_manager));
    if (FAILED(result)) {
        return result;
    }

    const std::wstring module_path = ModulePath();
    const ULONG description_length = static_cast<ULONG>(wcslen(kServiceDescription));
    result = profile_manager->RegisterProfile(
        kTextServiceClsid,
        kJapaneseLanguageId,
        kLanguageProfileGuid,
        kServiceDescription,
        description_length,
        module_path.c_str(),
        static_cast<ULONG>(module_path.size()),
        0,
        nullptr,
        0,
        TRUE,
        0);
    profile_manager->Release();
    // The language profile is shared by the Win32 and x64 registrations.
    // Some Windows builds report a failure when the second architecture
    // registers the already-present profile. The existing matching profile
    // is a successful state for this operation.
    if (FAILED(result) && IsLanguageProfileRegistered()) {
        return S_OK;
    }
    return result;
}

void UnregisterProfile() {
    ITfInputProcessorProfileMgr* profile_manager = nullptr;
    if (SUCCEEDED(CoCreateInstance(
            CLSID_TF_InputProcessorProfiles, nullptr, CLSCTX_INPROC_SERVER,
            IID_PPV_ARGS(&profile_manager)))) {
        profile_manager->UnregisterProfile(
            kTextServiceClsid, kJapaneseLanguageId, kLanguageProfileGuid, 0);
        profile_manager->Release();
    }
}

HRESULT RegisterCategories() {
    ITfCategoryMgr* category_manager = nullptr;
    HRESULT result = CoCreateInstance(
        CLSID_TF_CategoryMgr, nullptr, CLSCTX_INPROC_SERVER,
        IID_PPV_ARGS(&category_manager));
    if (FAILED(result)) {
        return result;
    }

    for (const GUID& category : kSupportedCategories) {
        // Categories are shared by both COM registry views and registration
        // is idempotent from CommonIME's point of view.
        category_manager->RegisterCategory(kTextServiceClsid, category, kTextServiceClsid);
    }
    category_manager->Release();
    return S_OK;
}

void UnregisterCategories() {
    ITfCategoryMgr* category_manager = nullptr;
    if (SUCCEEDED(CoCreateInstance(
            CLSID_TF_CategoryMgr, nullptr, CLSCTX_INPROC_SERVER,
            IID_PPV_ARGS(&category_manager)))) {
        for (const GUID& category : kSupportedCategories) {
            category_manager->UnregisterCategory(kTextServiceClsid, category, kTextServiceClsid);
        }
        category_manager->Release();
    }
}

class ComScope final {
public:
    ComScope() {
        const HRESULT result = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        initialized_ = SUCCEEDED(result);
        usable_ = initialized_ || result == RPC_E_CHANGED_MODE;
    }
    ~ComScope() {
        if (initialized_) {
            CoUninitialize();
        }
    }
    [[nodiscard]] bool Usable() const noexcept { return usable_; }

private:
    bool initialized_ = false;
    bool usable_ = false;
};

}  // namespace

HRESULT RegisterTextService() {
    ComScope com;
    if (!com.Usable()) {
        return CO_E_NOTINITIALIZED;
    }

    HRESULT result = RegisterComServer();
    if (SUCCEEDED(result)) {
        result = RegisterProfile();
    }
    if (SUCCEEDED(result)) {
        result = RegisterCategories();
    }
    if (FAILED(result)) {
        UnregisterTextService();
    }
    return result;
}

HRESULT UnregisterTextService() {
    ComScope com;
    if (com.Usable()) {
        UnregisterCategories();
        UnregisterProfile();
    }
    UnregisterComServer();
    return S_OK;
}

}  // namespace commonime::tsf
