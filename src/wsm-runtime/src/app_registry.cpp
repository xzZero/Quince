#include "wsm/paths.hpp"
#include "wsm/app_registry.hpp"
#include "wsm/product.hpp"
#include "wsm/ssh_tools.hpp"

#include <windows.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>

namespace wsm::runtime {

namespace {

uint32_t bswap32(uint32_t v) noexcept {
    return ((v & 0x000000FFu) << 24) |
           ((v & 0x0000FF00u) << 8)  |
           ((v & 0x00FF0000u) >> 8)  |
           ((v & 0xFF000000u) >> 24);
}

// Lightweight XML Info.plist <key>K</key><string>V</string> extractor
std::string extract_plist_string(const std::string& xml, const std::string& key) {
    std::string needle = "<key>" + key + "</key>";
    auto pos = xml.find(needle);
    if (pos == std::string::npos) return {};
    auto s_open = xml.find("<string>", pos + needle.size());
    if (s_open == std::string::npos) return {};
    auto s_close = xml.find("</string>", s_open + 8);
    if (s_close == std::string::npos) return {};
    return xml.substr(s_open + 8, s_close - (s_open + 8));
}

} // namespace

BinaryArch inspect_macho_architecture(const std::string& file_path) {
    std::ifstream f(file_path, std::ios::binary);
    if (!f) return BinaryArch::Unknown;

    uint32_t magic = 0;
    f.read(reinterpret_cast<char*>(&magic), sizeof(magic));
    if (!f) return BinaryArch::Unknown;

    constexpr uint32_t CPU_TYPE_X86_64 = 0x01000007u;
    constexpr uint32_t CPU_TYPE_ARM64  = 0x0100000Cu;

    // MH_MAGIC_64 (little-endian on x86_64/arm64)
    if (magic == 0xFEEDFACFu) {
        uint32_t cputype = 0;
        f.read(reinterpret_cast<char*>(&cputype), sizeof(cputype));
        if (cputype == CPU_TYPE_X86_64) return BinaryArch::X86_64;
        if (cputype == CPU_TYPE_ARM64)  return BinaryArch::Arm64;
        return BinaryArch::Unknown;
    }

    // FAT_MAGIC / FAT_CIGAM (Universal binary)
    if (magic == 0xCAFEBABEu || magic == 0xBEBAFECA) {
        bool swap = (magic == 0xBEBAFECA);
        uint32_t nfat = 0;
        f.read(reinterpret_cast<char*>(&nfat), sizeof(nfat));
        if (swap) nfat = bswap32(nfat);
        if (nfat > 16) return BinaryArch::Unknown;

        bool has_x64 = false;
        bool has_arm64 = false;
        for (uint32_t i = 0; i < nfat; ++i) {
            uint32_t arch_hdr[5] = {};
            f.read(reinterpret_cast<char*>(arch_hdr), sizeof(arch_hdr));
            if (!f) break;
            uint32_t cputype = swap ? bswap32(arch_hdr[0]) : arch_hdr[0];
            if (cputype == CPU_TYPE_X86_64) has_x64 = true;
            if (cputype == CPU_TYPE_ARM64)  has_arm64 = true;
        }
        if (has_x64 && has_arm64) return BinaryArch::Universal;
        if (has_x64) return BinaryArch::X86_64;
        if (has_arm64) return BinaryArch::Arm64;
    }
    return BinaryArch::Unknown;
}

std::string arch_to_string(BinaryArch a) {
    switch (a) {
        case BinaryArch::X86_64:    return "x86_64";
        case BinaryArch::Arm64:     return "arm64";
        case BinaryArch::Universal: return "universal (x86_64+arm64)";
        default:                    return "unknown";
    }
}

bool inspect_macos_app(const std::string& path, AppBundleInfo& out, std::string& err) {
    namespace fs = std::filesystem;
    if (!fs::exists(path)) {
        err = "Path does not exist: " + path;
        return false;
    }

    out = AppBundleInfo{};
    out.bundle_path = fs::weakly_canonical(path).string();

    if (fs::is_directory(path)) {
        fs::path plist = fs::path(path) / "Contents" / "Info.plist";
        if (!fs::exists(plist)) {
            err = "Not a valid .app bundle (missing Contents/Info.plist)";
            return false;
        }
        std::ifstream pf(plist, std::ios::binary);
        std::ostringstream ss;
        ss << pf.rdbuf();
        std::string xml = ss.str();

        out.id = extract_plist_string(xml, "CFBundleIdentifier");
        out.name = extract_plist_string(xml, "CFBundleDisplayName");
        if (out.name.empty()) out.name = extract_plist_string(xml, "CFBundleName");
        if (out.name.empty()) out.name = fs::path(path).stem().string();
        if (out.id.empty()) out.id = "local.wsm." + out.name;

        out.version = extract_plist_string(xml, "CFBundleShortVersionString");
        out.min_macos = extract_plist_string(xml, "LSMinimumSystemVersion");

        std::string exec_name = extract_plist_string(xml, "CFBundleExecutable");
        if (!exec_name.empty()) {
            fs::path exec_p = fs::path(path) / "Contents" / "MacOS" / exec_name;
            out.executable_path = exec_p.string();
            out.arch = inspect_macho_architecture(out.executable_path);
        }

        // Fallback for binary Info.plist (bplist00, used by Safari & Apple system apps):
        // scan Contents/MacOS/* directly for the primary Mach-O executable and Contents/Resources/*.icns for icon
        if (out.executable_path.empty() || out.arch == BinaryArch::Unknown) {
            std::error_code ec;
            fs::path macos_dir = fs::path(path) / "Contents" / "MacOS";
            if (fs::is_directory(macos_dir, ec)) {
                for (const auto& entry : fs::directory_iterator(macos_dir, ec)) {
                    if (!entry.is_regular_file(ec)) continue;
                    BinaryArch a = inspect_macho_architecture(entry.path().string());
                    if (a != BinaryArch::Unknown) {
                        out.executable_path = entry.path().string();
                        out.arch = a;
                        break;
                    }
                }
            }
        }

        std::string icon_name = extract_plist_string(xml, "CFBundleIconFile");
        if (!icon_name.empty()) {
            if (icon_name.find('.') == std::string::npos) icon_name += ".icns";
            fs::path icon_p = fs::path(path) / "Contents" / "Resources" / icon_name;
            if (fs::exists(icon_p)) out.icon_path = icon_p.string();
        }
        if (out.icon_path.empty()) {
            std::error_code ec;
            fs::path res_dir = fs::path(path) / "Contents" / "Resources";
            if (fs::is_directory(res_dir, ec)) {
                for (const auto& entry : fs::directory_iterator(res_dir, ec)) {
                    if (entry.is_regular_file(ec) && entry.path().extension() == ".icns") {
                        out.icon_path = entry.path().string();
                        break;
                    }
                }
            }
        }
    } else {
        out.name = fs::path(path).filename().string();
        out.id = "local.macho." + out.name;
        out.executable_path = out.bundle_path;
        out.arch = inspect_macho_architecture(out.executable_path);
        if (out.arch == BinaryArch::Unknown) {
            err = "File is not a recognized Mach-O executable or .app bundle.";
            return false;
        }
    }

    out.requires_arm64_translation = (out.arch == BinaryArch::Arm64);
    return true;
}

std::string instance_apps_file(const VmPaths& vm) {
    namespace fs = std::filesystem;
    const fs::path file = vm.config_dir() / "apps.json";
    const fs::path global = vm.root / "runtime" / "config" / "apps.json";
    const VmPaths def{vm.root, wsm::product::kVmName};
    std::error_code ec;
    if (!vm.is_default() && default_instance(vm.root) == vm.name && !fs::exists(file, ec) && fs::exists(global, ec) &&
        !fs::exists(def.vm_toml(), ec)) {
        fs::create_directories(vm.config_dir(), ec);
        // A failed move leaves the list where it was; this instance's library then starts empty
        // and the app scan fills it from macOS.
        if (!MoveFileExW(global.c_str(), file.c_str(), MOVEFILE_COPY_ALLOWED | MOVEFILE_WRITE_THROUGH))
            std::cerr << "[apps] could not move " << global.string() << " to " << file.string() << " (" << GetLastError() << ")\n";
    }
    return file.string();
}

AppRegistry::AppRegistry(std::string storage_file) : storage_file_(std::move(storage_file)) {}

// apps.json (TD-19): an array of objects with the fields to_json() writes. A file that is not
// valid JSON loads as an empty registry and gives false; it never throws.
bool AppRegistry::load() {
    apps_.clear();
    std::ifstream f(storage_file_, std::ios::binary);
    if (!f) return true;
    const auto doc = nlohmann::json::parse(f, nullptr, false);
    if (doc.is_discarded() || !doc.is_array()) {
        // Keep what was there before anything is saved over it; without a backup, never save.
        f.close();
        std::error_code ec;
        const std::string backup = storage_file_ + ".corrupt-" + std::to_string(GetTickCount64());
        keep_file_ = !std::filesystem::copy_file(storage_file_, backup, std::filesystem::copy_options::none, ec);
        return false;
    }
    keep_file_ = false;
    const auto text = [](const nlohmann::json& o, const char* key) {
        const auto v = o.find(key);
        return v != o.end() && v->is_string() ? v->get<std::string>() : std::string();
    };
    for (const auto& o : doc) {
        if (!o.is_object()) continue;
        AppBundleInfo cur{};
        cur.id = text(o, "id");
        if (cur.id.empty()) continue;
        cur.name = text(o, "name");
        cur.version = text(o, "version");
        cur.min_macos = text(o, "min_macos");
        cur.bundle_path = text(o, "bundle_path");
        cur.executable_path = text(o, "executable_path");
        cur.icon_path = text(o, "icon_path");
        const std::string arch = text(o, "arch");
        if (arch == "x86_64") cur.arch = BinaryArch::X86_64;
        else if (arch == "arm64") cur.arch = BinaryArch::Arm64;
        else if (arch.find("universal") != std::string::npos) cur.arch = BinaryArch::Universal;
        const auto translate = o.find("requires_arm64_translation");
        cur.requires_arm64_translation = translate != o.end() && translate->is_boolean() ? translate->get<bool>() : cur.arch == BinaryArch::Arm64;
        apps_.push_back(cur);
    }
    return true;
}

// Written to a temporary file and renamed over apps.json, so a crash never leaves half a file.
bool AppRegistry::save() const {
    if (keep_file_) return false;   // a broken apps.json that could not be backed up
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::path(storage_file_).parent_path(), ec);
    const std::string tmp = storage_file_ + ".tmp-" + std::to_string(GetCurrentProcessId()) + "-" + std::to_string(GetCurrentThreadId());
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        f << to_json();
        f.close();
        if (!f) { std::filesystem::remove(tmp, ec); return false; }
    }
    if (!MoveFileExA(tmp.c_str(), storage_file_.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        std::filesystem::remove(tmp, ec);
        return false;
    }
    return true;
}

