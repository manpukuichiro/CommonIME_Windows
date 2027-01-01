#pragma once

#include <Windows.h>
#include <ctfutb.h>
#include <ctffunc.h>
#include <olectl.h>

#include <atomic>

namespace commonime::tsf {

class TextService;

class InputModeLangBarItem final : public ITfLangBarItemButton, public ITfSource {
public:
    explicit InputModeLangBarItem(TextService* text_service);

    STDMETHODIMP QueryInterface(REFIID interface_id, void** object) override;
    STDMETHODIMP_(ULONG) AddRef() override;
    STDMETHODIMP_(ULONG) Release() override;

    STDMETHODIMP GetInfo(TF_LANGBARITEMINFO* info) override;
    STDMETHODIMP GetStatus(DWORD* status) override;
    STDMETHODIMP Show(BOOL show) override;
    STDMETHODIMP GetTooltipString(BSTR* tooltip) override;
    STDMETHODIMP OnClick(TfLBIClick click, POINT point, const RECT* area) override;
    STDMETHODIMP InitMenu(ITfMenu* menu) override;
    STDMETHODIMP OnMenuSelect(UINT identifier) override;
    STDMETHODIMP GetIcon(HICON* icon) override;
    STDMETHODIMP GetText(BSTR* text) override;

    STDMETHODIMP AdviseSink(REFIID interface_id, IUnknown* sink, DWORD* cookie) override;
    STDMETHODIMP UnadviseSink(DWORD cookie) override;

    HRESULT AddToLanguageBar(ITfThreadMgr* thread_manager);
    void RemoveFromLanguageBar(ITfThreadMgr* thread_manager);
    void Update(bool japanese_input);

private:
    ~InputModeLangBarItem();

    std::atomic<ULONG> reference_count_ = 1;
    TextService* text_service_ = nullptr;
    TF_LANGBARITEMINFO info_{};
    ITfLangBarItemSink* sink_ = nullptr;
    bool japanese_input_ = true;
    bool added_ = false;
    static constexpr DWORD kSinkCookie = 1;
};

}  // namespace commonime::tsf
