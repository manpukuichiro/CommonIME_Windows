#pragma once

#include <msctf.h>

#include <string>

namespace commonime::tsf {

class TextService;

enum class EditAction {
    Update,
    Commit,
    Cancel,
    SelectCandidate,
    SelectFilter,
    NavigateCandidates,
    // Commit the converted text and keep composing the following text in the same
    // composition (ITfComposition::ShiftStart). Ending the composition and starting a
    // new one in two edit sessions loses the new composition in IMM32-based hosts.
    CommitAndContinue,
};

class EditSession final : public ITfEditSession {
public:
    EditSession(TextService* service, ITfContext* context, EditAction action, std::wstring text,
                std::size_t candidate_index = 0, std::wstring expected_reading = {},
                std::wstring committed_text = {}, int navigate_delta = 0,
                bool navigate_by_page = false);

    STDMETHODIMP QueryInterface(REFIID interface_id, void** object) override;
    STDMETHODIMP_(ULONG) AddRef() override;
    STDMETHODIMP_(ULONG) Release() override;
    STDMETHODIMP DoEditSession(TfEditCookie edit_cookie) override;

private:
    virtual ~EditSession();

    LONG reference_count_ = 1;
    TextService* service_ = nullptr;
    ITfContext* context_ = nullptr;
    EditAction action_ = EditAction::Update;
    std::wstring text_;
    std::size_t candidate_index_ = 0;
    std::wstring expected_reading_;
    std::wstring committed_text_;
    int navigate_delta_ = 0;
    bool navigate_by_page_ = false;
};

}  // namespace commonime::tsf