bool AppRegistry::register_app(const std::string& raw_path, AppBundleInfo& out, std::string& err) {
    namespace fs = std::filesystem;
    // Trim whitespace and optional surrounding quotes from pasted Windows Explorer paths
    std::string path = raw_path;
    while (!path.empty() && (path.front() == ' ' || path.front() == '"' || path.front() == '\r' || path.front() == '\n')) path.erase(path.begin());
    while (!path.empty() && (path.back() == ' ' || path.back() == '"' || path.back() == '\r' || path.back() == '\n')) path.pop_back();

    if (!fs::exists(path)) {
        err = "File or directory does not exist: " + path;
        return false;
    }

    std::string target_path = path;

    auto run_7z = [](const std::string& archive, const fs::path& out_dir) -> int {
        std::error_code ec;
        fs::create_directories(out_dir, ec);
        // Only 7-Zip's own install folder (TD-33); CreateProcess directly, never cmd.exe quoting.
        const fs::path seven = seven_zip_exe();
        if (seven.empty()) return 99;
        std::string cmd = "\"" + seven.string() + "\" x -y -o\"" + out_dir.string() + "\" \"" + archive + "\"";
        STARTUPINFOA si{};
        si.cb = sizeof(si);
        PROCESS_INFORMATION pi{};
        if (!CreateProcessA(seven.string().c_str(), cmd.data(),
                            nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
            return 99;
        }
        WaitForSingleObject(pi.hProcess, 120000);
        DWORD exit_code = 0;
        GetExitCodeProcess(pi.hProcess, &exit_code);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        return static_cast<int>(exit_code);
    };

    // Finds a genuine top-level .app bundle (valid Info.plist + MacOS executable, ignoring nested Frameworks/*.app helpers and __MACOSX)
    auto find_best_app_bundle = [](const fs::path& root, std::string& found_path) -> bool {
        std::error_code ec;
        size_t best_depth = 9999;
        bool found = false;
        for (const auto& entry : fs::recursive_directory_iterator(root, fs::directory_options::skip_permission_denied, ec)) {
            if (!entry.is_directory(ec)) continue;
            if (entry.path().extension() != ".app") continue;
            std::string s = entry.path().string();
            if (s.find("__MACOSX") != std::string::npos) continue;
            if (s.find("\\Contents\\Frameworks\\") != std::string::npos) continue;
            if (s.find("\\Contents\\Library\\") != std::string::npos) continue;
            if (!fs::exists(entry.path() / "Contents" / "Info.plist", ec)) continue;
            if (!fs::exists(entry.path() / "Contents" / "MacOS", ec)) continue;

            // Prefer shallowest genuine .app bundle
            size_t depth = std::distance(entry.path().begin(), entry.path().end());
            if (depth < best_depth) {
                best_depth = depth;
                found_path = s;
                found = true;
            }
        }
        return found;
    };

    // Content-based + extension-based detection of extractable containers
    auto is_nested_container = [](const fs::path& p) -> bool {
        std::string name = p.filename().string();
        std::string ext = p.extension().string();
        std::transform(ext.begin(), ext.end(), ext.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (name == "Payload" || name == "Payload~") return true;
        if (ext == ".apfs" || ext == ".hfs" || ext == ".hfsx" || ext == ".dmg" ||
            ext == ".pkg" || ext == ".mpkg" || ext == ".xar" || ext == ".cpio" ||
            ext == ".zip" || ext == ".tar" || ext == ".gz" || ext == ".tgz" ||
            ext == ".xz" || ext == ".bz2" || ext == ".img" || ext == ".iso") {
            return true;
        }
        // Sniff magic bytes for extensionless containers (e.g. XAR, GZIP, ZIP, APFS/HFS)
        std::ifstream f(p, std::ios::binary);
        if (!f) return false;
        uint8_t mag[8] = {};
        f.read(reinterpret_cast<char*>(mag), sizeof(mag));
        if (f.gcount() >= 4) {
            if (std::memcmp(mag, "xar!", 4) == 0) return true;
            if (mag[0] == 0x1F && mag[1] == 0x8B) return true; // gzip
            if (mag[0] == 'P' && mag[1] == 'K' && mag[2] == 0x03 && mag[3] == 0x04) return true; // zip
            if (std::memcmp(mag, "070701", 6) == 0 || std::memcmp(mag, "070707", 6) == 0) return true; // cpio
        }
        return false;
    };

    if (fs::is_regular_file(path)) {
        // Also stage original package into W:\Applications (F:\WSMac\fs\Applications) for native guest-side installation
        std::error_code copy_ec;
        fs::create_directories(wsm::core::resolve_wsm_root() + "\\fs\\Applications", copy_ec);
        fs::copy_file(path, fs::path(wsm::core::resolve_wsm_root() + "\\fs\\Applications") / fs::path(path).filename(),
                      fs::copy_options::overwrite_existing, copy_ec);

        if (is_nested_container(path)) {
            std::string stem = fs::path(path).stem().string();
            fs::path extract_dir = fs::path(wsm::core::resolve_wsm_root() + "\\runtime\\apps\\extracted") / stem;
            std::error_code ec;
            fs::remove_all(extract_dir, ec);

            // Stage 0: outer container (.dmg, .pkg, .zip, .tar.gz, etc.)
            // Note: 7-Zip returns code 2 if macOS symlinks inside APFS/HFS cannot be created without Developer Mode,
            // even though all regular files and Info.plist/Mach-O binaries extracted cleanly.
            int rc = run_7z(path, extract_dir);
            if (rc == 99) {
                err = "7-Zip wasn't found in Program Files\\7-Zip (64-bit or 32-bit). Install 7-Zip, then try again.";
                return false;
            }
            if (rc >= 2 && fs::is_empty(extract_dir, ec)) {
                err = "Failed to extract archive with 7-Zip (code " + std::to_string(rc) + ")";
                return false;
            }

            bool found_app = find_best_app_bundle(extract_dir, target_path);

            // Multi-stage recursive unpacking (handles UDIF DMG -> 4.apfs / HFS+ -> .app,
            // DMG -> .pkg -> Payload -> gzip -> cpio -> .app, and .tar.gz -> .tar -> .app)
            std::vector<fs::path> processed;
            for (int depth = 0; depth < 4 && !found_app; ++depth) {
                std::vector<fs::path> next_containers;
                for (const auto& entry : fs::recursive_directory_iterator(extract_dir, fs::directory_options::skip_permission_denied, ec)) {
                    if (!entry.is_regular_file(ec)) continue;
                    if (std::find(processed.begin(), processed.end(), entry.path()) != processed.end()) continue;
                    if (is_nested_container(entry.path())) {
                        next_containers.push_back(entry.path());
                    }
                }
                if (next_containers.empty()) break;

                for (size_t i = 0; i < next_containers.size() && !found_app; ++i) {
                    processed.push_back(next_containers[i]);
                    fs::path stage_dir = extract_dir / ("_stage_" + std::to_string(depth) + "_" + std::to_string(i));
                    run_7z(next_containers[i].string(), stage_dir);
                    if (find_best_app_bundle(stage_dir, target_path)) {
                        found_app = true;
                        break;
                    }
                }
            }

            if (!found_app) {
                err = "No valid macOS .app bundle found inside extracted package (staged original in W:\\Applications for native macOS installation).";
                return false;
            }
        }
    }

    if (!inspect_macos_app(target_path, out, err)) return false;
    apps_.erase(std::remove_if(apps_.begin(), apps_.end(),
                               [&](const AppBundleInfo& a) { return a.id == out.id; }),
                apps_.end());
    apps_.push_back(out);
    return save();
}

bool AppRegistry::remove_app(const std::string& id) {
    auto prev = apps_.size();
    apps_.erase(std::remove_if(apps_.begin(), apps_.end(),
                               [&](const AppBundleInfo& a) { return a.id == id; }),
                apps_.end());
    if (apps_.size() == prev) return false;
    return save();
}

std::vector<AppBundleInfo> AppRegistry::list() const { return apps_; }

bool AppRegistry::find(const std::string& id, AppBundleInfo& out) const {
    for (const auto& a : apps_) {
        if (a.id == id) { out = a; return true; }
    }
    return false;
}

std::string AppRegistry::to_json() const {
    nlohmann::json list = nlohmann::json::array();
    for (const auto& a : apps_)
        list.push_back({{"id", a.id}, {"name", a.name}, {"version", a.version}, {"min_macos", a.min_macos},
                        {"bundle_path", a.bundle_path}, {"executable_path", a.executable_path}, {"icon_path", a.icon_path},
                        {"arch", arch_to_string(a.arch)}, {"requires_arm64_translation", a.requires_arm64_translation}});
    // Invalid UTF-8 from an odd Info.plist is replaced, never thrown.
    return list.dump(2, ' ', false, nlohmann::json::error_handler_t::replace) + "\n";
}

} // namespace wsm::runtime

namespace wsm::runtime {

void AppRegistry::upsert(const AppBundleInfo& info) {
    for (auto& a : apps_) {
        if (a.id == info.id) { a = info; return; }
    }
    apps_.push_back(info);
}

} // namespace wsm::runtime
