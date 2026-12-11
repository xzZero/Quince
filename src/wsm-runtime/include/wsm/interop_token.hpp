#pragma once
// The guest's own token for /api/interop/exec: 32 lowercase hex in <root>/runtime/config/interop-token,
// a 0600 secret file (secret_file.hpp, SecretPolicy::Regenerate). Separate from the API token, which
// never reaches the guest. Moved from interop.hpp by P1 G1 (guest_link deploys it).
#include "wsm/secret_file.hpp"

#include <sys/stat.h>

#include <cerrno>
#include <chrono>
#include <filesystem>
#include <string>
#include <thread>

namespace wsm::runtime {

// Creates path exclusively with a new token. "" on failure, with errno == EEXIST when something
// was already there.
inline std::string create_interop_token_file(const std::filesystem::path& path) {
    std::string t;
    if (!wsm::core::random_hex(16, t)) return {};
    return wsm::core::create_secret_file_exclusive(path, t) ? t : std::string();
}

// Returns "" when it cannot be read or created. A file that exists but cannot be read (another
// owner, no read permission) is never replaced (L6). A loose (group/other bits), symlinked, empty
// or invalid file is replaced with a new token, after two looks 50 ms apart in case another
// process is still writing it. A new file is created exclusively; if another process wins that
// race its token is read instead.
inline std::string load_or_create_interop_token(const std::string& root) {
    namespace fs = std::filesystem;
    const fs::path path = fs::path(root) / "runtime" / "config" / "interop-token";
    enum class State { Absent, Valid, Invalid, Unreadable };
    const auto read = [&](std::string& t) {
        struct stat st{};
        if (::lstat(path.c_str(), &st) != 0) return errno == ENOENT ? State::Absent : State::Unreadable;
        if (S_ISLNK(st.st_mode) || (S_ISREG(st.st_mode) && st.st_uid == ::geteuid() && (st.st_mode & 077) != 0))
            return State::Invalid;
        if (!S_ISREG(st.st_mode) || st.st_uid != ::geteuid()) return State::Unreadable;
        const auto got = wsm::core::read_secret_file(path, wsm::core::SecretPolicy::Regenerate);
        if (!got) return State::Unreadable;
        if (got->size() != 32 || got->find_first_not_of("0123456789abcdef") != std::string::npos) return State::Invalid;
        t = *got;
        return State::Valid;
    };
    for (int attempt = 0; attempt < 3; ++attempt) {
        std::string t;
        switch (read(t)) {
        case State::Valid: return t;
        case State::Unreadable: return {};
        case State::Invalid: {
            // Maybe another process is still writing it: look again before replacing it.
            if (attempt < 2) { std::this_thread::sleep_for(std::chrono::milliseconds(50)); continue; }
            std::string fresh;
            if (!wsm::core::random_hex(16, fresh)) return {};
            return wsm::core::write_secret_file(path, fresh) ? fresh : std::string();
        }
        case State::Absent: break;
        }
        std::string created = create_interop_token_file(path);
        if (!created.empty()) return created;
        if (errno != EEXIST) return {};
        std::this_thread::sleep_for(std::chrono::milliseconds(50));   // another process created it first: read its token
    }
    return {};
}

} // namespace wsm::runtime
