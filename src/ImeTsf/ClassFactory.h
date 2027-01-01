#pragma once

#include <Unknwn.h>

namespace commonime::tsf {

class ClassFactory final : public IClassFactory {
public:
    ClassFactory();

    STDMETHODIMP QueryInterface(REFIID interface_id, void** object) override;
    STDMETHODIMP_(ULONG) AddRef() override;
    STDMETHODIMP_(ULONG) Release() override;
    STDMETHODIMP CreateInstance(IUnknown* outer, REFIID interface_id, void** object) override;
    STDMETHODIMP LockServer(BOOL lock) override;

private:
    virtual ~ClassFactory();

    LONG reference_count_ = 1;
};

}  // namespace commonime::tsf
