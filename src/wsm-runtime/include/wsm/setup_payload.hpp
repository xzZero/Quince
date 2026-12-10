#pragma once
// The first-boot payload folder holds the runtime password and kcpassword in clear text. This
// guard removes it when setup leaves the step by any path: success, an early return, or a
// cancel (SetupCancelled unwinding through it).
#include <filesystem>
#include <string>
#include <system_error>

namespace wsm::runtime {

class SetupPayloadGuard {
public:
    explicit SetupPayloadGuard(std::string dir) : dir_(std::move(dir)) {}
    ~SetupPayloadGuard() {
        std::error_code ec;
        std::filesystem::remove_all(dir_, ec);
    }
    SetupPayloadGuard(const SetupPayloadGuard&) = delete;
    SetupPayloadGuard& operator=(const SetupPayloadGuard&) = delete;

private:
    std::string dir_;
};

} // namespace wsm::runtime
