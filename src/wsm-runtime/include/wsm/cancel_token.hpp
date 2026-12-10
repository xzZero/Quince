#pragma once
// A cancel flag that blocking Win32 waits can include (a manual-reset event).
#include <windows.h>

#include <chrono>

namespace wsm::runtime {

class CancelToken {
public:
    CancelToken() : event_(CreateEventW(nullptr, TRUE, FALSE, nullptr)) {}
    ~CancelToken() { if (event_) CloseHandle(event_); }
    CancelToken(const CancelToken&) = delete;
    CancelToken& operator=(const CancelToken&) = delete;

    void cancel() { SetEvent(event_); }
    void reset() { ResetEvent(event_); }
    bool cancelled() const { return WaitForSingleObject(event_, 0) == WAIT_OBJECT_0; }
    // True if cancelled before or during the wait.
    bool wait_for(std::chrono::milliseconds d) const {
        const auto ms = d.count() <= 0 ? 0 : (d.count() >= INFINITE ? INFINITE - 1 : static_cast<DWORD>(d.count()));
        return WaitForSingleObject(event_, ms) == WAIT_OBJECT_0;
    }
    HANDLE handle() const { return event_; }

private:
    HANDLE event_;
};

} // namespace wsm::runtime
