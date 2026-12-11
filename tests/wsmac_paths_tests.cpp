// Host path mapping against the vector table shared with the guest wsmacpath tool.
#include "wsm/guest_paths.hpp"

#include <windows.h>

#include <algorithm>
#include <fstream>
#include <iterator>
#include <iostream>
#include <string>

namespace {

std::wstring widen(const std::string& s) {
    std::wstring w(MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), static_cast<int>(w.size()));
    return w;
}

std::string narrow(const std::wstring& w) {
    std::string s(WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), static_cast<int>(s.size()), nullptr, nullptr);
    return s;
}

} // namespace

int main() {
    using namespace wsm::runtime;
    std::ifstream in(WSMAC_PATHS_VECTORS, std::ios::binary);
    if (!in) { std::cerr << "cannot open " WSMAC_PATHS_VECTORS "\n"; return 1; }
    std::ifstream table(WSMAC_SHARES_TABLE, std::ios::binary);
    const auto shares = parse_share_table(std::string(std::istreambuf_iterator<char>(table), {}));
    if (shares.size() != 6) { std::cerr << "cannot read " WSMAC_SHARES_TABLE "\n"; return 1; }
    int failures = 0, count = 0;
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line[0] == '#') continue;
        const auto t1 = line.find('\t'), t2 = line.find('\t', t1 + 1);
        const std::string mode = line.substr(0, t1), input = line.substr(t1 + 1, t2 - t1 - 1), expected = line.substr(t2 + 1);
        std::string got = "!";
        if (mode == "u") {
            if (auto r = windows_to_guest(shares, widen(input))) got = *r;
        } else {
            if (auto r = guest_to_windows(shares, input)) got = narrow(*r);
            if (mode == "m" && got != "!") std::replace(got.begin(), got.end(), '\\', '/');
        }
        ++count;
        if (got != expected) {
            ++failures;
            std::cerr << "FAIL " << mode << " [" << input << "] expected [" << expected << "] got [" << got << "]\n";
        }
    }
    // Invalid UTF-16 (lone surrogate) and invalid UTF-8 are rejected, not mangled.
    if (windows_to_guest(shares, std::wstring(L"C:\\a") + wchar_t(0xD800))) { ++failures; std::cerr << "FAIL lone surrogate\n"; }
    if (guest_to_windows(shares, "/Volumes/C/\xff")) { ++failures; std::cerr << "FAIL invalid UTF-8\n"; }
    // Moved from wsmac_guest_setup_tests by P1 G1: the share table guest_setup_stdin sends as WSMAC_SHARES.
    {
        const std::vector<Share> t = {{"C", L"C:\\", DriveAccess::ReadWrite}, {"proj b", L"H:\\Code\\proj b", DriveAccess::ReadWrite}};
        if (share_table(t) != "C\tC:\\\nproj b\tH:\\Code\\proj b\n") { ++failures; std::cerr << "FAIL share_table\n"; }
    }
    if (count < 30) { std::cerr << "only " << count << " vectors read\n"; return 1; }
    if (failures) return 1;
    std::cout << "wsmac_paths_tests: " << count << " vectors ok\n";
    return 0;
}
