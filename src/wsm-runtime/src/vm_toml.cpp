#include "wsm/vm_toml.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <fstream>

namespace fs = std::filesystem;

namespace wsm::runtime {
namespace {

std::string trim(std::string s) {
    s.erase(0, s.find_first_not_of(" \t\r"));
    s.erase(s.find_last_not_of(" \t\r") + 1);
    return s;
}

std::string unquote(std::string v) {
    if (v.size() >= 2 && (v.front() == '"' || v.front() == '\'') && v.back() == v.front()) return v.substr(1, v.size() - 2);
    return v;
}

std::string lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

// "8192M", "8G", "8192" (MiB); 0 when unparsable.
uint64_t parse_mib(const std::string& v) {
    char* end = nullptr;
    const unsigned long long n = std::strtoull(v.c_str(), &end, 10);
    if (end == v.c_str()) return 0;
    const std::string unit = lower(trim(end));
    if (unit.empty() || unit == "m" || unit == "mib") return n;
    if (unit == "g" || unit == "gib") return n * 1024;
    return 0;
}

// The strings of a TOML array starting at text[0] == '[', reading further lines from in until its
// ']'. Basic strings ("...", with \\ \" \n \t escapes) and literal strings ('...'); # comments.
std::vector<std::string> string_array(std::string text, std::istream& in) {
    std::vector<std::string> out;
    for (size_t i = 1;; ++i) {
        if (i >= text.size()) {
            if (!std::getline(in, text)) return out;
            i = static_cast<size_t>(-1);
            continue;
        }
        const char c = text[i];
        if (c == ']') return out;
        if (c == '#') { i = text.size() - 1; continue; }
        if (c != '"' && c != '\'') continue;
        std::string v;
        for (++i; i < text.size() && text[i] != c; ++i) {
            if (c == '"' && text[i] == '\\' && i + 1 < text.size()) {
                const char e = text[++i];
                v += e == 'n' ? '\n' : e == 't' ? '\t' : e;
            } else {
                v += text[i];
            }
        }
        out.push_back(v);
    }
}

} // namespace

std::optional<VmToml> read_vm_toml(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    if (!in) return std::nullopt;
    VmToml t;
    std::string section;
    for (std::string line; std::getline(in, line);) {
        line = trim(line);
        if (line.empty() || line[0] == '#') continue;
        if (line[0] == '[') { section = line; continue; }
        const auto eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string key = trim(line.substr(0, eq));
        const std::string raw = trim(line.substr(eq + 1));
        const std::string val = unquote(raw);
        if (section.empty()) {
            if (key == "cpus") { const long v = std::atol(val.c_str()); if (v > 0 && v <= 64) t.cpus = static_cast<int>(v); }
            else if (key == "memory_mib" || key == "memory") { const uint64_t m = parse_mib(val); if (m >= 1024) t.memory_mib = m; }
            else if (key == "macos") t.macos = val;
            else if (key == "graphics") t.graphics = val;
            else if (key == "extra_args" && !raw.empty() && raw[0] == '[') t.extra_args = string_array(raw, in);
        } else if (section == "[network]" && key == "ssh_port") {
            const long v = std::atol(val.c_str());
            if (v > 0 && v < 65536) t.ssh_port = static_cast<int>(v);
        } else if (section == "[network]" && key == "mac") {
            t.mac = val;
        } else if (section == "[gpu]" && key == "select") {
            t.gpu = val;
        }
    }
    return t;
}

std::optional<fs::path> pick_installer(const std::vector<fs::path>& images, std::string_view macos_slug) {
    if (macos_slug.empty()) return std::nullopt;
    const std::string needle = "-" + lower(std::string(macos_slug)) + "-";
    std::optional<fs::path> best;
    fs::file_time_type best_time{};
    for (const auto& p : images) {
        if (lower(p.filename().string()).find(needle) == std::string::npos) continue;
        std::error_code ec;
        const auto t = fs::last_write_time(p, ec);
        if (ec) continue;
        if (!best || t > best_time) { best = p; best_time = t; }
    }
    return best;
}

std::optional<uint64_t> qcow2_virtual_size(const fs::path& file) {
    // Shares read and write with the running QEMU, which keeps the image open.
    std::ifstream f(file, std::ios::binary);
    unsigned char h[32] = {};
    if (!f.read(reinterpret_cast<char*>(h), sizeof(h))) return std::nullopt;
    if (h[0] != 'Q' || h[1] != 'F' || h[2] != 'I' || h[3] != 0xfb) return std::nullopt;
    uint64_t size = 0;
    for (int i = 24; i < 32; ++i) size = size << 8 | h[i];
    return size;
}

} // namespace wsm::runtime
