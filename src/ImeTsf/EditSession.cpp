#include "EditSession.h"

#include "TextService.h"

#include <utility>

namespace commonime::tsf {

EditSession::EditSession(TextService* service, ITfContext* context, EditAction action, std::wstring text,
                         std::size_t candidate_index, std::wstring expected_reading,
                         std::wstring committed_text, int navigate_delta, bool navigate_by_page)
    : service_(service), context_(context), action_(action), text_(std::move(text)),
      candidate_index_(candidate_index), expected_reading_(std::move(expected_reading)),
      committed_text_(std::move(committed_text)), navigate_delta_(navigate_delta),
      navigate_by_page_(navigate_by_page) {
    service_->AddRef();
    context_->AddRef();
}

EditSession::~EditSession() {
    context_->Release();
    service_->Release();
}

STDMETHODIMP EditSession::QueryInterface(REFIID interface_id, void** object) {
    if (object == nullptr) {
        return E_POINTER;
    }
    *object = nullptr;
    if (interface_id == IID_IUnknown || interface_id == IID_ITfEditSession) {
        *object = static_cast<ITfEditSession*>(this);
        AddRef();
        return S_OK;
    }
    return E_NOINTERFACE;
}

STDMETHODIMP_(ULONG) EditSession::AddRef() {
    return static_cast<ULONG>(InterlockedIncrement(&reference_count_));
}

STDMETHODIMP_(ULONG) EditSession::Release() {
    const LONG count = InterlockedDecrement(&reference_count_);
    if (count == 0) {
        delete this;
    }
    return static_cast<ULONG>(count);
}

STDMETHODIMP EditSession::DoEditSession(TfEditCookie edit_cookie) {
    if (action_ == EditAction::CommitAndContinue) {
        return service_->ApplyCommitAndContinue(edit_cookie, context_, committed_text_, text_);
    }
    if (action_ == EditAction::SelectCandidate) {
        return service_->ApplyCandidateSelection(edit_cookie, context_, candidate_index_, text_, expected_reading_);
    }
    if (action_ == EditAction::SelectFilter) {
        return service_->ApplyFilterSelection(
            edit_cookie, context_, static_cast<commonime::CandidateFilter>(candidate_index_));
    }
    if (action_ == EditAction::NavigateCandidates) {
        return service_->ApplyCandidateNavigation(
            edit_cookie, context_, navigate_delta_, navigate_by_page_);
    }
    return service_->ApplyEdit(edit_cookie, context_, action_, text_);
}

}  // namespace commonime::tsf
