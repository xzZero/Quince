#include "wsm/icon_png.hpp"

#include "wsm/app_registry.hpp"
#include "wsm/guest_app_path.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <zlib.h>

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <system_error>

namespace fs = std::filesystem;

namespace wsm::runtime {
namespace {
const std::string_view kSig("\x89PNG\r\n\x1a\n", 8);

uint32_t rd32(std::string_view s, size_t at) {
    uint32_t v = 0;
    for (int i = 0; i < 4; ++i) v = v << 8 | static_cast<uint8_t>(s[at + i]);
    return v;
}
void put32(std::string& s, uint32_t v) { for (int i = 3; i >= 0; --i) s += static_cast<char>((v >> (8 * i)) & 0xFF); }
void put_chunk(std::string& out, const char* type, std::string_view data) {
    put32(out, static_cast<uint32_t>(data.size()));
    const size_t start = out.size();
    out.append(type, 4);
    out.append(data);
    put32(out, static_cast<uint32_t>(crc32(0, reinterpret_cast<const Bytef*>(out.data() + start), static_cast<uInt>(out.size() - start))));
}

// Inflates z into exactly `want` bytes; the buffer holds want + 1 so one extra byte shows an overrun.
std::optional<std::string> inflate_exact(std::string_view z, size_t want) {
    std::string out(want + 1, '\0');
    z_stream s{};
    if (inflateInit(&s) != Z_OK) return std::nullopt;
    s.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(z.data()));
    s.avail_in = static_cast<uInt>(z.size());
    s.next_out = reinterpret_cast<Bytef*>(out.data());
    s.avail_out = static_cast<uInt>(out.size());
    const int rc = inflate(&s, Z_FINISH);
    const size_t total = s.total_out;
    const bool whole = s.avail_in == 0;
    inflateEnd(&s);
    if (rc != Z_STREAM_END || total != want || !whole) return std::nullopt;
    out.resize(want);
    return out;
}

// The checked pieces of a PNG: the IHDR size and the one IDAT run.
struct Parsed { uint32_t size = 0; int channels = 0; std::string idat; };

std::optional<Parsed> parse_png(std::string_view png) {
    if (png.size() > kIconPngMax || png.size() < kSig.size() + 12 || png.substr(0, 8) != kSig) return std::nullopt;
    Parsed p;
    size_t at = 8;
    bool first = true, idat_open = false, idat_done = false;
    while (at + 12 <= png.size()) {
        const uint32_t len = rd32(png, at);
        if (len > png.size() - at - 12) return std::nullopt;
        const std::string_view type = png.substr(at + 4, 4), data = png.substr(at + 8, len);
        uLong crc = crc32(0, reinterpret_cast<const Bytef*>(type.data()), 4);
        crc = crc32(crc, reinterpret_cast<const Bytef*>(data.data()), static_cast<uInt>(len));
        if (static_cast<uint32_t>(crc) != rd32(png, at + 8 + len)) return std::nullopt;
        at += 12 + len;
        if (first) {
            if (type != "IHDR" || len != 13) return std::nullopt;
            const uint32_t w = rd32(data, 0), h = rd32(data, 4);
            const uint8_t depth = data[8], ct = data[9];
            if (w != h || w == 0 || w > 1024 || depth != 8 || (ct != 2 && ct != 6) || data[10] != 0 || data[11] != 0 || data[12] != 0)
                return std::nullopt;
            p.size = w;
            p.channels = ct == 6 ? 4 : 3;
            first = false;
            continue;
        }
        if (type == "IHDR") return std::nullopt;
        if (type == "IDAT") {
            if (idat_done) return std::nullopt;   // IDATs must be contiguous
            idat_open = true;
            p.idat.append(data);
            continue;
        }
        if (idat_open) { idat_open = false; idat_done = true; }
        if (type == "IEND") {
            if (len != 0 || at != png.size() || p.idat.empty()) return std::nullopt;
            return p;
        }
        const bool critical = !(type[0] & 0x20);
        if (critical && type != "PLTE") return std::nullopt;   // unknown critical chunk
    }
    return std::nullopt;   // no IEND
}

int b64val(char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    return c == '+' ? 62 : c == '/' ? 63 : -1;
}
std::optional<std::string> b64decode(std::string_view s) {
    while (!s.empty() && (s.back() == '\r' || s.back() == ' ')) s.remove_suffix(1);
    if (s.empty() || s.size() % 4 != 0) return std::nullopt;
    std::string out;
    for (size_t i = 0; i < s.size(); i += 4) {
        const bool last = i + 4 == s.size();
        const int pad = last ? (s[i + 3] == '=') + (s[i + 2] == '=' && s[i + 3] == '=') : 0;
        uint32_t v = 0;
        for (int k = 0; k < 4; ++k) {
            const int x = k >= 4 - pad ? 0 : b64val(s[i + k]);
            if (x < 0) return std::nullopt;
            v = v << 6 | static_cast<uint32_t>(x);
        }
        out += static_cast<char>(v >> 16);
        if (pad < 2) out += static_cast<char>(v >> 8 & 0xFF);
        if (pad < 1) out += static_cast<char>(v & 0xFF);
        if (out.size() > kIconPngMax) return std::nullopt;
    }
    return out;
}

std::string read_file(const fs::path& p, size_t cap) {
    std::ifstream f(p, std::ios::binary);
    std::string s(cap + 1, '\0');
    f.read(s.data(), static_cast<std::streamsize>(s.size()));
    s.resize(static_cast<size_t>(f.gcount()));
    return s;
}

fs::path icon_file(const fs::path& dir, int size, const std::string& id) {
    return dir / (std::to_string(size) + "x" + std::to_string(size)) / "apps" / ("quince." + id + ".png");
}
void touch_dir(const fs::path& dir) { std::error_code ec; fs::last_write_time(dir, fs::file_time_type::clock::now(), ec); }

// <data>/quince/icons/<id>.png (and <id>.fallback, the marker) for icons hicolor cannot show; icons_dir is <data>/icons/hicolor.
fs::path custom_dir(const fs::path& icons_dir) { return icons_dir.parent_path().parent_path() / "quince" / "icons"; }
bool unlink_regular(const fs::path& f) {
    struct stat st{};
    return ::lstat(f.c_str(), &st) == 0 && S_ISREG(st.st_mode) && ::unlink(f.c_str()) == 0;
}
bool write_part_rename(const fs::path& dest, const std::string& bytes) {
    std::string tmpl = (dest.parent_path() / ("." + dest.filename().string() + ".XXXXXX")).string();   // unique per write
    const int fd = ::mkostemp(tmpl.data(), O_CLOEXEC);   // never inherited by a child spawned meanwhile
    if (fd < 0) return false;
    ::fchmod(fd, 0644);
    bool ok = true;
    for (size_t done = 0; ok && done < bytes.size();) {
        const ssize_t n = ::write(fd, bytes.data() + done, bytes.size() - done);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) ok = false; else done += static_cast<size_t>(n);
    }
    ::close(fd);
    if (!ok || ::rename(tmpl.c_str(), dest.c_str()) != 0) { ::unlink(tmpl.c_str()); return false; }
    return true;
}
}

