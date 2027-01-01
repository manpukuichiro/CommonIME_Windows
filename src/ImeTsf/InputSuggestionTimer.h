#pragma once

#include <Windows.h>

#include <cstdint>
#include <string>

namespace commonime::tsf {

// Runs on the TSF owner's message thread. No worker retains a DLL, converter,
// or COM context after deactivation. A queued old WM_TIMER cannot fire early
// after Schedule() resets the deadline.
class InputSuggestionTimer final {
public:
    using Callback = void (*)(void*);

    InputSuggestionTimer(HINSTANCE instance, Callback callback, void* context)
        : instance_(instance), callback_(callback), context_(context),
          class_name_(L"CommonIME.InputSuggestionTimer." +
                      std::to_wstring(reinterpret_cast<std::uintptr_t>(this))) {}

    ~InputSuggestionTimer() { Close(); }
    InputSuggestionTimer(const InputSuggestionTimer&) = delete;
    InputSuggestionTimer& operator=(const InputSuggestionTimer&) = delete;

    void Schedule(UINT delay_ms = 120) {
        Cancel();
        if (!EnsureWindow()) return;
        deadline_ = GetTickCount64() + delay_ms;
        if (SetTimer(window_, 1, delay_ms, nullptr) == 0) deadline_ = 0;
    }

    void Cancel() noexcept {
        deadline_ = 0;
        if (window_ != nullptr) KillTimer(window_, 1);
    }

    void Close() noexcept {
        Cancel();
        if (window_ != nullptr) {
            DestroyWindow(window_);
            window_ = nullptr;
        }
        if (registered_) {
            UnregisterClassW(class_name_.c_str(), instance_);
            registered_ = false;
        }
    }

private:
    bool EnsureWindow() {
        if (window_ != nullptr) return true;
        if (!registered_) {
            WNDCLASSW window_class{};
            window_class.hInstance = instance_;
            window_class.lpszClassName = class_name_.c_str();
            window_class.lpfnWndProc = WindowProc;
            if (RegisterClassW(&window_class) == 0) return false;
            registered_ = true;
        }
        window_ = CreateWindowExW(0, class_name_.c_str(), L"", 0, 0, 0, 0, 0,
                                  HWND_MESSAGE, nullptr, instance_, this);
        return window_ != nullptr;
    }

    static LRESULT CALLBACK WindowProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
        if (message == WM_NCCREATE) {
            const auto* creation = reinterpret_cast<const CREATESTRUCTW*>(lparam);
            SetWindowLongPtrW(window, GWLP_USERDATA,
                              reinterpret_cast<LONG_PTR>(creation->lpCreateParams));
        }
        auto* timer = reinterpret_cast<InputSuggestionTimer*>(GetWindowLongPtrW(window, GWLP_USERDATA));
        if (message == WM_TIMER && wparam == 1 && timer != nullptr) {
            if (timer->deadline_ != 0 && GetTickCount64() >= timer->deadline_) {
                const auto callback = timer->callback_;
                void* context = timer->context_;
                timer->Cancel();
                // Callback may destroy the timer; do not access it afterwards.
                if (callback != nullptr) callback(context);
            }
            return 0;
        }
        if (message == WM_NCDESTROY) SetWindowLongPtrW(window, GWLP_USERDATA, 0);
        return DefWindowProcW(window, message, wparam, lparam);
    }

    HINSTANCE instance_ = nullptr;
    Callback callback_ = nullptr;
    void* context_ = nullptr;
    std::wstring class_name_;
    HWND window_ = nullptr;
    ULONGLONG deadline_ = 0;
    bool registered_ = false;
};

}  // namespace commonime::tsf
