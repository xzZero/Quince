#pragma once
// Guest-to-Windows interop (P2 D1): the guest asks wsmacd to start an allowlisted Windows app
// with plain arguments. plan_interop is pure; it is the whole security boundary for what runs.
#include "wsm/guest_paths.hpp"
#include "wsm/share_policy.hpp"
#include "wsm/ssh_private_key.hpp"

#include <windows.h>
#include <bcrypt.h>
#include <wincrypt.h>
#include <softpub.h>
#include <wintrust.h>
#include <sddl.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#pragma comment(lib, "bcrypt.lib")
#pragma comment(lib, "crypt32.lib")
#pragma comment(lib, "wintrust.lib")

namespace wsm::runtime {

struct InteropRule {
    std::string name;                         // what the guest types, without ".exe"
    std::wstring exe;                         // absolute path of a real .exe, never a .cmd or .bat
    std::vector<std::string> allowed_flags;   // exact matches only
    bool directories_only = false;            // explorer: a file argument would be opened, i.e. run
    bool microsoft_signed = false;            // launch only through lock_microsoft_signed (H1)
};

struct InteropPlan {
    std::wstring exe;
    std::vector<std::wstring> args;
    bool microsoft_signed = false;            // from the rule
    bool open_folder = false;                 // directories_only: args is one folder, shown with hold_folder (H2)
};

// argv[0] names a rule (case-insensitive, optional ".exe"). Every other argument is an allowed
// flag or a guest path inside a share (shares: empty while sharing is off); relative paths resolve against guest_cwd, which must
// map then. "..", Windows paths, UNC, and characters Windows file names cannot hold are refused.
inline std::variant<InteropPlan, std::string> plan_interop(
    const std::vector<std::string>& argv, const std::string& guest_cwd, const std::vector<InteropRule>& allow,
    const std::vector<Share>& shares, const std::function<bool(const std::wstring&)>& is_directory) {
    if (argv.empty()) return std::string("no command");
    std::string name = argv[0];
    std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (name.size() > 4 && name.compare(name.size() - 4, 4, ".exe") == 0) name.resize(name.size() - 4);
    const auto rule = std::find_if(allow.begin(), allow.end(), [&](const InteropRule& r) { return r.name == name; });
    if (rule == allow.end()) return argv[0] + ": not an allowed Windows program";
    // L-211: the signer check covers the .exe only, not the DLLs beside it or which signed program
    // sits there. Never run it from a folder inside a share macOS can write (an outer one counts).
    // Compared by final path too (share_final_path), so a junction, symlink or 8.3 name on either
    // side is caught. A program folder Windows cannot resolve is refused; a share root it cannot
    // resolve (e.g. a drive not plugged in) is compared as written.
    if (rule->microsoft_signed) {
        const std::filesystem::path folder = std::filesystem::path(rule->exe).parent_path();
        const auto final_folder = share_final_path(folder);
        if (!final_folder) return rule->name + ": Windows can't resolve its program folder";
        for (const auto& s : shares) {
            if (s.access != DriveAccess::ReadWrite) continue;
            Share resolved = s;
            if (const auto root = share_final_path(s.root)) resolved.root = *root;
            if (!share_guest_path({s}, folder).empty() || !share_guest_path({resolved}, *final_folder).empty())
                return rule->name + ": its program folder is in a share macOS can change (" + s.name +
                       "). Make that share read-only to use " + rule->name + " from macOS.";
        }
    }

    // A guest path -> a Windows path inside a share, or nothing.
    const auto map = [&](const std::string& guest) -> std::optional<std::wstring> {
        if (guest.find_first_of("<>\"|?*") != std::string::npos) return std::nullopt;
        std::string normal;   // drop "." segments; guest_to_windows refuses ".." itself
        size_t at = 0;
        while (at <= guest.size()) {
            size_t end = guest.find('/', at);
            if (end == std::string::npos) end = guest.size();
            const std::string seg = guest.substr(at, end - at);
            if (seg != ".") normal += (at ? "/" : "") + seg;
            at = end + 1;
        }
        return guest_to_windows(shares, normal);
    };

    InteropPlan plan;
    plan.exe = rule->exe;
    plan.microsoft_signed = rule->microsoft_signed;
    plan.open_folder = rule->directories_only;
    const auto cwd = map(guest_cwd);   // only to resolve relative paths; never the launch folder (H4)
    for (size_t i = 1; i < argv.size(); ++i) {
        const std::string& a = argv[i];
        if (std::find(rule->allowed_flags.begin(), rule->allowed_flags.end(), a) != rule->allowed_flags.end()) {
            plan.args.emplace_back(a.begin(), a.end());   // ASCII flags
            continue;
        }
        if (a.empty() || a[0] == '-') return a + ": option not allowed for " + rule->name;
        std::optional<std::wstring> win;
        if (a[0] == '/' || a[0] == '~') win = map(a);
        else if (cwd) win = map(guest_cwd + "/" + a);
        if (!win) return a + ": not a path on a shared Windows drive";
        if (rule->directories_only) {
            // explorer.exe's own parser splits on these (H3)
            if (a.find_first_of(",;%=") != std::string::npos) return a + ": " + rule->name + " cannot open this name";
            if (!is_directory(*win)) return a + ": " + rule->name + " opens folders only";
        }
        plan.args.push_back(*win);
    }
    if (rule->directories_only && plan.args.size() != 1) return rule->name + " opens exactly one folder";
    return plan;
}

// A base64 JSON string from the guest, decoded; nullopt when it is not a string, not base64 or
// holds a NUL byte.
inline std::optional<std::string> decode_interop_base64(const nlohmann::json& v) {
    if (!v.is_string()) return std::nullopt;
    const std::string in = v.get<std::string>();
    if (in.empty()) return std::string();
    if (in.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/=") != std::string::npos)
        return std::nullopt;
    DWORD n = 0;
    if (!CryptStringToBinaryA(in.data(), static_cast<DWORD>(in.size()), CRYPT_STRING_BASE64, nullptr, &n, nullptr, nullptr))
        return std::nullopt;
    std::string out(n, '\0');
    if (!CryptStringToBinaryA(in.data(), static_cast<DWORD>(in.size()), CRYPT_STRING_BASE64,
                              reinterpret_cast<BYTE*>(out.data()), &n, nullptr, nullptr))
        return std::nullopt;
    out.resize(n);
    if (out.find('\0') != std::string::npos) return std::nullopt;
    return out;
}

// {"cwd":"<base64>","argv":["<base64>",...]} -> (cwd, argv). Base64 keeps the guest shim free of
// JSON escaping. nullopt on any malformed field.
inline std::optional<std::pair<std::string, std::vector<std::string>>> decode_interop_body(const nlohmann::json& body) {
    const auto& b64 = decode_interop_base64;
    if (!body.is_object() || !body.contains("cwd") || !body.contains("argv") || !body["argv"].is_array()) return std::nullopt;
    auto cwd = b64(body["cwd"]);
    if (!cwd) return std::nullopt;
    std::vector<std::string> argv;
    for (const auto& a : body["argv"]) {
        auto s = b64(a);
        if (!s) return std::nullopt;
        argv.push_back(std::move(*s));
    }
    return std::make_pair(std::move(*cwd), std::move(argv));
}

// Opens path for reading with read-only sharing, so it cannot be replaced, renamed or deleted
// while held, and returns that handle when the file's embedded Authenticode signature is valid
// and its signer is "Microsoft Corporation"; otherwise nullptr. The caller closes the handle after
// the launch. Revocation is not checked (no network); catalog-signed files fail on purpose.
inline HANDLE lock_microsoft_signed(const std::wstring& path) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return nullptr;
    WINTRUST_FILE_INFO info{};
    info.cbStruct = sizeof(info);
    info.pcwszFilePath = path.c_str();
    info.hFile = file;
    WINTRUST_DATA data{};
    data.cbStruct = sizeof(data);
    data.dwUIChoice = WTD_UI_NONE;
    data.fdwRevocationChecks = WTD_REVOKE_NONE;
    data.dwUnionChoice = WTD_CHOICE_FILE;
    data.pFile = &info;
    data.dwStateAction = WTD_STATEACTION_VERIFY;
    data.dwProvFlags = WTD_CACHE_ONLY_URL_RETRIEVAL;
    GUID action = WINTRUST_ACTION_GENERIC_VERIFY_V2;
    bool ok = WinVerifyTrust(nullptr, &action, &data) == ERROR_SUCCESS;
    if (ok) {
        ok = false;
        const auto* signer = WTHelperGetProvSignerFromChain(WTHelperProvDataFromStateData(data.hWVTStateData), 0, FALSE, 0);
        if (signer && signer->csCertChain > 0 && signer->pasCertChain && signer->pasCertChain[0].pCert) {
            wchar_t name[256]{};
            CertGetNameStringW(signer->pasCertChain[0].pCert, CERT_NAME_SIMPLE_DISPLAY_TYPE, 0, nullptr, name, 256);
            ok = wcscmp(name, L"Microsoft Corporation") == 0;
        }
    }
    data.dwStateAction = WTD_STATEACTION_CLOSE;
    WinVerifyTrust(nullptr, &action, &data);
    if (!ok) {
        CloseHandle(file);
        return nullptr;
    }
    return file;
}

// A folder held open for the explorer launch. Without delete sharing it (and, on NTFS, every
// folder above it) cannot be renamed or replaced by a link until the handle is closed.
struct HeldFolder {
    HANDLE handle = nullptr;   // the caller closes it after the launch
    std::wstring path;         // the final path, e.g. H:\proj, as Windows resolved it
};

// Opens path as a folder, without following a link (H2). Refused: a file, a reparse point
// (junction, symlink), or a path whose final form differs from path, i.e. a link above it.
inline std::variant<HeldFolder, std::string> hold_folder(const std::wstring& path) {
    // FILE_LIST_DIRECTORY: a handle with attribute access only takes no part in share checks.
    HANDLE h = CreateFileW(path.c_str(), FILE_LIST_DIRECTORY | FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                           FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (h == INVALID_HANDLE_VALUE) return std::string("cannot open the folder");
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(h, &info) || !(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ||
        (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
        CloseHandle(h);
        return std::string("not a plain folder");
    }
    std::wstring final_path(32768, L'\0');
    const DWORD n = GetFinalPathNameByHandleW(h, final_path.data(), 32768, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    final_path.resize(n < 32768 ? n : 0);
    const auto trim = [](std::wstring p) {   // "H:\proj\" -> "H:\proj"; "H:\" stays
        while (p.size() > 3 && p.back() == L'\\') p.pop_back();
        return p;
    };
    if (final_path.rfind(L"\\\\?\\", 0) == 0) final_path.erase(0, 4);
    if (final_path.size() < 3 || final_path[1] != L':' || _wcsicmp(trim(final_path).c_str(), trim(path).c_str()) != 0) {
        CloseHandle(h);
        return std::string("the path goes through a link");
    }
    return HeldFolder{h, trim(final_path)};
}

// Where VS Code's Code.exe may be, in order: the per-user and per-machine install folders, then
// the App Paths registration. Never PATH: a guest can write files into a shared PATH folder.
inline std::vector<std::wstring> code_exe_candidates() {
    std::vector<std::wstring> out;
    const auto env = [](const wchar_t* name) {
        wchar_t buf[MAX_PATH]{};
        const DWORD n = GetEnvironmentVariableW(name, buf, MAX_PATH);
        return n && n < MAX_PATH ? std::filesystem::path(buf) : std::filesystem::path();
    };
    if (const auto base = env(L"LOCALAPPDATA"); base.is_absolute())
        out.push_back((base / L"Programs" / L"Microsoft VS Code" / L"Code.exe").wstring());
    if (const auto base = env(L"ProgramFiles"); base.is_absolute())
        out.push_back((base / L"Microsoft VS Code" / L"Code.exe").wstring());
    for (HKEY hive : {HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE}) {
        wchar_t value[MAX_PATH]{};
        DWORD size = sizeof(value);
        if (RegGetValueW(hive, L"Software\\Microsoft\\Windows\\CurrentVersion\\App Paths\\Code.exe", nullptr,
                         RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ, nullptr, value, &size) != ERROR_SUCCESS)
            continue;
        std::wstring v = value;
        if (v.size() >= 2 && v.front() == L'"' && v.back() == L'"') v = v.substr(1, v.size() - 2);
        const std::filesystem::path p(v);
        if (p.is_absolute() && _wcsicmp(p.filename().c_str(), L"Code.exe") == 0) out.push_back(p.wstring());
    }
    return out;
}

// The built-in rules whose program exists on this PC. code: the first Code.exe among
// code_exe_candidates() (never code.cmd, which would run through cmd.exe), checked for
// Microsoft's signature at launch. explorer: %WINDIR%\explorer.exe.
inline std::vector<InteropRule> default_interop_rules() {
    std::vector<InteropRule> rules;
    for (const auto& exe : code_exe_candidates()) {
        std::error_code ec;
        if (!std::filesystem::is_regular_file(exe, ec)) continue;
        rules.push_back({"code", exe, {"-n", "-r", "-g"}, false, true});
        break;
    }
    wchar_t windir[MAX_PATH]{};
    const UINT n = GetSystemWindowsDirectoryW(windir, MAX_PATH);
    if (n && n < MAX_PATH) rules.push_back({"explorer", (std::filesystem::path(windir) / L"explorer.exe").wstring(), {}, true});
    return rules;
}

// The guest's own token for /api/interop/exec: 32 lowercase hex in <root>\runtime\config\interop-token,
// readable by the current account only. Separate from the API token, which never reaches the guest.
// Returns "" when it cannot be read or created. A file that exists but cannot be read is never
// deleted (L6); a new file is created with CREATE_NEW, and if another process wins that race its
// token is read instead.
inline std::string create_interop_token_file(const std::filesystem::path& path);
inline std::string load_or_create_interop_token(const std::string& root) {
    namespace fs = std::filesystem;
    const fs::path path = fs::path(root) / "runtime" / "config" / "interop-token";
    enum class State { Absent, Valid, Invalid, Unreadable };
    const auto read = [&](std::string& t) {
        std::error_code ec;
        const bool exists = fs::exists(path, ec);
        if (ec) return State::Unreadable;
        if (!exists) return State::Absent;
        std::ifstream in(path, std::ios::binary);
        if (!in) return State::Unreadable;
        std::string all(std::istreambuf_iterator<char>(in), {});
        if (in.bad()) return State::Unreadable;
        while (!all.empty() && (all.back() == '\n' || all.back() == '\r')) all.pop_back();
        if (all.size() != 32 || all.find_first_not_of("0123456789abcdef") != std::string::npos) return State::Invalid;
        t = all;
        return State::Valid;
    };
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    for (int attempt = 0; attempt < 3; ++attempt) {
        std::string t;
        switch (read(t)) {
        case State::Valid: return restrict_to_current_account(path) ? t : std::string();   // M4: re-applied on every reuse
        case State::Unreadable: return {};
        case State::Invalid:
            // Maybe another process is still writing it: look again before replacing it.
            if (attempt < 2) { Sleep(50); continue; }
            fs::remove(path, ec);
            break;
        case State::Absent: break;
        }
        std::string created = create_interop_token_file(path);
        if (!created.empty()) return created;
        if (GetLastError() != ERROR_FILE_EXISTS) return {};
        Sleep(50);   // another process created it first: read its token
    }
    return {};
}

// Creates path with CREATE_NEW and an owner-only DACL, and writes a new token. "" on failure, with
// GetLastError() == ERROR_FILE_EXISTS when the file was already there.
inline std::string create_interop_token_file(const std::filesystem::path& path) {
    namespace fs = std::filesystem;
    std::error_code ec;
    unsigned char bytes[16];
    if (!BCRYPT_SUCCESS(BCryptGenRandom(nullptr, bytes, sizeof(bytes), BCRYPT_USE_SYSTEM_PREFERRED_RNG))) return {};
    static constexpr char kHex[] = "0123456789abcdef";
    std::string t;
    for (unsigned char b : bytes) { t += kHex[b >> 4]; t += kHex[b & 15]; }
    // M4: owner-only from the moment the file exists ("FA" for the current user, protected DACL).
    HANDLE token = nullptr;
    std::wstring sddl;
    if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
        unsigned char user[256];
        DWORD size = 0;
        wchar_t* sid = nullptr;
        if (GetTokenInformation(token, TokenUser, user, sizeof(user), &size) &&
            ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER*>(user)->User.Sid, &sid)) {
            sddl = L"D:P(A;;FA;;;" + std::wstring(sid) + L")";
            LocalFree(sid);
        }
        CloseHandle(token);
    }
    PSECURITY_DESCRIPTOR sd = nullptr;
    if (sddl.empty() || !ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1, &sd, nullptr)) return {};
    SECURITY_ATTRIBUTES sa{sizeof(sa), sd, FALSE};
    HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, &sa, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    const DWORD create_error = GetLastError();
    LocalFree(sd);
    if (file == INVALID_HANDLE_VALUE) { SetLastError(create_error); return {}; }
    DWORD written = 0;
    const bool ok = WriteFile(file, t.data(), static_cast<DWORD>(t.size()), &written, nullptr) && written == t.size();
    CloseHandle(file);
    if (!ok || !restrict_to_current_account(path)) {   // the check confirms the DACL
        fs::remove(path, ec);
        SetLastError(ERROR_WRITE_FAULT);
        return {};
    }
    return t;
}

} // namespace wsm::runtime
