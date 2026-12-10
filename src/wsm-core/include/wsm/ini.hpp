#pragma once
// Minimal INI reader for .wsmacconfig: "[section]", "key = value", "#" or ";" comment lines.
// Values are kept as raw trimmed strings under "section.key" (no section: "key"); the last
// duplicate wins. Bad lines never fail the parse, they produce a warning.
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace wsm::core {

struct IniFile {
    std::map<std::string, std::string> values;
    std::vector<std::string> warnings;
};

inline std::string_view ini_trim(std::string_view s) {
    const auto first = s.find_first_not_of(" \t\r");
    if (first == std::string_view::npos) return {};
    return s.substr(first, s.find_last_not_of(" \t\r") - first + 1);
}

inline IniFile parse_ini(std::string_view text) {
    if (text.substr(0, 3) == "\xEF\xBB\xBF") text.remove_prefix(3);
    IniFile ini;
    std::string section;
    size_t number = 0;
    while (!text.empty()) {
        const auto eol = text.find('\n');
        const auto line = ini_trim(text.substr(0, eol));
        text = eol == std::string_view::npos ? std::string_view{} : text.substr(eol + 1);
        ++number;
        const auto where = "line " + std::to_string(number) + ": ";
        if (line.empty() || line[0] == '#' || line[0] == ';') continue;
        if (line[0] == '[') {
            if (line.back() != ']' || line.size() < 3) { ini.warnings.push_back(where + "bad section header"); continue; }
            section = std::string(ini_trim(line.substr(1, line.size() - 2)));
            continue;
        }
        const auto eq = line.find('=');
        const auto key = eq == std::string_view::npos ? std::string_view{} : ini_trim(line.substr(0, eq));
        if (key.empty()) { ini.warnings.push_back(where + "expected key = value"); continue; }
        ini.values[section.empty() ? std::string(key) : section + "." + std::string(key)] =
            std::string(ini_trim(line.substr(eq + 1)));
    }
    return ini;
}

} // namespace wsm::core
