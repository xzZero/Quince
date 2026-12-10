// WSMACENV (P2 D3): which Windows variables reach the guest, and how /p and /l translate paths.
#include "wsmac/cli.hpp"

#include <iostream>
#include <map>
#include <optional>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#define CHECK(cond) do { \
    if (!(cond)) { \
        std::cerr << "CHECK FAILED at line " << __LINE__ << ": " #cond "\n"; \
        return 1; \
    } \
} while (0)

using Env = std::vector<std::pair<std::string, std::string>>;

static Env vars(const std::wstring& spec, const std::map<std::wstring, std::wstring>& windows, std::string* warnings = nullptr) {
    std::ostringstream warn;
    auto lookup = [&](const std::wstring& name) -> std::optional<std::wstring> {
        const auto it = windows.find(name);
        if (it == windows.end()) return std::nullopt;
        return it->second;
    };
    const std::vector<wsm::runtime::Share> shares = {{"C", L"C:\\", wsm::runtime::DriveAccess::ReadWrite},
                                                     {"D", L"D:\\", wsm::runtime::DriveAccess::ReadOnly}};
    Env env = wsmac::wsmacenv_vars(spec, lookup, shares, warn);
    if (warnings) *warnings = warn.str();
    return env;
}

int main() {
    const std::map<std::wstring, std::wstring> win = {
        {L"GOPATH", L"C:\\go"}, {L"FOO", L"a'b"}, {L"LIST", L"C:\\a;D:\\b"}, {L"BAD-NAME", L"x"},
        {L"UNC", L"\\\\server\\s"}, {L"UML", L"\u00fc"}, {L"OUT", L"w"}, {L"Q", L"x;y"},
    };
    CHECK(vars(L"GOPATH/p:FOO", win) == (Env{{"GOPATH", "/Volumes/C/go"}, {"FOO", "a'b"}}));
    CHECK(vars(L"LIST/l", win) == (Env{{"LIST", "/Volumes/C/a:/Volumes/D/b"}}));
    CHECK(vars(L"FOO/u", win) == (Env{{"FOO", "a'b"}}));
    CHECK(vars(L"UML", win) == (Env{{"UML", "\xc3\xbc"}}));
    CHECK(vars(L"OUT/w", win).empty());                       // guest-to-Windows only: not sent
    CHECK(vars(L"MISSING:FOO", win) == (Env{{"FOO", "a'b"}}));   // unset: skipped
    CHECK(vars(L"", win).empty());
    CHECK(vars(L"::FOO::", win) == (Env{{"FOO", "a'b"}}));

    std::string warn;
    CHECK(vars(L"BAD-NAME:FOO", win, &warn) == (Env{{"FOO", "a'b"}}));
    CHECK(warn.find("BAD-NAME") != std::string::npos);
    CHECK(vars(L"FOO/x", win, &warn).empty() && warn.find("FOO/x") != std::string::npos);   // unknown flag
    CHECK(vars(L"FOO/pl", win, &warn).empty());                                             // /p and /l conflict
    CHECK(vars(L"UNC/p", win, &warn).empty() && warn.find("UNC") != std::string::npos);     // not mappable
    CHECK(vars(L"Q/l", win, &warn).empty());

    std::cout << "wsmac_env_tests passed\n";
    return 0;
}
