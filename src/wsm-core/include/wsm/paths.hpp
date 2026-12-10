#pragma once
#include <windows.h>
#include <shlobj.h>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>

#include "wsm/product.hpp"

namespace wsm::core {

// Stable FNV-1a 64 identity of a data root, so per-install files outside the root (the SSH key
// copy, the socket directory) never collide between installs.
inline uint64_t root_id(const std::string& root) {
    std::filesystem::path p = std::filesystem::path(root).lexically_normal();
    // "X\." normalises to "X\": drop the trailing separator so both name one root (not "H:\").
    if (!p.has_filename() && p.has_relative_path()) p = p.parent_path();
    uint64_t h = 14695981039346656037ull;
    for (unsigned char c : p.string()) { h ^= c; h *= 1099511628211ull; }
    return h;
}

// %LOCALAPPDATA% (the environment wins over the shell folder so tests can redirect it).
inline bool local_app_data(char (&out)[MAX_PATH]) {
    DWORD n = GetEnvironmentVariableA("LOCALAPPDATA", out, MAX_PATH);
    if (n > 0 && n < MAX_PATH) return true;
    return SUCCEEDED(SHGetFolderPathA(nullptr, CSIDL_LOCAL_APPDATA, nullptr, 0, out));
}

// Portable, machine-agnostic WSM path resolver.
// Priority:
//   1. %WSMAC_ROOT% environment variable (if set)
//   2. %LOCALAPPDATA%\WSMac\root.txt (user-selected storage folder in WSMac Manager)
//   3. Directory containing the executable if it contains a `runtime` or `ui` sibling
//   4. %LOCALAPPDATA%\WSMac (universal default on any Windows 10/11 PC)
inline std::string resolve_wsm_root() {
    namespace fs = std::filesystem;

    // Narrow strings use the process code page: UTF-8 in every WSMac program (wsmac.manifest,
    // TD-28), so any path converts. Buffers are sized by the API, never cut at MAX_PATH.
    // 1. Environment variable override
    if (const DWORD need = GetEnvironmentVariableW(wsm::product::kRootEnvVar, nullptr, 0); need > 1) {
        std::wstring env(need, L'\0');
        const DWORD n = GetEnvironmentVariableW(wsm::product::kRootEnvVar, env.data(), need);
        // string() throws when the path has characters outside a non-UTF-8 code page; fall through.
        if (n > 0 && n < need) try { return fs::path(env.substr(0, n)).string(); } catch (const std::system_error&) {}
    }

    // 2. Persistent user-chosen storage path (%LOCALAPPDATA%\WSMac\root.txt)
    char local_app[MAX_PATH] = {};
    if (local_app_data(local_app)) {
        fs::path cfg = fs::path(local_app) / wsm::product::kDataDirName / "root.txt";
        std::error_code ec;
        if (fs::exists(cfg, ec)) {
            std::ifstream f(cfg);
            std::string line;
            if (std::getline(f, line) && !line.empty()) {
                while (!line.empty() && (line.back() == '\r' || line.back() == '\n' || line.back() == ' ')) line.pop_back();
                if (!line.empty()) return line;
            }
        }
    }

    // 3. Portable layout relative to exe (e.g. <root>\bin\wsmacd.exe or <root>\build\native\bin\wsmacd.exe)
    std::wstring exe(MAX_PATH, L'\0');
    for (;;) {
        const DWORD n = GetModuleFileNameW(nullptr, exe.data(), static_cast<DWORD>(exe.size()));
        if (n < exe.size()) { exe.resize(n); break; }
        if (exe.size() >= 32768) { exe.clear(); break; }
        exe.resize(exe.size() * 2);
    }
    if (!exe.empty()) {
        fs::path p = fs::path(exe).parent_path();
        for (int up = 0; up < 4; ++up) {
            std::error_code ec;
            if (fs::exists(p / "src" / "wsm-manager", ec) || fs::exists(p / "ui", ec)) {
                try { return p.string(); } catch (const std::system_error&) { break; }
            }
            if (!p.has_parent_path() || p == p.parent_path()) break;
            p = p.parent_path();
        }
    }

    // 4. Universal fallback: %LOCALAPPDATA%\WSMac
    if (local_app[0] != '\0') {
        return (fs::path(local_app) / wsm::product::kDataDirName).string();
    }
    return fs::path(wsm::product::kFallbackRoot).string();
}

inline bool save_wsm_root(const std::string& new_root) {
    namespace fs = std::filesystem;
    char local_app[MAX_PATH] = {};
    if (!local_app_data(local_app)) return false;
    fs::path dir = fs::path(local_app) / wsm::product::kDataDirName;
    std::error_code ec;
    fs::create_directories(dir, ec);
    std::ofstream f(dir / "root.txt", std::ios::trunc);
    if (!f) return false;
    f << new_root << "\n";
    return true;
}

} // namespace wsm::core
