#pragma once
#include "wsm/paths.hpp"
#include "wsm/product.hpp"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <sstream>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace wsm::runtime {
// Legacy installations use reims-ctl's shared registry. New installations get a registry
// under their own root, persisted by the directory so it survives the VM being created.
inline bool should_isolate_reims_registry(const std::filesystem::path& root) {
    std::error_code ec;
    const auto registry = root / "runtime" / "config" / "reims-ctl";
    if (std::filesystem::is_directory(registry, ec)) return true;
    ec.clear();
    return !std::filesystem::exists(root / "runtime" / "reims-ctl" / "vms" / wsm::product::kVmName / "vm.toml", ec) && !ec;
}

// P4 R1: reims-ctl's registry file, as reims-ctl finds it: $REIMS_CTL_CONFIG_DIR when absolute
// (quinced sets it for new installs), else $XDG_CONFIG_HOME/reims-ctl; then vms.toml.
inline std::filesystem::path reims_registry_file() {
    if (const char* d = std::getenv("REIMS_CTL_CONFIG_DIR"); d && std::filesystem::path(d).is_absolute())
        return std::filesystem::path(d) / "vms.toml";
    const auto cfg = wsm::core::xdg_dir("XDG_CONFIG_HOME", ".config");
    return cfg.empty() ? cfg : cfg / "reims-ctl" / "vms.toml";
}

// The (name, dir) of each [[vm]] table of a registry's text; registry_vms reads the file (empty when missing).
// shortcut: a TOML basic string's escapes (\" or \\ in a path) are not decoded; upgrade if reims-ctl writes them.
inline std::vector<std::pair<std::string, std::filesystem::path>> registry_vms_text(const std::string& text) {
    std::vector<std::pair<std::string, std::filesystem::path>> out;
    std::istringstream in(text);
    std::string name, dir;
    const auto flush = [&] { if (!name.empty() && !dir.empty()) out.emplace_back(name, dir); name.clear(); dir.clear(); };
    const auto value = [](const std::string& line) {   // "key = 'x'" or "key = \"x\"" -> x
        const auto eq = line.find('=');
        const auto a = line.find_first_of("'\"", eq == std::string::npos ? line.size() : eq);
        const auto b = a == std::string::npos ? a : line.find(line[a], a + 1);
        return b == std::string::npos ? std::string() : line.substr(a + 1, b - a - 1);
    };
    for (std::string line; std::getline(in, line);) {
        const auto s = line.find_first_not_of(" \t");
        if (s == std::string::npos) continue;
        line.erase(0, s);
        if (line.rfind("[[vm]]", 0) == 0) flush();
        else if (line.rfind("name", 0) == 0 && line.find_first_not_of(" \t", 4) == line.find('=')) name = value(line);
        else if (line.rfind("dir", 0) == 0 && line.find_first_not_of(" \t", 3) == line.find('=')) dir = value(line);
    }
    flush();
    return out;
}
inline std::vector<std::pair<std::string, std::filesystem::path>> registry_vms(const std::filesystem::path& file) {
    std::ifstream in(file);
    return registry_vms_text(std::string(std::istreambuf_iterator<char>(in), {}));
}
}