std::optional<std::string> clean_icon_png(std::string_view png, int size) {
    if (size < 1) return std::nullopt;
    const auto p = parse_png(png);
    if (!p || p->size != static_cast<uint32_t>(size)) return std::nullopt;
    const size_t row = 1 + static_cast<size_t>(size) * p->channels;
    const auto raw = inflate_exact(p->idat, row * size);
    if (!raw) return std::nullopt;
    for (size_t y = 0; y < static_cast<size_t>(size); ++y)
        if (static_cast<uint8_t>((*raw)[y * row]) > 4) return std::nullopt;
    uLongf n = compressBound(static_cast<uLong>(raw->size()));
    std::string z(n, '\0');
    if (compress2(reinterpret_cast<Bytef*>(z.data()), &n, reinterpret_cast<const Bytef*>(raw->data()), static_cast<uLong>(raw->size()), 9) != Z_OK)
        return std::nullopt;
    z.resize(n);
    std::string hdr;
    put32(hdr, static_cast<uint32_t>(size));
    put32(hdr, static_cast<uint32_t>(size));
    hdr += std::string{8, static_cast<char>(p->channels == 4 ? 6 : 2), 0, 0, 0};
    std::string out(kSig);
    put_chunk(out, "IHDR", hdr);
    put_chunk(out, "IDAT", z);
    put_chunk(out, "IEND", {});
    return out;
}

