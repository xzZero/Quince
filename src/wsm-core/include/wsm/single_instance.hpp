#pragma once
// One process per name (TD-11): a named mutex held for the object's lifetime. Pass a
// wsm::product name (Local\WSMac...), never a WSM one, so WSMac and WSM never block each other.
#include <windows.h>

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

} // namespace wsm::core
