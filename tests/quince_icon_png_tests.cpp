// P3 L2: guest icons are untrusted. PNGs are built here with zlib; every dir is under $TMPDIR.
#include "wsm/icon_png.hpp"

#include <zlib.h>
#include <unistd.h>

#include <chrono>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <iterator>

#define CHECK(cond) do { \
    if (!(cond)) { \
        std::cerr << "CHECK FAILED at line " << __LINE__ << ": " #cond "\n"; \
        return 1; \
    } \
} while (0)

namespace fs = std::filesystem;
using namespace wsm::runtime;

namespace {
void be32(std::string& s, uint32_t v) { for (int i = 3; i >= 0; --i) s += static_cast<char>((v >> (8 * i)) & 0xFF); }
std::string chunk(const std::string& type, const std::string& data, bool bad_crc = false) {
    std::string c;
    be32(c, static_cast<uint32_t>(data.size()));
    c += type + data;
    uLong crc = crc32(0, reinterpret_cast<const Bytef*>(type.data()), 4);
    crc = crc32(crc, reinterpret_cast<const Bytef*>(data.data()), static_cast<uInt>(data.size()));
    be32(c, static_cast<uint32_t>(crc) ^ (bad_crc ? 1u : 0u));
    return c;
}
std::string deflate_bytes(const std::string& raw) {
    uLongf n = compressBound(static_cast<uLong>(raw.size()));
    std::string out(n, '\0');
    compress2(reinterpret_cast<Bytef*>(out.data()), &n, reinterpret_cast<const Bytef*>(raw.data()), static_cast<uLong>(raw.size()), 6);
    out.resize(n);
    return out;
}
std::string ihdr(int w, int h, int depth = 8, int ct = 6, int interlace = 0) {
    std::string d;
    be32(d, static_cast<uint32_t>(w)); be32(d, static_cast<uint32_t>(h));
    d += static_cast<char>(depth); d += static_cast<char>(ct); d += '\0'; d += '\0'; d += static_cast<char>(interlace);
    return d;
}
std::string pixels(int size) {   // filter 0 rows, a gradient
    std::string raw;
    for (int y = 0; y < size; ++y) { raw += '\0'; for (int x = 0; x < size * 4; ++x) raw += static_cast<char>(x * 3 + y); }
    return raw;
}
const std::string kSig = "\x89PNG\r\n\x1a\n";
std::string make_png(int size, const std::string& raw, const std::string& extra_before_idat = {}, bool bad_crc = false,
                     const std::string& hdr = {}) {
    return kSig + chunk("IHDR", hdr.empty() ? ihdr(size, size) : hdr, bad_crc) + extra_before_idat +
           chunk("IDAT", deflate_bytes(raw)) + chunk("IEND", "");
}
std::string b64(const std::string& s) {
    static const char* t = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string o;
    for (size_t i = 0; i < s.size(); i += 3) {
        uint32_t v = static_cast<uint8_t>(s[i]) << 16 | (i + 1 < s.size() ? static_cast<uint8_t>(s[i + 1]) << 8 : 0) | (i + 2 < s.size() ? static_cast<uint8_t>(s[i + 2]) : 0);
        o += t[v >> 18]; o += t[(v >> 12) & 63]; o += i + 1 < s.size() ? t[(v >> 6) & 63] : '='; o += i + 2 < s.size() ? t[v & 63] : '=';
    }
    return o;
}
std::string slurp(const fs::path& p) { std::ifstream f(p, std::ios::binary); return {std::istreambuf_iterator<char>(f), {}}; }
bool has(const std::string& s, const char* w) { return s.find(w) != std::string::npos; }
size_t files_under(const fs::path& d) { size_t n = 0; for (auto& e : fs::recursive_directory_iterator(d)) n += e.is_regular_file(); return n; }
}