std::string guest_icon_command(const std::string& guest_app_path) {
    return "app=" + guest_shell_quote(guest_app_path) +
           "; f=$(/usr/bin/defaults read \"$app/Contents/Info\" CFBundleIconFile 2>/dev/null); [ -n \"$f\" ] || exit 0;"
           " case \"$f\" in *.icns) ;; *) f=\"$f.icns\";; esac; d=$(/usr/bin/mktemp -d) || exit 0;"
           " for s in 16 32 48 64 128 256 512; do /usr/bin/sips -s format png -z $s $s \"$app/Contents/Resources/$f\""
           " --out \"$d/$s.png\" >/dev/null 2>&1 && { printf '%s ' $s; /usr/bin/base64 < \"$d/$s.png\" | /usr/bin/tr -d '\\n'; echo; }; done;"
           " /bin/rm -rf \"$d\"";
}

std::map<int, std::string> parse_icon_lines(std::string_view out) {
    std::map<int, std::string> m;
    while (!out.empty()) {
        const size_t nl = out.find('\n');
        std::string_view line = out.substr(0, nl);
        out = nl == std::string_view::npos ? std::string_view{} : out.substr(nl + 1);
        const size_t sp = line.find(' ');
        if (sp == std::string_view::npos || sp == 0 || sp > 3) continue;
        int size = 0;
        for (char c : line.substr(0, sp)) { if (c < '0' || c > '9') { size = -1; break; } size = size * 10 + (c - '0'); }
        if (std::find(std::begin(kIconSizes), std::end(kIconSizes), size) == std::end(kIconSizes)) continue;
        const auto b = line.substr(sp + 1);
        if (b.size() > kIconPngMax / 3 * 4 + 8) continue;
        if (auto d = b64decode(b)) m[size] = std::move(*d);
    }
    return m;
}

void install_app_icons(const fs::path& icons_dir, const std::string& bundle_id, const std::map<int, std::string>& pngs) {
    if (!valid_desktop_bundle_id(bundle_id) || icons_dir.empty()) return;
    bool changed = false, any = false;
    for (const auto& [size, png] : pngs) {
        const auto clean = clean_icon_png(png, size);
        if (!clean) continue;
        any = true;
        const fs::path dest = icon_file(icons_dir, size, bundle_id);
        struct stat st{};
        if (::lstat(dest.c_str(), &st) == 0 && S_ISREG(st.st_mode) && static_cast<size_t>(st.st_size) == clean->size() &&
            read_file(dest, clean->size()) == *clean)
            continue;
        std::error_code ec;
        fs::create_directories(dest.parent_path(), ec);
        changed = write_part_rename(dest, *clean) || changed;
    }
    if (any) { unlink_regular(custom_icon_file(icons_dir, bundle_id)); unlink_regular(custom_dir(icons_dir) / (bundle_id + ".fallback")); }   // a real icon replaces a fallback
    if (changed) touch_dir(icons_dir);
}

