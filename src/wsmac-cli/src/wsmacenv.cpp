#include "wsmac/cli.hpp"

namespace wsmac {

std::vector<std::pair<std::string, std::string>> quinceenv_vars(
    const std::string& spec, const std::function<std::optional<std::string>(const std::string&)>& lookup,
    const std::vector<wsm::runtime::Share>& shares, std::ostream& warn) {
    std::vector<std::pair<std::string, std::string>> env;
    size_t at = 0;
    while (at <= spec.size()) {
        size_t end = spec.find(':', at);
        if (end == std::string::npos) end = spec.size();
        const std::string item = spec.substr(at, end - at);
        at = end + 1;
        if (item.empty()) continue;

        const size_t slash = item.find('/');
        const std::string name = item.substr(0, slash);
        const std::string flags = slash == std::string::npos ? "" : item.substr(slash + 1);
        bool valid = !name.empty() && !(name[0] >= '0' && name[0] <= '9');
        for (char c : name)
            valid = valid && ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_');
        const bool p = flags.find('p') != std::string::npos, l = flags.find('l') != std::string::npos;
        if (!valid || flags.find_first_not_of("pluw") != std::string::npos || (p && l)) {
            warn << "quince: QUINCEENV: skipping " << item << " (invalid name or flags)\n";
            continue;
        }
        if (flags.find('w') != std::string::npos) continue;   // guest-to-host only: nothing to send
        const auto value = lookup(name);
        if (!value) continue;

        std::string out;
        bool mapped = true;
        if (p) {
            const auto g = map_host_path(*value, shares);
            mapped = g.has_value();
            if (g) out = *g;
        } else if (l) {
            size_t from = 0;
            while (mapped && from <= value->size()) {
                size_t colon = value->find(':', from);
                if (colon == std::string::npos) colon = value->size();
                const std::string part = value->substr(from, colon - from);
                from = colon + 1;
                if (part.empty()) continue;
                const auto g = map_host_path(part, shares);
                mapped = g.has_value();
                if (g) out += (out.empty() ? "" : ":") + *g;
            }
        } else {
            out = *value;
        }
        if (!mapped) {
            warn << "quince: QUINCEENV: skipping " << name << " (not an existing path inside a share)\n";
            continue;
        }
        env.emplace_back(name, out);
    }
    return env;
}

} // namespace wsmac
