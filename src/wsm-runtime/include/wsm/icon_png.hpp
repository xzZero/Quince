#pragma once
// P3 L2: app icons from the guest into $XDG_DATA_HOME/icons/hicolor. Guest bytes are untrusted:
// every PNG is checked and rebuilt here, and no host image tool ever sees it.
#include <cstddef>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>

namespace wsm::runtime {

inline constexpr int kIconSizes[] = {16, 32, 48, 64, 128, 256, 512};
inline constexpr size_t kIconPngMax = 1u << 20;

// A fresh PNG (signature, IHDR, one IDAT, IEND) holding the same pixels, or nullopt unless png is:
// <= kIconPngMax; signature; IHDR first, width == height == size, bit depth 8, colour type 2 or 6,
// compression 0, filter 0, interlace 0; every chunk length in bounds with a correct CRC; IDATs
// contiguous; IEND last with nothing after it; the IDAT data inflating (zlib, output capped) to
// exactly size * (1 + size * channels) bytes with Z_STREAM_END; every row filter byte <= 4.
// Ancillary chunks are dropped.
std::optional<std::string> clean_icon_png(std::string_view png, int size);

// Guest command: for each size, sips the app's icon (Info.plist CFBundleIconFile, .icns added when
// missing) into a mktemp dir and prints "<size> <base64>"; the app path is guest_shell_quote'd.
std::string guest_icon_command(const std::string& guest_app_path);
std::map<int, std::string> parse_icon_lines(std::string_view out);   // only kIconSizes; each decoded <= kIconPngMax

// <icons_dir>/<n>x<n>/apps/quince.<id>.png for each cleaned size; a file already holding the same bytes
// is left alone. icons_dir is touched when anything changed, so GTK reloads its icon cache.
void install_app_icons(const std::filesystem::path& icons_dir, const std::string& bundle_id, const std::map<int, std::string>& pngs);
void remove_app_icons(const std::filesystem::path& icons_dir, const std::string& bundle_id);
// True when any size of the app's icon is already installed.
bool app_icons_installed(const std::filesystem::path& icons_dir, const std::string& bundle_id);

// Icons hicolor cannot show (a size outside kIconSizes) live at <data>/quince/icons/<id>.png; the .desktop Icon= is then
// that absolute path. icons_dir is <data>/icons/hicolor.
std::filesystem::path custom_icon_file(const std::filesystem::path& icons_dir, const std::string& bundle_id);
// The one-entry fallback map: a standard size goes to hicolor, any other to custom_icon_file; both get a .fallback marker,
// which a later install_app_icons (the guest's sips icon) clears.
void install_fallback_icon(const std::filesystem::path& icons_dir, const std::string& bundle_id, const std::map<int, std::string>& pngs);
bool app_icon_is_fallback(const std::filesystem::path& icons_dir, const std::string& bundle_id);

// When sips gave nothing: P1's app_icon_file(root, id, ".png") cleaned at its own IHDR size
// (<= 1024, file <= 8 MiB), as a one-entry map; empty when absent or invalid.
std::map<int, std::string> fallback_app_icon(const std::string& root, const std::string& bundle_id);

} // namespace wsm::runtime
