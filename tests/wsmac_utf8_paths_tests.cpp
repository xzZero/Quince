// UTF-8 code page and long paths (TD-28): built with wsmac.manifest like every WSMac program,
// so narrow strings are UTF-8 and paths longer than MAX_PATH work.
#include "wsm/paths.hpp"

#include <windows.h>

#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

#define CHECK(cond) do { \
    if (!(cond)) { \
        std::cerr << "CHECK FAILED at line " << __LINE__ << ": " #cond "\n"; \
        return 1; \
    } \
} while (0)

namespace fs = std::filesystem;

static std::string utf8(const std::wstring& w) {
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

int main() {
    CHECK(GetACP() == CP_UTF8);
    const fs::path top = fs::temp_directory_path() / (L"wsmac-Zoë-日本-" + std::to_wstring(GetCurrentProcessId()));
    fs::path root = top;
    // Long paths also need Windows' LongPathsEnabled policy, which a test must not change.
    DWORD enabled = 0, size = sizeof(enabled);
    const bool long_paths = RegGetValueW(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Control\\FileSystem", L"LongPathsEnabled",
                                         RRF_RT_REG_DWORD, nullptr, &enabled, &size) == ERROR_SUCCESS && enabled == 1;
    if (long_paths) {
        while (root.wstring().size() < 300) root /= L"long-folder-name-0123456789";   // past MAX_PATH
    } else {
        root /= L"short";
        std::cout << "note: LongPathsEnabled is off on this PC; the path past MAX_PATH was not exercised\n";
    }
    CHECK(SetEnvironmentVariableW(L"WSMAC_ROOT", root.c_str()));
    const std::string resolved = wsm::core::resolve_wsm_root();
    CHECK(resolved == utf8(root.wstring()));
    std::error_code ec;
    fs::create_directories(fs::path(resolved) / "runtime" / "config", ec);
    CHECK(!ec);
    { std::ofstream(resolved + "\\runtime\\config\\x") << "written"; }
    std::string back;
    { std::ifstream in(resolved + "\\runtime\\config\\x"); std::getline(in, back); }
    CHECK(back == "written");
    fs::remove_all(top, ec);
    std::cout << "wsmac_utf8_paths_tests passed\n";
    return 0;
}
