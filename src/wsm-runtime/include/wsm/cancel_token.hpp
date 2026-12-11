#pragma once
// A cancel flag that blocking waits can poll: an eventfd, readable while cancelled.
#include <poll.h>
#include <sys/eventfd.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <system_error>

namespace wsm::runtime {

class CancelToken {
public:
    CancelToken() : fd_(eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK)) {
        if (fd_ < 0) throw std::system_error(errno, std::generic_category(), "eventfd");
    }
    ~CancelToken() { close(fd_); }
    CancelToken(const CancelToken&) = delete;
    CancelToken& operator=(const CancelToken&) = delete;

    void cancel() {
        const uint64_t one = 1;
        if (write(fd_, &one, sizeof one) < 0) {}   // EAGAIN only at a counter near 2^64: still readable
    }
    void reset() {
        uint64_t v;
        while (read(fd_, &v, sizeof v) > 0) {}   // one read zeroes the counter; EAGAIN once drained
    }
    bool cancelled() const { return wait_for(std::chrono::milliseconds(0)); }
    // True if cancelled before or during the wait.
    bool wait_for(std::chrono::milliseconds d) const {
        using namespace std::chrono;
        const auto deadline = steady_clock::now() + std::clamp(d, milliseconds(0), duration_cast<milliseconds>(hours(24 * 365)));
        for (;;) {
            const auto left = std::max<long long>(0, duration_cast<milliseconds>(deadline - steady_clock::now()).count());
            pollfd p{fd_, POLLIN, 0};
            const int r = poll(&p, 1, static_cast<int>(std::min<long long>(left, 1 << 30)));
            if (r > 0) return true;
            if (r == 0 && left <= (1 << 30)) return false;
            if (r < 0 && errno != EINTR) return false;
        }
    }
    int fd() const { return fd_; }

private:
    int fd_;
};

} // namespace wsm::runtime
