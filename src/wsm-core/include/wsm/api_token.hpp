#pragma once
// The per-install API token: 64 lowercase hex chars in <root>\runtime\config\api-token,
// DPAPI-protected. wsmacd creates it; clients only read it.
#include "wsm/secret_file.hpp"

#include <windows.h>
#include <bcrypt.h>

#include <filesystem>
#include <optional>
#include <string>

#pragma comment(lib, "bcrypt.lib")

namespace wsm::core {

inline std::filesystem::path api_token_path(const std::string& root) {
    // root is in the process code page, like every other wsm root string.
    return std::filesystem::path(root) / "runtime" / "config" / "api-token";
}

inline bool is_valid_api_token(const std::string& token) {
    return token.size() == 64 && token.find_first_not_of("0123456789abcdef") == std::string::npos;
}

// Reads only, never creates. Missing or invalid token: nullopt.
inline std::optional<std::string> read_api_token(const std::string& root) {
    auto token = read_secret_file(api_token_path(root));
    if (!token || !is_valid_api_token(*token)) return std::nullopt;
    return token;
}

// Returns the token, creating a new random one if it is missing or invalid. A legacy
// plaintext token is kept and rewritten protected.
inline std::optional<std::string> load_or_create_api_token(const std::string& root) {
    const auto path = api_token_path(root);
    bool legacy = false;
    if (auto token = read_secret_file(path, &legacy); token && is_valid_api_token(*token)) {
        if (legacy && !write_secret_file(path, *token)) return std::nullopt;
        return token;
    }
    unsigned char bytes[32];
    if (!BCRYPT_SUCCESS(BCryptGenRandom(nullptr, bytes, sizeof(bytes), BCRYPT_USE_SYSTEM_PREFERRED_RNG)))
        return std::nullopt;
    static constexpr char kHex[] = "0123456789abcdef";
    std::string token;
    for (unsigned char b : bytes) { token.push_back(kHex[b >> 4]); token.push_back(kHex[b & 15]); }
    SecureZeroMemory(bytes, sizeof(bytes));
    if (!write_secret_file(path, token)) return std::nullopt;
    return token;
}

} // namespace wsm::core
