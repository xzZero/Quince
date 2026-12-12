#include "wsm/uri_list.hpp"

namespace wsm::runtime {

std::vector<std::string> parse_uri_list(std::string_view text) {
    std::vector<std::string> out;
    if (text.size() > 64 * 1024) return out;
    const auto hex = [](char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; };
    for (size_t pos = 0; pos < text.size() && out.size() < 64;) {
        size_t nl = text.find('\n', pos);
        if (nl == std::string_view::npos) nl = text.size();
        std::string_view line = text.substr(pos, nl - pos);
        pos = nl + 1;
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        if (line.empty() || line[0] == '#' || line.substr(0, 7) != "file://") continue;
        line.remove_prefix(7);
        const size_t slash = line.find('/');
        if (slash == std::string_view::npos || !(slash == 0 || line.substr(0, slash) == "localhost")) continue;
        line.remove_prefix(slash);
        std::string path;
        bool ok = true;
        for (size_t i = 0; ok && i < line.size(); ++i) {
            const char c = line[i];
            if (c == '?' || c == '#') ok = false;
            else if (c != '%') path += c;
            else if (i + 2 < line.size() && hex(line[i + 1]) >= 0 && hex(line[i + 2]) >= 0) {
                path += static_cast<char>(hex(line[i + 1]) * 16 + hex(line[i + 2]));
                i += 2;
            } else ok = false;
        }
        if (ok && path.find('\0') == std::string::npos) out.push_back(std::move(path));
    }
    return out;
}

} // namespace wsm::runtime
