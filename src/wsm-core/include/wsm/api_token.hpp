#pragma once
// The per-install API token: 64 lowercase hex chars in <root>/runtime/config/api-token, a 0600
// secret file (secret_file.hpp). quinced creates it at startup; clients only read it.
#include "wsm/secret_file.hpp"

#include <sys/stat.h>

#include <cerrno>
#include <filesystem>
#include <iostream>
#include <optional>
#include <string>

namespace wsm::core {

inline std::filesystem::path api_token_path(const std::string& root) {
    return std::filesystem::path(root) / "runtime" / "config" / "api-token";
}

inline bool is_valid_api_token(const std::string& token) {
    return token.size() == 64 && token.find_first_not_of("0123456789abcdef") == std::string::npos;
}

// Reads only, never creates. Missing, invalid or loose (readable by others) token: nullopt.
// A token that turns loose while quinced runs stays nullopt until quinced restarts and replaces it.
inline std::optional<std::string> read_api_token(const std::string& root) {
    auto token = read_secret_file(api_token_path(root), SecretPolicy::Regenerate);
    if (!token || !is_valid_api_token(*token)) return std::nullopt;
    return token;
}

// The valid token, or a new random one: created exclusively when missing (a concurrent creator's
// token wins), written over a present but invalid, empty or loose file.
inline std::optional<std::string> load_or_create_api_token(const std::string& root) {
    if (auto token = read_api_token(root)) return token;
    const auto path = api_token_path(root);
    std::string token;
    if (!random_hex(32, token)) return std::nullopt;
    struct stat st{};
    if (::lstat(path.c_str(), &st) != 0) {
        if (errno != ENOENT) return std::nullopt;
        if (create_secret_file_exclusive(path, token)) return token;
        if (errno != EEXIST) return std::nullopt;
        if (auto winner = read_api_token(root)) return winner;
    } else if (S_ISREG(st.st_mode) && (st.st_mode & 077) != 0) {   // only a file can have leaked
        std::cerr << "[api-token] secret was readable by others; replaced\n";
    }
    if (!write_secret_file(path, token)) return std::nullopt;
    return token;
}

} // namespace wsm::core
