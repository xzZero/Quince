#pragma once
// Windows path <-> guest path through the shares (owner's policy of 2026-12-07). The canonical
// guest form is /Volumes/<share name>/... (C2 links). No file access. Mirrors
// src/wsm-guest/agent/wsmacpath.sh; both are tested against tests/fixtures/wsmac_paths_vectors.tsv
// with the share table tests/fixtures/wsmac_shares.tsv.
#include "wsm/share_policy.hpp"

#include <windows.h>

#include <algorithm>
#include <filesystem>

#include <optional>
#include <string>
#include <vector>

namespace wsm::runtime {
namespace guest_paths_detail {

// Splits on any separator in seps, drops empty segments, rejects ".", "..", ':' and control chars
// (and any char in also_bad), so a mapped path can never leave its drive or change meaning.
template <class S>
inline std::optional<std::vector<S>> segments(const S& rest, const S& seps, typename S::value_type also_bad) {
    std::vector<S> out;
    S part;
    const auto flush = [&]() -> bool {
        if (part.empty()) return true;
        if (part.size() <= 2 && part.find_first_not_of(typename S::value_type('.')) == S::npos) return false;
        out.push_back(part);
        part.clear();
        return true;
    };
    for (auto c : rest) {
        if (seps.find(c) != S::npos) { if (!flush()) return std::nullopt; continue; }
        if ((c >= 0 && c < 32) || c == ':' || c == also_bad) return std::nullopt;
        part += c;
    }
    if (!flush()) return std::nullopt;
    return out;
}

inline std::optional<std::string> utf8(const std::wstring& w) {
    if (w.empty()) return std::string();
    const int n = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return std::nullopt;
    std::string s(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

inline std::optional<std::wstring> wide(const std::string& s) {
    if (s.empty()) return std::wstring();
    const int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return std::nullopt;
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

} // namespace guest_paths_detail

// The message for a path outside every share (C1, C3, wsmacpath.sh says the same).
inline std::string not_shared_message(const std::string& path) {
    return path + " is not shared with macOS; add it in WSMac Settings > Sharing";
}

// "name<TAB>Windows root" lines: the share table C2 installs as /usr/local/wsmac/shares for
// wsmacpath.sh, and the tests' fixture. Bad lines are skipped.
inline std::string share_table(const std::vector<Share>& shares) {
    std::string out;
    for (const auto& s : shares)
        if (const auto root = guest_paths_detail::utf8(s.root.wstring()))
            if (s.name.find_first_of("\t\n\r/") == std::string::npos) out += s.name + "\t" + *root + "\n";
    return out;
}
inline std::vector<Share> parse_share_table(const std::string& text) {
    std::vector<Share> shares;
    size_t at = 0;
    while (at < text.size()) {
        size_t end = text.find('\n', at);
        if (end == std::string::npos) end = text.size();
        std::string line = text.substr(at, end - at);
        at = end + 1;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const size_t tab = line.find('\t');
        if (tab == std::string::npos || tab == 0) continue;
        const auto root = guest_paths_detail::wide(line.substr(tab + 1));
        if (root && !root->empty()) shares.push_back({line.substr(0, tab), std::filesystem::path(*root), DriveAccess::ReadOnly});
    }
    return shares;
}

// C:\a\b inside a share -> /Volumes/<share name>/<rest> (C2's links; drive roots are named by
// their letter, so C:\a stays /Volumes/C/a). nullopt: UNC, \\?\, drive-relative or relative,
// ".", "..", ':' or control characters, or outside every share. The share match is P1's
// share_guest_path: the longest matching share root, without case.
inline std::optional<std::string> windows_to_guest(const std::vector<Share>& shares, const std::wstring& win) {
    if (win.size() < 3 || win[1] != L':' || (win[2] != L'\\' && win[2] != L'/')) return std::nullopt;
    wchar_t letter = win[0];
    if (letter >= L'a' && letter <= L'z') letter = static_cast<wchar_t>(letter - L'a' + L'A');
    if (letter < L'A' || letter > L'Z') return std::nullopt;
    const auto parts = guest_paths_detail::segments(win.substr(3), std::wstring(L"\\/"), L'\0');
    if (!parts) return std::nullopt;
    std::wstring normal = std::wstring(1, letter) + L":\\";
    for (size_t i = 0; i < parts->size(); ++i) {
        if (!guest_paths_detail::utf8((*parts)[i])) return std::nullopt;   // lone surrogates
        normal += (i ? L"\\" : L"") + (*parts)[i];
    }
    const std::string home = share_guest_path(shares, std::filesystem::path(normal));
    const std::string prefix = "$HOME/Windows/";
    if (home.compare(0, prefix.size(), prefix) != 0) return std::nullopt;
    return "/Volumes/" + home.substr(prefix.size());
}

// /Volumes/<name>/a, ~/Windows/<name>/a, /Users/wsm/Windows/<name>/a -> <share root>\a. The name
// must be a share's exact name. Anything else -> nullopt.
inline std::optional<std::wstring> guest_to_windows(const std::vector<Share>& shares, const std::string& guest) {
    std::string rest;
    bool matched = false;
    for (const char* prefix : {"/Volumes/", "~/Windows/", "/Users/wsm/Windows/"}) {
        const std::string p(prefix);
        if (guest.compare(0, p.size(), p) == 0) { rest = guest.substr(p.size()); matched = true; break; }
    }
    if (!matched) return std::nullopt;
    const std::string name = rest.substr(0, rest.find('/'));
    const auto share = std::find_if(shares.begin(), shares.end(), [&](const Share& s) { return s.name == name; });
    if (name.empty() || share == shares.end()) return std::nullopt;
    // A backslash in a guest name would become a separator on Windows.
    const auto parts = guest_paths_detail::segments(rest.substr(name.size()), std::string("/"), '\\');
    if (!parts) return std::nullopt;
    std::wstring win = share->root.wstring();
    while (win.size() > 3 && win.back() == L'\\') win.pop_back();
    for (const auto& part : *parts) {
        const auto w = guest_paths_detail::wide(part);
        if (!w) return std::nullopt;
        if (win.back() != L'\\') win += L'\\';
        win += *w;
    }
    return win;
}

} // namespace wsm::runtime
