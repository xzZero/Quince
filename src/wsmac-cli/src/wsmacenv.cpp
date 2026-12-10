#include "wsmac/cli.hpp"

#include "wsm/guest_paths.hpp"

namespace wsmac {

std::vector<std::pair<std::string, std::string>> wsmacenv_vars(
    const std::wstring& wsmacenv, const std::function<std::optional<std::wstring>(const std::wstring&)>& lookup,
    const std::vector<wsm::runtime::Share>& shares, std::ostream& warn) {
    std::vector<std::pair<std::string, std::string>> env;
    size_t at = 0;
    while (at <= wsmacenv.size()) {
        size_t end = wsmacenv.find(L':', at);
        if (end == std::wstring::npos) end = wsmacenv.size();
        const std::wstring item = wsmacenv.substr(at, end - at);
        at = end + 1;
        if (item.empty()) continue;

        const size_t slash = item.find(L'/');
        const std::wstring name = item.substr(0, slash);
        const std::wstring flags = slash == std::wstring::npos ? L"" : item.substr(slash + 1);
        const std::string name8 = to_utf8(name);
        bool valid = !name.empty() && !(name[0] >= L'0' && name[0] <= L'9');
        for (wchar_t c : name)
            valid = valid && ((c >= L'A' && c <= L'Z') || (c >= L'a' && c <= L'z') || (c >= L'0' && c <= L'9') || c == L'_');
        const bool p = flags.find(L'p') != std::wstring::npos, l = flags.find(L'l') != std::wstring::npos;
        if (!valid || flags.find_first_not_of(L"plu" L"w") != std::wstring::npos || (p && l)) {
            warn << "wsmac: WSMACENV: skipping " << to_utf8(item) << " (invalid name or flags)\n";
            continue;
        }
        if (flags.find(L'w') != std::wstring::npos) continue;   // guest-to-Windows only: nothing to send
        const auto value = lookup(name);
        if (!value) continue;

        std::string out;
        bool mapped = true;
        if (p) {
            const auto g = wsm::runtime::windows_to_guest(shares, *value);
            mapped = g.has_value();
            if (g) out = *g;
        } else if (l) {
            size_t from = 0;
            while (mapped && from <= value->size()) {
                size_t semi = value->find(L';', from);
                if (semi == std::wstring::npos) semi = value->size();
                const std::wstring part = value->substr(from, semi - from);
                from = semi + 1;
                if (part.empty()) continue;
                const auto g = wsm::runtime::windows_to_guest(shares, part);
                mapped = g.has_value();
                if (g) out += (out.empty() ? "" : ":") + *g;
            }
        } else {
            out = to_utf8(*value);
        }
        if (!mapped) {
            warn << "wsmac: WSMACENV: skipping " << name8 << " (not inside a share)\n";
            continue;
        }
        env.emplace_back(name8, out);
    }
    return env;
}

} // namespace wsmac
