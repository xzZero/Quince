#pragma once
// P3 L3: an app's CFBundleDocumentTypes as MIME types for the .desktop MimeType= line.
// The plist comes from the guest: every string is checked against valid_mime_type and the result is capped.
#include "wsm/guest_app_path.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace wsm::runtime {

inline constexpr size_t kDocTypesMaxBytes = 256 * 1024;
inline constexpr size_t kDocTypesMaxCount = 64;
// shortcut: /api/settings/file-associations (wsmd_routes_desktop.cpp, built in W7) is not wired; W7 adds the route over these helpers.

inline std::string guest_doc_types_command(const std::string& guest_app_path) {
    return "plutil -extract CFBundleDocumentTypes json -o - " + guest_shell_quote(guest_app_path + "/Contents/Info.plist");
}

// Lower-case RFC 6838 "type/subtype", each side [a-z0-9][a-z0-9!#$&^_.+-]{0,126}.
inline bool valid_mime_type(std::string_view t) {
    const auto slash = t.find('/');
    if (slash == std::string_view::npos) return false;
    for (auto part : {t.substr(0, slash), t.substr(slash + 1)}) {
        if (part.empty() || part.size() > 127) return false;
        for (size_t i = 0; i < part.size(); ++i) {
            const char c = part[i];
            const bool alnum = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
            if (!alnum && (i == 0 || std::string_view("!#$&^_.+-").find(c) == std::string_view::npos)) return false;
        }
    }
    return true;
}

namespace doc_types_detail {

inline const char* uti_mime(std::string_view u) {
    static const std::pair<std::string_view, const char*> table[] = {
        {"public.plain-text", "text/plain"}, {"public.utf8-plain-text", "text/plain"}, {"public.rtf", "text/rtf"},
        {"public.html", "text/html"}, {"public.xml", "application/xml"}, {"public.json", "application/json"},
        {"com.adobe.pdf", "application/pdf"}, {"public.jpeg", "image/jpeg"}, {"public.png", "image/png"},
        {"public.tiff", "image/tiff"}, {"com.compuserve.gif", "image/gif"}, {"public.heic", "image/heic"},
        {"public.svg-image", "image/svg+xml"}, {"public.mpeg-4", "video/mp4"}, {"com.apple.quicktime-movie", "video/quicktime"},
        {"public.mp3", "audio/mpeg"}, {"public.zip-archive", "application/zip"},
        {"public.comma-separated-values-text", "text/csv"}, {"com.microsoft.word.doc", "application/msword"},
        {"org.openxmlformats.wordprocessingml.document", "application/vnd.openxmlformats-officedocument.wordprocessingml.document"},
        {"public.source-code", "text/x-csrc"}, {"public.swift-source", "text/x-swift"},
    };   // com.apple.rtfd is a directory: not listed, so dropped
    for (const auto& [k, v] : table) if (k == u) return v;
    return nullptr;
}

inline bool ext_ok(std::string_view e) {
    if (e.empty() || e.size() > 16) return false;
    for (char c : e)
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '+' || c == '-')) return false;
    return true;
}

inline char lower(char c) { return c >= 'A' && c <= 'Z' ? char(c - 'A' + 'a') : c; }

// globs2 lines "weight:mime:glob[:flags]"; the heaviest "*.<ext>" (case-insensitive) wins.
inline std::string mime_for_extension(std::string_view ext, std::string_view globs2) {
    std::string want = "*.";
    for (char c : ext) want += lower(c);
    std::string best;
    int best_w = -1;
    size_t pos = 0;
    while (pos < globs2.size()) {
        size_t nl = globs2.find('\n', pos);
        if (nl == std::string_view::npos) nl = globs2.size();
        const auto line = globs2.substr(pos, nl - pos);
        pos = nl + 1;
        if (line.empty() || line[0] == '#') continue;
        const auto c1 = line.find(':');
        const auto c2 = c1 == std::string_view::npos ? c1 : line.find(':', c1 + 1);
        if (c2 == std::string_view::npos) continue;
        const auto c3 = line.find(':', c2 + 1);
        std::string glob(line.substr(c2 + 1, c3 == std::string_view::npos ? std::string_view::npos : c3 - c2 - 1));
        for (auto& c : glob) c = lower(c);
        if (glob != want) continue;
        int w = 0;
        for (char c : line.substr(0, c1)) { if (c < '0' || c > '9' || w > 100000) { w = -2; break; } w = w * 10 + (c - '0'); }
        if (w > best_w) { best_w = w; best = std::string(line.substr(c1 + 1, c2 - c1 - 1)); }
    }
    return best;
}

}  // namespace doc_types_detail

inline std::vector<std::string> mime_types_for(const nlohmann::json& doc_types, std::string_view globs2_text) {
    using nlohmann::json;
    std::vector<std::string> out;
    if (!doc_types.is_array()) return out;   // size is capped on the text (mime_types_from_plist_text); no recursive dump here
    const auto add = [&](const std::string& m) {
        // x-scheme-handler/ and x-content/ would make a guest app a candidate for links and media: never claimed
        if (valid_mime_type(m) && m != "application/octet-stream" && m.rfind("inode/", 0) != 0 && m.rfind("x-scheme-handler/", 0) != 0 &&
            m.rfind("x-content/", 0) != 0)
            out.push_back(m);
    };
    const auto strings = [](const json& o, const char* key) {
        std::vector<std::string> v;
        const auto it = o.find(key);
        if (it != o.end() && it->is_array())
            for (const auto& s : *it) if (s.is_string()) v.push_back(s.get<std::string>());
        return v;
    };
    for (const auto& d : doc_types) {
        if (!d.is_object()) continue;
        for (const auto& u : strings(d, "LSItemContentTypes"))
            if (const char* m = doc_types_detail::uti_mime(u)) add(m);
        for (auto e : strings(d, "CFBundleTypeExtensions")) {
            if (!e.empty() && e[0] == '.') e.erase(0, 1);
            if (!doc_types_detail::ext_ok(e)) continue;
            const auto m = doc_types_detail::mime_for_extension(e, globs2_text);
            if (!m.empty()) add(m);
        }
        for (const auto& m : strings(d, "CFBundleTypeMIMETypes")) add(m);
    }
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    if (out.size() > kDocTypesMaxCount) out.resize(kDocTypesMaxCount);
    return out;
}

// Bracket depth of JSON text, ignoring brackets inside strings; false when deeper than max_depth.
inline bool json_depth_ok(std::string_view t, int max_depth) {
    int depth = 0;
    bool in_str = false, esc = false;
    for (char c : t) {
        if (in_str) {   // the escape is handled first: \" stays inside the string, \\" ends it
            if (esc) esc = false;
            else if (c == '\\') esc = true;
            else if (c == '"') in_str = false;
            continue;
        }
        if (c == '"') in_str = true;
        else if (c == '[' || c == '{') { if (++depth > max_depth) return false; }
        else if (c == ']' || c == '}') --depth;
    }
    return true;
}

// The guest's plutil output as text; anything over the cap, deeper than 16 levels or not JSON gives {}.
// The depth is checked before parsing: the parser's tree and its walkers must never see a hostile depth.
inline std::vector<std::string> mime_types_from_plist_text(std::string_view text, std::string_view globs2_text) {
    if (text.size() > kDocTypesMaxBytes || !json_depth_ok(text, 16)) return {};
    return mime_types_for(nlohmann::json::parse(text.begin(), text.end(), nullptr, false), globs2_text);
}

}  // namespace wsm::runtime
