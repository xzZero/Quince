#pragma once
// Secrets at rest, protected with DPAPI for the current Windows user. A protected file is
// "WSMACDPAPI1\n" followed by the DPAPI blob. Files without the magic are legacy plaintext
// (P0-era installs) and are still readable so callers can migrate them.
#include <windows.h>
#include <wincrypt.h>

#include <atomic>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>

#pragma comment(lib, "crypt32.lib")

namespace wsm::core {

inline constexpr std::string_view kSecretMagic = "WSMACDPAPI1\n";

inline std::optional<std::string> protect_secret(std::string_view plain) {
    if (plain.size() > MAXDWORD) return std::nullopt;
    DATA_BLOB in{static_cast<DWORD>(plain.size()), reinterpret_cast<BYTE*>(const_cast<char*>(plain.data()))};
    DATA_BLOB out{};
    if (!CryptProtectData(&in, L"WSMac secret", nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out))
        return std::nullopt;
    std::string stored(kSecretMagic);
    stored.append(reinterpret_cast<const char*>(out.pbData), out.cbData);
    LocalFree(out.pbData);
    return stored;
}

inline std::optional<std::string> unprotect_secret(std::string_view stored) {
    if (stored.substr(0, kSecretMagic.size()) != kSecretMagic) return std::nullopt;
    stored.remove_prefix(kSecretMagic.size());
    if (stored.size() > MAXDWORD) return std::nullopt;
    DATA_BLOB in{static_cast<DWORD>(stored.size()), reinterpret_cast<BYTE*>(const_cast<char*>(stored.data()))};
    DATA_BLOB out{};
    if (!CryptUnprotectData(&in, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out))
        return std::nullopt;
    std::string plain(reinterpret_cast<const char*>(out.pbData), out.cbData);
    SecureZeroMemory(out.pbData, out.cbData);
    LocalFree(out.pbData);
    return plain;
}

// Protects and writes atomically: <file>.tmp-<pid>-<thread>-<n>, then a write-through rename over <file>.
inline bool write_secret_file(const std::filesystem::path& file, std::string_view plain) {
    const auto stored = protect_secret(plain);
    if (!stored) return false;
    std::error_code ec;
    std::filesystem::create_directories(file.parent_path(), ec);
    if (ec) return false;
    // Unique per write: two writers (threads or processes) never truncate each other's file.
    static std::atomic<unsigned> counter{0};
    const std::filesystem::path tmp = file.wstring() + L".tmp-" + std::to_wstring(GetCurrentProcessId()) + L"-" +
                                      std::to_wstring(GetCurrentThreadId()) + L"-" + std::to_wstring(++counter);
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        out.write(stored->data(), static_cast<std::streamsize>(stored->size()));
        out.close();
        if (!out) { std::filesystem::remove(tmp, ec); return false; }
    }
    // A rename over a file another writer or reader has open fails for a moment: retry briefly.
    bool moved = false;
    for (int attempt = 0; attempt < 50 && !moved; ++attempt) {
        moved = MoveFileExW(tmp.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
        const DWORD error = moved ? 0 : GetLastError();
        if (!moved && error != ERROR_ACCESS_DENIED && error != ERROR_SHARING_VIOLATION) break;
        if (!moved) Sleep(10);
    }
    if (!moved) {
        std::filesystem::remove(tmp, ec);
        return false;
    }
    return true;
}

// Protected file: the decrypted secret. Legacy plaintext: the content without trailing CR/LF,
// and *legacy_plaintext = true. Missing file or failed decryption: nullopt.
inline std::optional<std::string> read_secret_file(const std::filesystem::path& file, bool* legacy_plaintext = nullptr) {
    std::ifstream in(file, std::ios::binary);
    if (!in) return std::nullopt;
    std::string content{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    const bool legacy = content.compare(0, kSecretMagic.size(), kSecretMagic) != 0;
    if (legacy_plaintext) *legacy_plaintext = legacy;
    if (!legacy) return unprotect_secret(content);
    while (!content.empty() && (content.back() == '\r' || content.back() == '\n')) content.pop_back();
    return content;
}

} // namespace wsm::core