fs::path custom_icon_file(const fs::path& icons_dir, const std::string& bundle_id) {
    if (!valid_desktop_bundle_id(bundle_id) || icons_dir.empty()) return {};
    return custom_dir(icons_dir) / (bundle_id + ".png");
}

bool app_icon_is_fallback(const fs::path& icons_dir, const std::string& bundle_id) {
    if (!valid_desktop_bundle_id(bundle_id) || icons_dir.empty()) return false;
    struct stat st{};
    return ::lstat((custom_dir(icons_dir) / (bundle_id + ".fallback")).c_str(), &st) == 0 && S_ISREG(st.st_mode);
}

void install_fallback_icon(const fs::path& icons_dir, const std::string& bundle_id, const std::map<int, std::string>& pngs) {
    if (!valid_desktop_bundle_id(bundle_id) || icons_dir.empty() || pngs.size() != 1) return;
    const auto& [size, png] = *pngs.begin();
    const auto clean = clean_icon_png(png, size);
    if (!clean) return;
    std::error_code ec;
    fs::create_directories(custom_dir(icons_dir), ec);
    if (std::find(std::begin(kIconSizes), std::end(kIconSizes), size) != std::end(kIconSizes)) {
        install_app_icons(icons_dir, bundle_id, pngs);
        unlink_regular(custom_icon_file(icons_dir, bundle_id));
    } else if (!write_part_rename(custom_icon_file(icons_dir, bundle_id), *clean)) {
        return;
    }
    write_part_rename(custom_dir(icons_dir) / (bundle_id + ".fallback"), "");
}

void remove_app_icons(const fs::path& icons_dir, const std::string& bundle_id) {
    if (!valid_desktop_bundle_id(bundle_id) || icons_dir.empty()) return;
    bool changed = false;
    std::error_code ec;
    for (fs::directory_iterator it(icons_dir, ec), end; !ec && it != end; it.increment(ec)) {
        const fs::path f = it->path() / "apps" / ("quince." + bundle_id + ".png");
        struct stat st{};
        if (::lstat(f.c_str(), &st) == 0 && S_ISREG(st.st_mode) && ::unlink(f.c_str()) == 0) changed = true;
    }
    unlink_regular(custom_icon_file(icons_dir, bundle_id)); unlink_regular(custom_dir(icons_dir) / (bundle_id + ".fallback"));
    if (changed) touch_dir(icons_dir);
}

bool app_icons_installed(const fs::path& icons_dir, const std::string& bundle_id) {
    if (!valid_desktop_bundle_id(bundle_id) || icons_dir.empty()) return false;
    struct stat cst{};
    if (::lstat(custom_icon_file(icons_dir, bundle_id).c_str(), &cst) == 0 && S_ISREG(cst.st_mode)) return true;
    std::error_code ec;
    for (fs::directory_iterator it(icons_dir, ec), end; !ec && it != end; it.increment(ec)) {
        struct stat st{};
        const fs::path f = it->path() / "apps" / ("quince." + bundle_id + ".png");
        if (::lstat(f.c_str(), &st) == 0 && S_ISREG(st.st_mode)) return true;
    }
    return false;
}

std::map<int, std::string> fallback_app_icon(const std::string& root, const std::string& bundle_id) {
    const std::string file = app_icon_file(root, bundle_id, ".png");
    if (file.empty()) return {};
    const std::string png = read_file(file, 8u << 20);
    if (png.size() > (8u << 20) || png.size() < 24) return {};
    // The IHDR size picks the hicolor directory; parse_png in clean_icon_png re-checks everything.
    const int size = static_cast<int>(rd32(png, 16));
    if (size < 1 || size > 1024) return {};
    // shortcut: parse_png caps the input at kIconPngMax, so a PNG over 1 MiB is dropped here, not just over 8 MiB.
    if (auto c = clean_icon_png(png, size)) return {{size, std::move(*c)}};
    return {};
}

} // namespace wsm::runtime
