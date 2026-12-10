#pragma once
// One process per name (TD-11): a named mutex held for the object's lifetime. Pass a
// wsm::product name (Local\WSMac...), never a WSM one, so WSMac and WSM never block each other.
#include <windows.h>

#include <string>

namespace wsm::core {

class SingleInstance {
public:
    explicit SingleInstance(const wchar_t* name) : mutex_(CreateMutexW(nullptr, FALSE, name)) {
        // CreateMutexW opens an existing mutex and reports ERROR_ALREADY_EXISTS; that is
        // another instance. A failed create (no handle) is not treated as one: the process runs.
        acquired_ = !(mutex_ != nullptr && GetLastError() == ERROR_ALREADY_EXISTS);
    }
    ~SingleInstance() {
        if (mutex_) CloseHandle(mutex_);
    }
    SingleInstance(const SingleInstance&) = delete;
    SingleInstance& operator=(const SingleInstance&) = delete;

    bool acquired() const { return acquired_; }

private:
    HANDLE mutex_ = nullptr;
    bool acquired_ = false;
};

// L-326: what a Manager start does. Run = go on; Activate = bring the running Manager to the
// front and exit; Wait = WSMac is quitting, check again soon; GiveUp = quit still running at the limit.
enum class ManagerStart { Run, Activate, Wait, GiveUp };

inline ManagerStart manager_start_action(bool acquired, bool quitting, unsigned long long waited_ms,
                                         unsigned long long limit_ms) {
    // While quitting, even a free name means wait: wsmacd is still up and about to exit.
    if (quitting) return waited_ms >= limit_ms ? ManagerStart::GiveUp : ManagerStart::Wait;
    return acquired ? ManagerStart::Run : ManagerStart::Activate;
}

// L-326: a Manager waiting for a quit holds this event (per process), so wsmacd's quit, which
// closes every Manager of the install, leaves the waiting one alone.
inline std::wstring manager_waiting_name(unsigned long pid) {
    return L"Local\\WSMac.ManagerWaiting." + std::to_wstring(pid);
}

// Whether a named event exists. The handle is closed at once: kept open it would keep the event alive.
inline bool event_exists(const std::wstring& name) {
    HANDLE h = OpenEventW(SYNCHRONIZE, FALSE, name.c_str());
    if (h) CloseHandle(h);
    return h != nullptr;
}

} // namespace wsm::core
