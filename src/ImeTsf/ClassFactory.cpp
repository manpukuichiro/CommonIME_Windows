#include "ClassFactory.h"

#include "Module.h"
#include "TextService.h"

namespace commonime::tsf {

ClassFactory::ClassFactory() {
    ++g_object_count;
}

ClassFactory::~ClassFactory() {
    --g_object_count;
}

STDMETHODIMP ClassFactory::QueryInterface(REFIID interface_id, void** object) {
    if (object == nullptr) {
        return E_POINTER;
    }
    *object = nullptr;
    if (interface_id == IID_IUnknown || interface_id == IID_IClassFactory) {
        *object = static_cast<IClassFactory*>(this);
        AddRef();
        return S_OK;
    }
    return E_NOINTERFACE;
}

STDMETHODIMP_(ULONG) ClassFactory::AddRef() {
    return static_cast<ULONG>(InterlockedIncrement(&reference_count_));
}

STDMETHODIMP_(ULONG) ClassFactory::Release() {
    const LONG count = InterlockedDecrement(&reference_count_);
    if (count == 0) {
        delete this;
    }
    return static_cast<ULONG>(count);
}

STDMETHODIMP ClassFactory::CreateInstance(IUnknown* outer, REFIID interface_id, void** object) {
    return TextService::CreateInstance(outer, interface_id, object);
}

STDMETHODIMP ClassFactory::LockServer(BOOL lock) {
    if (lock) {
        ++g_server_lock_count;
    } else {
        --g_server_lock_count;
    }
    return S_OK;
}

}  // namespace commonime::tsf