int main() {
    const std::string raw32 = pixels(32);
    const std::string good = make_png(32, raw32, chunk("tEXt", std::string("k\0v", 3)) + chunk("iCCP", "prof"));
    // png_ancillary_dropped: same pixels, no tEXt / iCCP.
    auto clean = clean_icon_png(good, 32);
    CHECK(clean && !has(*clean, "tEXt") && !has(*clean, "iCCP") && has(*clean, "IDAT") && clean->starts_with(kSig));
    CHECK(clean_icon_png(*clean, 32) == clean);   // stable bytes
    {   // the pixels survive: inflate the one IDAT of the result
        const size_t at = clean->find("IDAT");
        uint32_t len = 0;
        for (int i = 0; i < 4; ++i) len = len << 8 | static_cast<uint8_t>((*clean)[at - 4 + i]);
        std::string back(raw32.size() + 1, '\0');
        uLongf n = static_cast<uLongf>(back.size());
        CHECK(uncompress(reinterpret_cast<Bytef*>(back.data()), &n, reinterpret_cast<const Bytef*>(clean->data() + at + 4), len) == Z_OK);
        CHECK(std::string_view(back.data(), n) == raw32);
    }
    // png_size_mismatch, depth 16, interlaced, colour type 3, non-square.
    CHECK(!clean_icon_png(good, 64));
    CHECK(!clean_icon_png(make_png(32, raw32, {}, false, ihdr(32, 32, 16)), 32));
    CHECK(!clean_icon_png(make_png(32, raw32, {}, false, ihdr(32, 32, 8, 6, 1)), 32));
    CHECK(!clean_icon_png(make_png(32, raw32, {}, false, ihdr(32, 32, 8, 3)), 32));
    CHECK(!clean_icon_png(make_png(32, raw32, {}, false, ihdr(32, 16)), 32));
    // RGB (colour type 2) is accepted.
    std::string rgb;
    for (int y = 0; y < 16; ++y) { rgb += '\0'; rgb += std::string(16 * 3, 'x'); }
    CHECK(clean_icon_png(make_png(16, rgb, {}, false, ihdr(16, 16, 8, 2)), 16));
    // png_crc_rejected: a flipped IHDR CRC, and a flipped IDAT CRC.
    CHECK(!clean_icon_png(make_png(32, raw32, {}, true), 32));
    { std::string p = good; p[p.size() - 20] ^= 1; CHECK(!clean_icon_png(p, 32)); }
    // png_bomb_rejected: 10 MB of zeros in a 32x32 IDAT, quickly.
    {
        const auto t0 = std::chrono::steady_clock::now();
        CHECK(!clean_icon_png(make_png(32, std::string(10'000'000, '\0')), 32));
        CHECK(std::chrono::steady_clock::now() - t0 < std::chrono::seconds(1));
    }
    // Too short a stream and a bad filter byte.
    CHECK(!clean_icon_png(make_png(32, raw32.substr(0, raw32.size() - 1)), 32));
    { std::string bad = raw32; bad[0] = 5; CHECK(!clean_icon_png(make_png(32, bad), 32)); }
    // Trailing bytes after IEND, a chunk length past the end, split IDAT runs, 1 MiB + 1, empty.
    CHECK(!clean_icon_png(good + "x", 32));
    { std::string p = good; p[8 + 25 + 1] = '\x7f'; CHECK(!clean_icon_png(p, 32)); }   // the chunk after IHDR claims a huge length
    CHECK(!clean_icon_png(kSig + chunk("IHDR", ihdr(32, 32)) + chunk("IDAT", deflate_bytes(raw32)) + chunk("tEXt", "a") +
                          chunk("IDAT", "") + chunk("IEND", ""), 32));
    CHECK(!clean_icon_png(std::string(kIconPngMax + 1, 'x'), 32));
    CHECK(!clean_icon_png({}, 32));

    // parse_icon_lines keeps only the listed sizes with decodable, small payloads.
    {
        const auto m = parse_icon_lines("16 " + b64(good) + "\n999 " + b64(good) + "\n32 !!\n48 " + b64(std::string(kIconPngMax + 1, 'x')) + "\n");
        CHECK(m.size() == 1 && m.at(16) == good);
    }
    CHECK(guest_icon_command("/Applications/A B.app").find("'/Applications/A B.app'") != std::string::npos);

    const char* tmp = std::getenv("TMPDIR");
    const fs::path base = fs::path(tmp && *tmp ? tmp : ".") / ("quince-icons-" + std::to_string(::getpid()));
    fs::remove_all(base);
    fs::create_directories(base);
    const fs::path icons = base / "icons/hicolor";
    const std::string p16 = make_png(16, pixels(16));
    install_app_icons(icons, "com.x", {{16, p16}, {32, good}, {64, "junk"}});
    CHECK(fs::is_regular_file(icons / "16x16/apps/quince.com.x.png") && fs::is_regular_file(icons / "32x32/apps/quince.com.x.png"));
    CHECK(!fs::exists(icons / "64x64"));
    CHECK(slurp(icons / "32x32/apps/quince.com.x.png") == *clean);
    // Already current: a rerun writes nothing (mtime of the file and of icons_dir stay put).
    {
        const auto old = fs::file_time_type::clock::now() - std::chrono::hours(5);
        fs::last_write_time(icons / "32x32/apps/quince.com.x.png", old);
        fs::last_write_time(icons, old);
        install_app_icons(icons, "com.x", {{16, p16}, {32, good}});
        CHECK(fs::last_write_time(icons / "32x32/apps/quince.com.x.png") == old && fs::last_write_time(icons) == old);
        install_app_icons(icons, "com.x", {{16, make_png(16, std::string(16 * 65, '\0'))}});   // changed: rewritten, icons_dir touched
        CHECK(fs::last_write_time(icons) != old);
    }
    install_app_icons(icons, "../evil", {{16, p16}});
    install_app_icons(icons, "a/b", {{16, p16}});
    CHECK(files_under(icons) == 2);
    remove_app_icons(icons, "com.x");
    CHECK(files_under(icons) == 0);

    // The P1 fallback PNG, cleaned at its own IHDR size.
    {
        const fs::path root = base / "root";
        fs::create_directories(root / "runtime/apps/icons");
        { std::ofstream(root / "runtime/apps/icons/com.y.png", std::ios::binary) << good; }
        const auto fb = fallback_app_icon(root.string(), "com.y");
        CHECK(fb.size() == 1 && fb.at(32) == *clean);
        CHECK(fallback_app_icon(root.string(), "com.none").empty() && fallback_app_icon(root.string(), "../x").empty());
    }
    // L2 review: a fallback of a size hicolor does not list goes to <data>/quince/icons and Icon= names that file.
    {
        const fs::path data = base / "data";
        const fs::path hi = data / "icons/hicolor";
        fs::create_directories(hi);
        const std::string odd = make_png(100, pixels(100));
        install_fallback_icon(hi, "com.odd", {{100, odd}});
        const fs::path own = custom_icon_file(hi, "com.odd");
        CHECK(own == data / "quince/icons/com.odd.png" && fs::is_regular_file(own));
        CHECK(!fs::exists(hi / "100x100") && app_icons_installed(hi, "com.odd") && app_icon_is_fallback(hi, "com.odd"));
        CHECK(slurp(own) == *clean_icon_png(odd, 100));
        // a standard size stays in hicolor, with the marker
        install_fallback_icon(hi, "com.std", {{32, good}});
        CHECK(fs::is_regular_file(hi / "32x32/apps/quince.com.std.png") && !fs::exists(custom_icon_file(hi, "com.std")));
        CHECK(app_icon_is_fallback(hi, "com.std"));
        // the guest's real icon replaces a fallback and clears its marker and file
        install_app_icons(hi, "com.odd", {{32, good}});
        CHECK(!app_icon_is_fallback(hi, "com.odd") && !fs::exists(own) && fs::is_regular_file(hi / "32x32/apps/quince.com.odd.png"));
        install_fallback_icon(hi, "com.odd", {{100, odd}});
        remove_app_icons(hi, "com.odd");
        remove_app_icons(hi, "com.std");
        CHECK(!app_icons_installed(hi, "com.odd") && !fs::exists(own) && !app_icon_is_fallback(hi, "com.std"));
        // no temp files are left behind
        for (const auto& e : fs::recursive_directory_iterator(data))   // mkstemp temps are ".<name>.XXXXXX": no hidden file may remain
            CHECK(e.is_directory() || e.path().filename().string()[0] != '.');
    }
    fs::remove_all(base);
    return 0;
}
