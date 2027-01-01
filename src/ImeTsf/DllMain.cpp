#include <Windows.h>

#include <new>

#include "ClassFactory.h"
#include "Guids.h"
#include "Module.h"
#include "Registration.h"

using commonime::tsf::ClassFactory;

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID reserved) {
    UNREFERENCED_PARAMETER(reserved);
    if (reason == DLL_PROCESS_ATTACH) {
        commonime::tsf::g_module_instance = instance;
        DisableThreadLibraryCalls(instance);
    }
    return TRUE;
}

STDAPI DllCanUnloadNow() {
    return commonime::tsf::g_object_count.load() == 0 &&
                   commonime::tsf::g_server_lock_count.load() == 0
               ? S_OK
               : S_FALSE;
}

STDAPI DllGetClassObject(REFCLSID class_id, REFIID interface_id, void** object) {
    if (object == nullptr) {
        return E_POINTER;
    }
    *object = nullptr;
    if (class_id != commonime::tsf::kTextServiceClsid) {
        return CLASS_E_CLASSNOTAVAILABLE;
    }

    auto* factory = new (std::nothrow) ClassFactory();
    if (factory == nullptr) {
        return E_OUTOFMEMORY;
    }
    const HRESULT result = factory->QueryInterface(interface_id, object);
    factory->Release();
    return result;
}

STDAPI DllRegisterServer() {
    return commonime::tsf::RegisterTextService();
}

STDAPI DllUnregisterServer() {
    return commonime::tsf::UnregisterTextService();
}
