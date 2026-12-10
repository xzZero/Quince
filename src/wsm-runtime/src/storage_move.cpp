#include "wsm/storage_move.hpp"

#include "wsm/runtime_storage.hpp"
#include "wsm/share_policy.hpp"
#include "wsm/vm_paths.hpp"

#include <windows.h>
#include <bcrypt.h>

#include <algorithm>
#include <cwctype>
#include <fstream>
#include <memory>

namespace wsm::runtime {
namespace fs = std::filesystem;
using nlohmann::json;

namespace {

constexpr const char* kNames[3] = {"vms", "installers", "tmp"};
constexpr DWORD kChunk = 8u << 20;   // a multiple of every sector size, for unbuffered reads

fs::path link_path(const fs::path& root, int i) {
    return i == 2 ? root / "cache" / "tmp" : root / "runtime" / "reims-ctl" / kNames[i];
}

std::string u8(const fs::path& p) {
    const auto s = p.u8string();
    return std::string(reinterpret_cast<const char*>(s.data()), s.size());
}
fs::path from_u8(const std::string& s) { return fs::path(std::u8string(s.begin(), s.end())); }

DWORD attrs_of(const fs::path& p) { return GetFileAttributesW(p.c_str()); }
bool is_link(const fs::path& p) {
    const DWORD a = attrs_of(p);
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_REPARSE_POINT);
}

std::wstring folded(const fs::path& path) {
    auto value = fs::absolute(path).lexically_normal().make_preferred().wstring();
    while (value.size() > 3 && value.back() == L'\\') value.pop_back();
    std::transform(value.begin(), value.end(), value.begin(), [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
    return value;
}
bool same_or_under(const fs::path& a, const fs::path& b) {
    const auto x = folded(a), y = folded(b);
    return x == y || x.rfind(y + L"\\", 0) == 0;
}

// Where a junction leads (its final path), or the path itself for a real folder.
fs::path final_path(const fs::path& p) {
    HANDLE h = CreateFileW(p.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                           FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h == INVALID_HANDLE_VALUE) return p;
    std::wstring out(32768, L'\0');
    const DWORD n = GetFinalPathNameByHandleW(h, out.data(), static_cast<DWORD>(out.size()), FILE_NAME_NORMALIZED);
    CloseHandle(h);
    if (n == 0 || n >= out.size()) return p;
    out.resize(n);
    if (out.rfind(L"\\\\?\\UNC\\", 0) == 0) return L"\\\\" + out.substr(8);
    if (out.rfind(L"\\\\?\\", 0) == 0) return out.substr(4);
    return out;
}

// The path as Windows resolves it (junctions, symlinks, 8.3 names) with any missing tail; the
// path itself when it can't be resolved (UNC). Every overlap check compares these (H1).
fs::path real(const fs::path& p) {
    const auto f = share_final_path(p);
    return f ? fs::path(*f) : p;
}
bool overlap(const fs::path& a, const fs::path& b) {
    const auto x = real(a), y = real(b);
    return same_or_under(x, y) || same_or_under(y, x);
}
// True when the path or one of its existing ancestors is a junction or symbolic link.
bool link_on_the_way(fs::path p) {
    for (; !p.empty(); p = p.parent_path()) {
        if (is_link(p)) return true;
        if (p == p.root_path()) break;
    }
    return false;
}

fs::path existing_ancestor(fs::path p) {
    std::error_code ec;
    while (!p.empty() && !fs::exists(p, ec) && p != p.root_path()) p = p.parent_path();
    return p;
}

class Sha256 {
public:
    Sha256() {
        if (BCryptOpenAlgorithmProvider(&alg_, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0) alg_ = nullptr;
        if (alg_ && BCryptCreateHash(alg_, &hash_, nullptr, 0, nullptr, 0, 0) < 0) hash_ = nullptr;
    }
    ~Sha256() {
        if (hash_) BCryptDestroyHash(hash_);
        if (alg_) BCryptCloseAlgorithmProvider(alg_, 0);
    }
    bool ok() const { return hash_ != nullptr; }
    void add(const void* data, DWORD n) { BCryptHashData(hash_, static_cast<PUCHAR>(const_cast<void*>(data)), n, 0); }
    std::string hex() {
        unsigned char d[32]{};
        if (BCryptFinishHash(hash_, d, sizeof(d), 0) < 0) return {};
        static const char* digits = "0123456789abcdef";
        std::string s;
        for (unsigned char c : d) { s += digits[c >> 4]; s += digits[c & 15]; }
        return s;
    }

private:
    BCRYPT_ALG_HANDLE alg_ = nullptr;
    BCRYPT_HASH_HANDLE hash_ = nullptr;
};

struct Handle {
    HANDLE h;
    explicit Handle(HANDLE x) : h(x) {}
    ~Handle() { if (h != INVALID_HANDLE_VALUE) CloseHandle(h); }
    bool ok() const { return h != INVALID_HANDLE_VALUE; }
};

// The files and folders a move copies: no links, sockets or pid files (they belong to a
// running QEMU, and a link's target is not ours to copy).
void walk(const fs::path& base, const fs::path& rel, json& files, json& dirs) {
    WIN32_FIND_DATAW d;
    HANDLE h = FindFirstFileW((base / rel / L"*").c_str(), &d);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        const std::wstring name = d.cFileName;
        if (name == L"." || name == L"..") continue;
        if (d.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;
        const fs::path r = rel / name;
        if (d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            dirs.push_back(u8(r));
            walk(base, r, files, dirs);
            continue;
        }
        if (name == L"qemu.pid" || fs::path(name).extension() == L".sock") continue;
        files.push_back({{"rel", u8(r)}, {"size", (uint64_t(d.nFileSizeHigh) << 32) | d.nFileSizeLow}, {"sha256", ""}, {"done", false}});
    } while (FindNextFileW(h, &d));
    FindClose(h);
}

bool save(const fs::path& root, const json& j) {
    const auto path = move_journal_path(root), tmp = fs::path(path).concat(L".tmp");
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        out << j.dump(1);
        out.flush();
        if (!out) return false;
    }
    return MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != FALSE;
}

bool write_storage_path(const fs::path& root, const fs::path& target) {
    const auto path = root / "runtime" / "config" / "storage-path.txt", tmp = fs::path(path).concat(L".tmp");
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        out << u8(target) << '\n';
        out.flush();
        if (!out) return false;
    }
    return MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != FALSE;
}

json fail(const std::string& why) { return {{"ok", false}, {"error", why}}; }

struct Ctl {
    JobControl* c;
    const MoveEnv& env;
    bool cancelled() const { return c && c->cancelled(); }
    void progress(int percent, const std::string& stage) const { if (c) c->progress(percent, stage); }
    void cancellable(bool can) const { if (c) c->set_cancellable(can); }
    bool step(const char* s) const { return !env.keep_going || env.keep_going(s); }
};

// The storage-relative path "vms\a\disk.qcow2" under the move's source or destination.
fs::path source_of(const json& j, const std::string& rel) {
    const auto r = from_u8(rel);
    const auto top = r.begin()->string();
    for (int i = 0; i < 3; ++i)
        if (top == kNames[i]) return from_u8(j.at("src")[i].get<std::string>()) / r.lexically_relative(*r.begin());
    return {};
}

enum class Copy { Ok, Failed, Cancelled };

Copy copy_hashed(const fs::path& src, const fs::path& dst, const Ctl& ctl, uint64_t& done, uint64_t total, std::string& hex) {
    Handle in(CreateFileW(src.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
    const fs::path part = fs::path(dst).concat(L".part");
    if (!in.ok()) return Copy::Failed;
    Copy result = Copy::Ok;
    {
        Handle out(CreateFileW(part.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
        Sha256 sha;
        if (!out.ok() || !sha.ok()) return Copy::Failed;
        std::vector<char> buf(kChunk);
        for (;;) {
            if (ctl.cancelled()) { result = Copy::Cancelled; break; }
            DWORD got = 0, put = 0;
            if (!ReadFile(in.h, buf.data(), kChunk, &got, nullptr)) { result = Copy::Failed; break; }
            if (got == 0) break;
            sha.add(buf.data(), got);
            if (!WriteFile(out.h, buf.data(), got, &put, nullptr) || put != got) { result = Copy::Failed; break; }
            done += got;
            ctl.progress(static_cast<int>(total ? done * 80 / total : 0), "Copying");
        }
        if (result == Copy::Ok && !FlushFileBuffers(out.h)) result = Copy::Failed;
        if (result == Copy::Ok) hex = sha.hex();
    }
    if (result != Copy::Ok || hex.empty()) { DeleteFileW(part.c_str()); return result == Copy::Ok ? Copy::Failed : result; }
    return MoveFileExW(part.c_str(), dst.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) ? Copy::Ok : Copy::Failed;
}

// The destination file's SHA-256 read from the disk, not the cache (unbuffered reads).
std::string disk_hash(const fs::path& p, uint64_t& size) {
    Handle in(CreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                          FILE_FLAG_NO_BUFFERING | FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
    Sha256 sha;
    if (!in.ok() || !sha.ok()) return {};
    std::unique_ptr<void, void (*)(void*)> buf(VirtualAlloc(nullptr, kChunk, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE),
                                               [](void* b) { if (b) VirtualFree(b, 0, MEM_RELEASE); });
    if (!buf) return {};
    size = 0;
    for (;;) {
        DWORD got = 0;
        if (!ReadFile(in.h, buf.get(), kChunk, &got, nullptr)) return {};
        if (got == 0) break;
        sha.add(buf.get(), got);
        size += got;
    }
    return sha.hex();
}

json rollback(const fs::path& root, const json& j) {
    const auto to = from_u8(j.at("to").get<std::string>());
    if (j.value("same_volume", false)) {
        for (int i = 0; i < 3; ++i) {
            if (!j.at("renamed")[i].get<bool>()) continue;
            const auto src = from_u8(j.at("src")[i].get<std::string>());
            if (!MoveFileExW((to / kNames[i]).c_str(), src.c_str(), 0)) return fail("WSMac couldn't put a folder back. Nothing was deleted.");
        }
    } else {
        // Only what this move wrote; anything else in the destination stays.
        const auto gone = [](const fs::path& p) {
            if (DeleteFileW(p.c_str())) return true;
            const DWORD e = GetLastError();
            return e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND;
        };
        bool all = true;
        for (const auto& f : j.at("files")) {
            const auto p = to / from_u8(f.at("rel").get<std::string>());
            all = gone(p) && all;
            all = gone(fs::path(p).concat(L".part")) && all;
        }
        // L-321 T2: the journal stays, so the leftover is reported and a second roll back can finish.
        if (!all) return fail("WSMac couldn't delete all of the partial copy in " + u8(to) + ". Close programs using it and roll back again.");
        const auto& dirs = j.at("dirs");
        for (auto it = dirs.rbegin(); it != dirs.rend(); ++it) RemoveDirectoryW((to / from_u8(it->get<std::string>())).c_str());
    }
    for (const char* n : kNames) RemoveDirectoryW((to / n).c_str());
    RemoveDirectoryW(to.c_str());
    std::error_code ec;
    fs::remove(move_journal_path(root), ec);
    return {{"ok", true}};
}

json run(const fs::path& root, json& j, const Ctl& ctl) {
    const auto to = from_u8(j.at("to").get<std::string>());
    const bool same = j.value("same_volume", false);
    const json interrupted = fail("The storage move was interrupted. Resume it or roll it back.");
    auto cancelled = [&] {
        const auto r = rollback(root, j);
        return r.at("ok") == true ? fail("Cancelled.") : r;   // a failed rollback must not look like a clean cancel
    };
    std::error_code ec;
    if (j.at("state") == "copying") {
        ctl.cancellable(true);
        fs::create_directories(to, ec);
        if (same) {
            for (int i = 0; i < 3; ++i) {
                if (j.at("renamed")[i].get<bool>()) continue;
                if (ctl.cancelled()) return cancelled();
                const auto src = from_u8(j.at("src")[i].get<std::string>()), dst = to / kNames[i];
                if (fs::exists(src, ec) && !fs::exists(dst, ec)) {
                    if (!MoveFileExW(src.c_str(), dst.c_str(), 0))
                        return fail("WSMac couldn't move " + std::string(kNames[i]) + ". Close programs that use WSMac's files and resume.");
                } else if (!fs::exists(dst, ec)) {
                    fs::create_directories(dst, ec);
                }
                j["renamed"][i] = true;
                if (!save(root, j)) return fail("WSMac couldn't save the move's progress.");
                if (!ctl.step("file")) return interrupted;
            }
        } else {
            for (const char* n : kNames) fs::create_directories(to / n, ec);
            for (const auto& d : j.at("dirs")) fs::create_directories(to / from_u8(d.get<std::string>()), ec);
            uint64_t total = 0, done = 0;
            for (const auto& f : j.at("files")) {
                total += f.at("size").get<uint64_t>();
                // A crash leaves a half-written .part; it is never the file itself.
                DeleteFileW((to / from_u8(f.at("rel").get<std::string>())).concat(L".part").c_str());
            }
            for (auto& f : j["files"]) {
                const auto rel = f.at("rel").get<std::string>();
                const auto dst = to / from_u8(rel);
                if (f.at("done").get<bool>() && fs::file_size(dst, ec) == f.at("size").get<uint64_t>() && !ec) {
                    done += f.at("size").get<uint64_t>();
                    continue;
                }
                std::string hex;
                const Copy c = copy_hashed(source_of(j, rel), dst, ctl, done, total, hex);
                if (c == Copy::Cancelled) return cancelled();
                if (c == Copy::Failed) return fail("WSMac couldn't copy " + rel + ". Check the drive and resume.");
                f["sha256"] = hex;
                f["done"] = true;
                if (!save(root, j)) return fail("WSMac couldn't save the move's progress.");
                if (!ctl.step("file")) return interrupted;
            }
        }
        j["state"] = "copied";
        if (!save(root, j)) return fail("WSMac couldn't save the move's progress.");
        if (!ctl.step("copied")) return interrupted;
    }
    if (j.at("state") == "copied") {
        if (!same) {
            uint64_t total = 0, done = 0;
            for (const auto& f : j.at("files")) total += f.at("size").get<uint64_t>();
            for (auto& f : j["files"]) {
                if (ctl.cancelled()) return cancelled();
                const auto rel = f.at("rel").get<std::string>();
                uint64_t size = 0;
                const auto hex = disk_hash(to / from_u8(rel), size);
                if (hex.empty() || hex != f.at("sha256").get<std::string>() || size != f.at("size").get<uint64_t>()) {
                    f["done"] = false;
                    j["state"] = "copying";
                    save(root, j);
                    return fail("A copied file didn't match the original (" + rel + "). Resume to copy it again, or roll back.");
                }
                done += size;
                ctl.progress(static_cast<int>(80 + (total ? done * 19 / total : 19)), "Checking the copy");
            }
        }
        ctl.cancellable(false);
        j["state"] = "switching";
        if (!save(root, j)) return fail("WSMac couldn't save the move's progress.");
        if (!ctl.step("switching")) return interrupted;
    }
    if (j.at("state") == "switching") {
        ctl.progress(99, "Switching to the new location");
        // M2: what each link was before the first pass, so a resume knows a plain folder at a
        // link is its own empty leftover (crash before make_junction), not the storage.
        if (!j.contains("was_junction")) {
            j["was_junction"] = {is_link(link_path(root, 0)), is_link(link_path(root, 1)), is_link(link_path(root, 2))};
            j["premoved"] = {false, false, false};
            if (!save(root, j)) return fail("WSMac couldn't save the move's progress.");
        }
        for (int i = 0; i < 3; ++i) {
            const auto link = link_path(root, i), target = to / kNames[i];
            fs::create_directories(target, ec);
            if (is_link(link)) {
                if (fs::equivalent(link, target, ec)) continue;
                if (!RemoveDirectoryW(link.c_str())) return fail("WSMac couldn't switch to the new location. Resume the move.");
            } else if (fs::exists(link, ec)) {
                if (!j.at("was_junction")[i].get<bool>() && !j.at("premoved")[i].get<bool>()) {
                    // A real folder (no storage was chosen at setup): it becomes the old copy, once.
                    const auto old = from_u8(j.at("old")[i].get<std::string>());
                    if (!MoveFileExW(link.c_str(), old.c_str(), 0))
                        return fail("WSMac couldn't switch to the new location. Close programs that use WSMac's files and resume.");
                    j["premoved"][i] = true;
                    if (!save(root, j)) return fail("WSMac couldn't save the move's progress.");
                } else if (!RemoveDirectoryW(link.c_str())) {   // only ever empty: ours from a crashed pass
                    return fail("WSMac couldn't switch to the new location: " + u8(link) + " isn't empty. Resume the move.");
                }
            }
            fs::create_directories(link, ec);
            if (!ctl.step("link-dir")) return interrupted;
            if (!make_junction(link, target)) return fail("WSMac couldn't switch to the new location. Resume the move.");
            if (!ctl.step("link")) return interrupted;
        }
        if (!write_storage_path(root, to)) return fail("WSMac couldn't record the new location. Resume the move.");
        j["state"] = "switched";
        if (!save(root, j)) return fail("WSMac couldn't save the move's progress.");
    }
    ctl.progress(100, "Done");
    if (same) fs::remove(move_journal_path(root), ec);   // a rename leaves no old copy behind
    return {{"ok", true}, {"path", u8(to)}, {"same_volume", same}};
}

} // namespace

MoveEnv real_move_env() {
    MoveEnv e;
    const auto volume = [](const fs::path& p) {
        std::wstring v(MAX_PATH + 1, L'\0');
        if (!GetVolumePathNameW(existing_ancestor(p).c_str(), v.data(), static_cast<DWORD>(v.size()))) return std::wstring();
        v.resize(wcslen(v.c_str()));
        return v;
    };
    e.free_bytes = [](const fs::path& p) {
        ULARGE_INTEGER free{};
        return GetDiskFreeSpaceExW(existing_ancestor(p).c_str(), &free, nullptr, nullptr) ? free.QuadPart : 0;
    };
    e.volume_fs = [volume](const fs::path& p) {
        wchar_t name[MAX_PATH + 1]{};
        const auto v = volume(p);
        return !v.empty() && GetVolumeInformationW(v.c_str(), nullptr, 0, nullptr, nullptr, nullptr, name, MAX_PATH + 1)
                   ? std::wstring(name) : std::wstring();
    };
    e.fixed_drive = [volume](const fs::path& p) {
        const auto v = volume(p);
        return !v.empty() && GetDriveTypeW(v.c_str()) == DRIVE_FIXED;
    };
    e.same_volume = [volume](const fs::path& a, const fs::path& b) {
        DWORD sa = 0, sb = 0;
        const auto va = volume(a), vb = volume(b);
        return !va.empty() && !vb.empty() && GetVolumeInformationW(va.c_str(), nullptr, 0, &sa, nullptr, nullptr, nullptr, 0) &&
               GetVolumeInformationW(vb.c_str(), nullptr, 0, &sb, nullptr, nullptr, nullptr, 0) && sa == sb;
    };
    return e;
}

fs::path move_journal_path(const fs::path& root) { return root / "runtime" / "config" / "storage-move.json"; }

std::optional<json> read_move_journal(const fs::path& root) {
    std::ifstream in(move_journal_path(root), std::ios::binary);
    if (!in) return std::nullopt;
    json j = json::parse(in, nullptr, false);
    if (!j.is_object() || !j.contains("state") || !j.contains("to") || !j.contains("src")) return std::nullopt;
    return j;
}

std::string move_block_reason(const fs::path& root) {
    std::error_code ec;
    if (!fs::exists(move_journal_path(root), ec) && !ec) return {};
    const auto j = read_move_journal(root);
    if (!j) return kMoveJournalDamaged;   // fail closed: the move's state is unknown
    return j->at("state") != "switched" ? kMoveUnfinished : "";
}

bool move_blocks_start(const fs::path& root) { return !move_block_reason(root).empty(); }

void mark_move_proven(const fs::path& root) {
    auto j = read_move_journal(root);
    if (!j || j->at("state") != "switched" || j->value("proven", false)) return;
    (*j)["proven"] = true;
    save(root, *j);
}

std::vector<fs::path> move_protected_paths(const fs::path& root) {
    const auto j = read_move_journal(root);
    if (!j) return {};
    std::vector<fs::path> out = {from_u8(j->value("from", "")), from_u8(j->at("to").get<std::string>())};
    for (const auto& p : j->value("old", json::array())) out.push_back(from_u8(p.get<std::string>()));
    out.erase(std::remove_if(out.begin(), out.end(), [](const fs::path& p) { return p.empty(); }), out.end());
    return out;
}

uint64_t storage_used_bytes(const fs::path& root) {
    uint64_t total = 0;
    for (int i = 0; i < 2; ++i) {
        json files = json::array(), dirs = json::array();
        walk(final_path(link_path(root, i)), {}, files, dirs);
        for (const auto& f : files) total += f.at("size").get<uint64_t>();
    }
    return total;
}

std::string check_move_destination(const fs::path& root, const fs::path& picked,
                                   const std::vector<fs::path>& share_roots, const MoveEnv& env) {
    if (!picked.is_absolute() || !picked.has_root_name() || picked.native().rfind(L"\\\\", 0) == 0)
        return "Choose a folder on a local drive, by its full path.";
    const auto lexical = picked.lexically_normal();
    if (lexical == lexical.root_path() || lexical.relative_path().empty()) return "Choose a folder, not a whole drive.";
    // H1: a junction, symlink or 8.3 name must not hide where the folder really is.
    if (link_on_the_way(lexical)) return "Choose a folder that is not reached through a junction or symbolic link.";
    const auto resolved = share_final_path(lexical);
    if (!resolved) return "Choose a folder on a local drive, by its full path.";
    const fs::path chosen = *resolved;
    if (chosen == chosen.root_path() || chosen.relative_path().empty()) return "Choose a folder, not a whole drive.";
    const auto target = chosen / "WSMac-Runtime";
    if (overlap(target, root)) return "Choose a folder outside WSMac's own folder.";
    for (int i = 0; i < 3; ++i)
        if (overlap(target, final_path(link_path(root, i)))) return "Choose a folder outside the current storage.";
    if (overlap(target, runtime_storage_path(root))) return "Choose a folder outside the current storage.";
    for (const auto& s : share_roots)
        if (overlap(target, s)) return "Choose a folder that is not shared with macOS. WSMac's storage is never shared.";
    if (!env.fixed_drive(chosen)) return "Choose a folder on an internal drive. External drives are not supported yet.";
    const auto fs_name = env.volume_fs(chosen);
    if (_wcsicmp(fs_name.c_str(), L"NTFS") != 0 && _wcsicmp(fs_name.c_str(), L"ReFS") != 0)
        return "Choose a folder on an NTFS drive.";
    std::error_code ec;
    if (fs::exists(target, ec) && !fs::is_empty(target, ec)) return "The folder already holds a WSMac-Runtime folder that isn't empty.";
    if (!env.same_volume(final_path(link_path(root, 0)), chosen)) {
        const uint64_t used = storage_used_bytes(root);
        const uint64_t need = used + std::max<uint64_t>(5000000000ull, used / 10);
        if (env.free_bytes(chosen) < need) {
            char gb[32];
            snprintf(gb, sizeof(gb), "%.1f", static_cast<double>(need) / 1e9);
            return std::string("The drive needs about ") + gb + " GB of free space.";
        }
    }
    return {};
}

json move_storage(const fs::path& root, const fs::path& picked, const std::vector<fs::path>& share_roots,
                  const MoveEnv& env, JobControl* control) {
    if (const auto running = running_instance(root)) return fail(one_vm_message(*running));
    std::error_code jec;
    if (fs::exists(move_journal_path(root), jec))
        return fail(read_move_journal(root) ? "A storage move is already in progress. Resume it or roll it back." : kMoveJournalDamaged);
    if (const auto why = check_move_destination(root, picked, share_roots, env); !why.empty()) return fail(why);
    const auto to = real(picked.lexically_normal()) / "WSMac-Runtime";   // the checked, final path
    json j = {{"state", "copying"}, {"from", u8(runtime_storage_path(root))}, {"to", u8(to)}, {"proven", false},
              {"src", json::array()}, {"old", json::array()}, {"renamed", {false, false, false}},
              {"files", json::array()}, {"dirs", json::array()}};
    for (int i = 0; i < 3; ++i) {
        const auto link = link_path(root, i);
        const bool junction = is_link(link);
        const auto src = junction ? final_path(link) : link;
        j["src"].push_back(u8(src));
        j["old"].push_back(u8(junction ? src : fs::path(link).concat(L".pre-move")));
    }
    // Paths in files and dirs are storage-relative: "vms\a\disk.qcow2". tmp is a cache: not copied.
    json files = json::array(), dirs = json::array();
    for (int i = 0; i < 2; ++i) {
        dirs.push_back(kNames[i]);
        json f = json::array(), d = json::array();
        walk(from_u8(j["src"][i].get<std::string>()), {}, f, d);
        for (auto& x : f) { x["rel"] = u8(fs::path(kNames[i]) / from_u8(x["rel"].get<std::string>())); files.push_back(x); }
        for (auto& x : d) dirs.push_back(u8(fs::path(kNames[i]) / from_u8(x.get<std::string>())));
    }
    j["files"] = files;
    j["dirs"] = dirs;
    uint64_t bytes = 0;
    for (const auto& f : files) bytes += f.at("size").get<uint64_t>();
    j["old_copy_bytes"] = bytes;
    j["same_volume"] = env.same_volume(from_u8(j["src"][0].get<std::string>()), picked);
    if (!save(root, j)) return fail("WSMac couldn't start the move: its progress file can't be written.");
    return run(root, j, Ctl{control, env});
}

json resume_move(const fs::path& root, const MoveEnv& env, JobControl* control) {
    auto j = read_move_journal(root);
    if (!j) return fail("There is no storage move to resume.");
    if (const auto running = running_instance(root)) return fail(one_vm_message(*running));
    if (j->at("state") == "switched")
        return {{"ok", true}, {"path", j->at("to")}, {"same_volume", j->value("same_volume", false)}};
    return run(root, *j, Ctl{control, env});
}

json rollback_move(const fs::path& root) {
    const auto j = read_move_journal(root);
    if (!j) return fail("There is no storage move to roll back.");
    if (j->at("state") != "copying" && j->at("state") != "copied")
        return fail("The move has already switched to the new location. Resume it to finish.");
    return rollback(root, *j);
}

json cleanup_move(const fs::path& root) {
    const auto j = read_move_journal(root);
    if (!j || j->at("state") != "switched") return fail("There is no old copy to delete.");
    if (!j->value("proven", false)) return fail("Start macOS once from the new location first.");
    const auto to = from_u8(j->at("to").get<std::string>());
    std::vector<fs::path> old;
    for (const auto& p : j->at("old")) old.push_back(from_u8(p.get<std::string>()));
    if (old.size() != 3) return fail("WSMac's storage move record is damaged, so nothing was deleted.");
    // H1: compared as Windows resolves them; any overlap and nothing is deleted.
    for (const auto& o : old)
        if (o.empty() || overlap(o, to))
            return fail("The old copy and the new storage overlap, so WSMac deleted nothing. Save a diagnostic report.");
    // M1: only the files and folders the move listed; anything else in the old copy stays.
    const auto in_old = [&](const std::string& rel, fs::path& path, int& i) {
        const auto r = from_u8(rel);
        for (i = 0; i < 2; ++i)
            if (r.begin()->native() == fs::path(kNames[i]).native()) {
                path = old[i] / r.lexically_relative(*r.begin());
                return true;
            }
        return false;
    };
    uint64_t bytes = 0;
    for (const auto& f : j->value("files", json::array())) {
        fs::path path;
        int i = 0;
        if (!in_old(f.at("rel").get<std::string>(), path, i)) continue;
        const DWORD a = attrs_of(path);
        if (a == INVALID_FILE_ATTRIBUTES || (a & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))) continue;
        if (!same_or_under(real(path), real(old[i]))) continue;   // a folder on the way was swapped for a link
        std::error_code ec;
        const auto size = fs::file_size(path, ec);
        if (a & FILE_ATTRIBUTE_READONLY) SetFileAttributesW(path.c_str(), a & ~FILE_ATTRIBUTE_READONLY);
        if (!DeleteFileW(path.c_str())) return fail("WSMac couldn't delete all of the old copy. Close programs using it and try again.");
        if (!ec) bytes += size;
    }
    const auto dirs = j->value("dirs", json::array());
    for (auto it = dirs.rbegin(); it != dirs.rend(); ++it) {   // deepest first; a folder that isn't empty stays
        fs::path path;
        int i = 0;
        if (in_old(it->get<std::string>(), path, i) && !is_link(path)) RemoveDirectoryW(path.c_str());
    }
    for (const auto& o : old) if (!is_link(o)) RemoveDirectoryW(o.c_str());   // only when empty
    RemoveDirectoryW(from_u8(j->value("from", "")).c_str());   // only when empty
    std::error_code ec;
    fs::remove(move_journal_path(root), ec);
    return {{"ok", true}, {"freed_bytes", bytes}};
}

bool remove_tree_no_follow(const fs::path& path, uint64_t* bytes) {
    const DWORD a = attrs_of(path);
    if (a == INVALID_FILE_ATTRIBUTES) return true;
    if (a & FILE_ATTRIBUTE_REPARSE_POINT)   // the link only, never its target
        return (a & FILE_ATTRIBUTE_DIRECTORY) ? RemoveDirectoryW(path.c_str()) != FALSE : DeleteFileW(path.c_str()) != FALSE;
    if (!(a & FILE_ATTRIBUTE_DIRECTORY)) {
        std::error_code ec;
        const auto size = fs::file_size(path, ec);
        if (a & FILE_ATTRIBUTE_READONLY) SetFileAttributesW(path.c_str(), a & ~FILE_ATTRIBUTE_READONLY);
        if (!DeleteFileW(path.c_str())) return false;
        if (bytes && !ec) *bytes += size;
        return true;
    }
    bool ok = true;
    WIN32_FIND_DATAW d;
    HANDLE h = FindFirstFileW((path / L"*").c_str(), &d);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            const std::wstring name = d.cFileName;
            if (name != L"." && name != L"..") ok = remove_tree_no_follow(path / name, bytes) && ok;
        } while (FindNextFileW(h, &d));
        FindClose(h);
    }
    return RemoveDirectoryW(path.c_str()) != FALSE && ok;
}

} // namespace wsm::runtime
