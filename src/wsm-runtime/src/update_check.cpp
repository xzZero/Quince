#include "wsm/update_check.hpp"

#include <algorithm>
#include <vector>

namespace wsm::runtime {

namespace {

bool all_digits(std::string_view s) {
    return !s.empty() && std::all_of(s.begin(), s.end(), [](char c) { return c >= '0' && c <= '9'; });
}

struct Version {
    std::vector<std::string_view> core;   // 3 numeric parts
    std::vector<std::string_view> pre;    // dot-separated identifiers; empty = a release
};

std::vector<std::string_view> split_dots(std::string_view s) {
    std::vector<std::string_view> out;
    for (size_t b = 0;;) {
        const auto d = s.find('.', b);
        out.push_back(s.substr(b, d == std::string_view::npos ? std::string_view::npos : d - b));
        if (d == std::string_view::npos) return out;
        b = d + 1;
    }
}

std::optional<Version> parse(std::string_view v) {
    if (v.empty() || v.size() > 64) return std::nullopt;
    Version out;
    const auto dash = v.find('-');
    out.core = split_dots(v.substr(0, dash));
    if (out.core.size() != 3 || !std::all_of(out.core.begin(), out.core.end(), [](auto p) { return all_digits(p) && p.size() <= 9; }))
        return std::nullopt;
    if (dash != std::string_view::npos) {
        out.pre = split_dots(v.substr(dash + 1));
        for (auto id : out.pre)
            if (id.empty() || !std::all_of(id.begin(), id.end(), [](char c) {
                    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '-';
                }))
                return std::nullopt;
    }
    return out;
}

// Numbers of at most 9 digits: compare by length after dropping leading zeros, then lexically.
int cmp_num(std::string_view a, std::string_view b) {
    while (a.size() > 1 && a[0] == '0') a.remove_prefix(1);
    while (b.size() > 1 && b[0] == '0') b.remove_prefix(1);
    if (a.size() != b.size()) return a.size() < b.size() ? -1 : 1;
    return a.compare(b) < 0 ? -1 : a.compare(b) > 0 ? 1 : 0;
}

} // namespace

bool is_valid_version(std::string_view v) { return parse(v).has_value(); }

int compare_versions(std::string_view a, std::string_view b) {
    const auto va = parse(a), vb = parse(b);
    if (!va || !vb) return va ? 1 : vb ? -1 : 0;
    for (size_t i = 0; i < 3; ++i)
        if (const int c = cmp_num(va->core[i], vb->core[i])) return c;
    // A release outranks any of its pre-releases.
    if (va->pre.empty() || vb->pre.empty()) return va->pre.empty() == vb->pre.empty() ? 0 : va->pre.empty() ? 1 : -1;
    for (size_t i = 0; i < std::min(va->pre.size(), vb->pre.size()); ++i) {
        const auto x = va->pre[i], y = vb->pre[i];
        const bool nx = all_digits(x), ny = all_digits(y);
        int c;
        if (nx && ny) c = cmp_num(x, y);
        else if (nx != ny) c = nx ? -1 : 1;   // numeric identifiers rank below alphanumeric ones
        else c = x.compare(y) < 0 ? -1 : x.compare(y) > 0 ? 1 : 0;
        if (c) return c;
    }
    return va->pre.size() == vb->pre.size() ? 0 : va->pre.size() < vb->pre.size() ? -1 : 1;
}

std::optional<UpdateInfo> pick_update(const nlohmann::json& releases, std::string_view current, bool prerelease) {
    if (!releases.is_array()) return std::nullopt;
    std::optional<UpdateInfo> best;
    for (const auto& r : releases) {
        if (!r.is_object()) continue;
        // A flag that is present but not a boolean counts as set: such a release is skipped.
        const auto flag = [&r](const char* k) { const auto it = r.find(k); return it != r.end() && (!it->is_boolean() || it->get<bool>()); };
        if (flag("draft") || (!prerelease && flag("prerelease"))) continue;
        const auto tag = r.find("tag_name");
        if (tag == r.end() || !tag->is_string()) continue;
        const auto& t = tag->get_ref<const std::string&>();
        if (t.size() < 2 || t[0] != 'v' || !is_valid_version(std::string_view(t).substr(1))) continue;
        const std::string ver = t.substr(1);
        if (!prerelease && !parse(ver)->pre.empty()) continue;   // stable: no -rc/-beta, whatever GitHub's flag says
        if (compare_versions(ver, current) <= 0 || (best && compare_versions(ver, best->version) <= 0)) continue;
        UpdateInfo u{ver, false, "https://github.com/xzZero/Quince/releases/tag/v" + ver};
        if (const auto a = r.find("assets"); a != r.end() && a->is_array())
            for (const auto& asset : *a)
                if (asset.is_object() && asset.contains("name") && asset["name"] == "SHA256SUMS-" + ver + ".txt.asc") u.is_signed = true;
        best = std::move(u);
    }
    return best;
}

std::string asset_url(std::string_view version, std::string_view file) {
    return "https://github.com/xzZero/Quince/releases/download/v" + std::string(version) + "/" + std::string(file);
}

} // namespace wsm::runtime
