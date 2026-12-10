// Guest-to-Windows interop (P2 D1): the allowlist plan (pure, no process is started), the body
// decoding, and the router rules for the one route the guest may reach.
#include "wsm/api_router.hpp"
#include "wsm/interop.hpp"
#include "wsm/runtime_storage.hpp"

#include <windows.h>
#include <aclapi.h>

#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <string>
#include <variant>
#include <vector>

#define CHECK(cond) do { \
    if (!(cond)) { \
        std::cerr << "CHECK FAILED at line " << __LINE__ << ": " #cond "\n"; \
        return 1; \
    } \
} while (0)

using wsm::runtime::InteropPlan;
using wsm::runtime::InteropRule;
using Headers = std::map<std::string, std::string>;

namespace {

const std::vector<InteropRule> kRules = {
    {"code", L"C:\\VS Code\\Code.exe", {"-n", "-r", "-g"}, false},
    {"explorer", L"C:\\Windows\\explorer.exe", {}, true},
};
const std::vector<wsm::runtime::Share> kShares = {{"C", L"C:\\", wsm::runtime::DriveAccess::ReadOnly},
                                                  {"H", L"H:\\", wsm::runtime::DriveAccess::ReadWrite},
                                                  {"proj", L"D:\\Code\\proj", wsm::runtime::DriveAccess::ReadWrite}};
bool is_dir(const std::wstring& p) { return p.find(L".txt") == std::wstring::npos; }   // files end in .txt here

std::variant<InteropPlan, std::string> plan(std::vector<std::string> argv, const std::string& cwd = "/Volumes/H/proj") {
    return wsm::runtime::plan_interop(argv, cwd, kRules, kShares, is_dir);
}
bool ok(const std::variant<InteropPlan, std::string>& p) { return std::holds_alternative<InteropPlan>(p); }
const InteropPlan& P(const std::variant<InteropPlan, std::string>& p) { return std::get<InteropPlan>(p); }

wsm::http::HttpRequest req(const std::string& path, Headers h, std::string body = "{}") {
    wsm::http::HttpRequest r;
    r.method = "POST";
    r.path = path;
    h["content-type"] = "application/json";
    r.headers = std::move(h);
    r.body = std::move(body);
    return r;
}

// A protected DACL with one ACE: the current user.
bool owner_only(const std::filesystem::path& p) {
    std::wstring name = p.wstring();
    PACL dacl = nullptr;
    PSECURITY_DESCRIPTOR sd = nullptr;
    if (GetNamedSecurityInfoW(name.data(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr, &dacl, nullptr, &sd) != ERROR_SUCCESS)
        return false;
    SECURITY_DESCRIPTOR_CONTROL control{};
    DWORD revision = 0;
    ACL_SIZE_INFORMATION info{};
    void* ace = nullptr;
    bool ok = dacl && GetSecurityDescriptorControl(sd, &control, &revision) && (control & SE_DACL_PROTECTED) &&
              GetAclInformation(dacl, &info, sizeof(info), AclSizeInformation) && info.AceCount == 1 && GetAce(dacl, 0, &ace);
    if (ok) {
        HANDLE token = nullptr;
        OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token);
        unsigned char buf[256];
        DWORD size = 0;
        ok = GetTokenInformation(token, TokenUser, buf, sizeof(buf), &size) &&
             EqualSid(reinterpret_cast<TOKEN_USER*>(buf)->User.Sid, &static_cast<ACCESS_ALLOWED_ACE*>(ace)->SidStart);
        CloseHandle(token);
    }
    LocalFree(sd);
    return ok;
}

} // namespace

static int run() {
    auto dot = plan({"code", "."});
    CHECK(ok(dot) && P(dot).exe == L"C:\\VS Code\\Code.exe" && P(dot).args == std::vector<std::wstring>{L"H:\\proj"});
    CHECK(!P(dot).open_folder && P(plan({"explorer", "."})).open_folder);
    auto n = plan({"code.exe", "-n", "/Volumes/C/x"});
    CHECK(ok(n) && P(n).args == (std::vector<std::wstring>{L"-n", L"C:\\x"}));
    CHECK(ok(plan({"CODE.EXE", "."})));
    CHECK(ok(plan({"code", "sub/dir"})) && P(plan({"code", "sub/dir"})).args[0] == L"H:\\proj\\sub\\dir");
    CHECK(ok(plan({"code"})));
    CHECK(ok(plan({"explorer", "."})));
    CHECK(ok(plan({"explorer.exe", "/Volumes/C/x"})));

    CHECK(!ok(plan({"code", "--install-extension", "x"})));      // flag not allowlisted
    CHECK(!ok(plan({"code", "-oProxyCommand=calc"})));
    CHECK(!ok(plan({"code", "/etc/passwd"})));                     // not a Windows drive path
    CHECK(!ok(plan({"code", "/Volumes/Z/x"})));                    // Z not shared
    CHECK(!ok(plan({"cmd.exe", "/c", "calc"})));                   // not allowlisted
    CHECK(!ok(plan({"cmd", "/c", "calc"})));
    CHECK(!ok(plan({"code.cmd", "."})));
    CHECK(!ok(plan({"code", "/Volumes/C/a/../../b"})));            // no ".."
    CHECK(!ok(plan({"code", "../x"})));
    CHECK(!ok(plan({"code", "\\\\server\\share"})));               // UNC
    CHECK(!ok(plan({"code", "C:\\Windows"})));                     // Windows paths are not guest paths
    CHECK(!ok(plan({"code", "a\"b"})));                            // quote in a name
    CHECK(!ok(plan({"code", "."}, "/etc")));                       // cwd must map for relative paths
    CHECK(ok(plan({"code", "/Volumes/C/x"}, "/etc")));             // absolute paths need no cwd
    CHECK(!ok(plan({"explorer", "/Volumes/C/run.txt"})));          // explorer opens folders only: a file would run
    CHECK(!ok(plan({"explorer", "-n"})));
    // H3: explorer's own parser splits on these; and it opens exactly one folder.
    for (const char* bad : {"/Volumes/H/a,b", "/Volumes/H/a;b", "/Volumes/H/%windir%", "/Volumes/H/a=b"})
        CHECK(!ok(plan({"explorer", bad})));
    CHECK(ok(plan({"code", "/Volumes/H/a,b=c"})));                 // code takes them as plain names
    CHECK(!ok(plan({"explorer"})));
    CHECK(!ok(plan({"explorer", "/Volumes/H/a", "/Volumes/H/b"})));
    CHECK(!ok(plan({})));
    CHECK(!ok(plan({""})));
    CHECK(!ok(wsm::runtime::plan_interop({"code", "."}, "/Volumes/H/proj", kRules, {}, is_dir)));   // sharing off
    {   // L-211: the signer check does not cover the DLLs beside Code.exe, so never run a signed
        // program from a folder macOS can write: inside any read-write share, also an outer one.
        using wsm::runtime::DriveAccess;
        const std::vector<InteropRule> user_code = {
            {"code", L"C:\\Users\\u\\AppData\\Local\\Programs\\Microsoft VS Code\\Code.exe", {"-n"}, false, true},
            {"explorer", L"C:\\Windows\\explorer.exe", {}, true}};
        const auto with = [&](std::vector<wsm::runtime::Share> s, const char* name = "code") {
            s.push_back({"H", L"H:\\", DriveAccess::ReadWrite});
            return wsm::runtime::plan_interop({name, "/Volumes/H"}, "/Volumes/H", user_code, s, is_dir);
        };
        CHECK(ok(with({{"C", L"C:\\", DriveAccess::ReadOnly}})));
        CHECK(ok(with({{"other", L"C:\\Users\\u2", DriveAccess::ReadWrite}})));
        CHECK(ok(with({{"Prog", L"C:\\Users\\u\\AppData\\Local\\Programs\\Microsoft VS Code 2", DriveAccess::ReadWrite}})));
        const auto refused = with({{"C", L"C:\\", DriveAccess::ReadWrite}});
        CHECK(!ok(refused) && std::get<std::string>(refused).find("read-only") != std::string::npos);
        CHECK(!ok(with({{"c", L"c:\\users\\U", DriveAccess::ReadWrite}})));                     // without case
        CHECK(!ok(with({{"C", L"C:\\", DriveAccess::ReadWrite}, {"app", L"C:\\Users\\u\\AppData", DriveAccess::ReadOnly}})));
        CHECK(ok(with({{"C", L"C:\\", DriveAccess::ReadWrite}}, "explorer")));   // %WINDIR% is not the user's to write
    }
    {   // L-211 by final path: a share or VS Code's folder reached through a junction or an 8.3 name.
        namespace fs = std::filesystem;
        using wsm::runtime::DriveAccess;
        const fs::path t = fs::path(wsm::runtime::share_final_path(fs::temp_directory_path()).value()) /
                           ("wsmac-interop-l211-" + std::to_string(GetCurrentProcessId()));
        std::error_code ec;
        fs::remove_all(t, ec);
        fs::create_directories(t / "real" / "Microsoft VS Code");
        fs::create_directories(t / "link");
        fs::create_directories(t / "other");
        std::ofstream(t / "real" / "Microsoft VS Code" / "Code.exe") << "x";
        CHECK(wsm::runtime::make_junction(t / "link", t / "real"));
        const auto plan_with = [&](const fs::path& exe, const fs::path& share_root) {
            const std::vector<InteropRule> rules = {{"code", exe.wstring(), {}, false, true}};
            const std::vector<wsm::runtime::Share> shares = {{"H", L"H:\\", DriveAccess::ReadWrite},
                                                             {"s", share_root, DriveAccess::ReadWrite}};
            return wsm::runtime::plan_interop({"code", "/Volumes/H"}, "/Volumes/H", rules, shares, is_dir);
        };
        const fs::path vscode = t / "real" / "Microsoft VS Code";
        const fs::path real_exe = vscode / "Code.exe";
        const bool other_ok = ok(plan_with(real_exe, t / "other"));
        const bool share_via_junction = ok(plan_with(real_exe, t / "link"));                            // the share is the junction
        const bool exe_via_junction = ok(plan_with(t / "link" / "Microsoft VS Code" / "Code.exe", vscode));   // Code.exe through it
        wchar_t shortname[MAX_PATH]{};
        const DWORD n = GetShortPathNameW(vscode.c_str(), shortname, MAX_PATH);
        const bool has_short = n > 0 && n < MAX_PATH && fs::path(shortname).filename() != vscode.filename();
        const bool short_share = has_short && ok(plan_with(real_exe, shortname));
        const bool short_exe = has_short && ok(plan_with(fs::path(shortname) / "Code.exe", vscode));
        RemoveDirectoryW((t / "link").c_str());   // the junction itself, never its target's files
        fs::remove_all(t, ec);
        CHECK(other_ok);
        CHECK(!share_via_junction);
        CHECK(!exe_via_junction);
        if (has_short) CHECK(!short_share && !short_exe);
        else std::cout << "no 8.3 names in the temp folder: the 8.3 case of L-211 is skipped\n";
    }

    // Body: base64 cwd and argv; anything else is an error.
    auto body = wsm::runtime::decode_interop_body(nlohmann::json{{"cwd", "L3RtcC94"}, {"argv", {"Y29kZQ==", "Lg=="}}});
    CHECK(body && body->first == "/tmp/x" && body->second == (std::vector<std::string>{"code", "."}));
    CHECK(!wsm::runtime::decode_interop_body(nlohmann::json{{"cwd", "L3RtcC94"}}));
    CHECK(!wsm::runtime::decode_interop_body(nlohmann::json{{"cwd", "L3RtcC94"}, {"argv", {7}}}));
    CHECK(!wsm::runtime::decode_interop_body(nlohmann::json{{"cwd", "!!!"}, {"argv", nlohmann::json::array()}}));

    // Router: the guest host and the interop token reach only the guest route; the API token never does.
    const std::string api(64, 'a'), guest(32, 'b');
    wsm::http::ApiRouter r(api, 17521);
    wsm::http::Route exec{"POST", "/api/interop/exec", [](const wsm::http::HttpRequest&, const nlohmann::json&) {
        return wsm::http::json_response(200, {{"ok", true}}); }, std::chrono::milliseconds(2000), false, false};
    exec.guest_reachable = true;
    exec.guest_token = guest;
    r.add(std::move(exec));
    r.add({"POST", "/api/vm/status", [](const wsm::http::HttpRequest&, const nlohmann::json&) {
        return wsm::http::json_response(200, {{"ok", true}}); }, std::chrono::milliseconds(2000), false});
    const std::string gh = "10.0.2.2:17521", lh = "127.0.0.1:17521";
    // Stand-in for P1's peer_is_guest (H5): here a request to 10.0.2.2 counts as the guest's.
    r.set_guest_detector([](const wsm::http::HttpRequest& q) { return q.header("host").rfind("10.0.2.2:", 0) == 0; });
    CHECK(r.dispatch(req("/api/interop/exec", {{"host", gh}, {"authorization", "Bearer " + guest}})).status == 200);
    CHECK(r.dispatch(req("/api/interop/exec", {{"host", lh}, {"authorization", "Bearer " + guest}})).status == 200);
    CHECK(r.dispatch(req("/api/interop/exec", {{"host", gh}})).status == 401);
    CHECK(r.dispatch(req("/api/interop/exec", {{"host", gh}, {"authorization", "Bearer " + api}})).status == 401);
    CHECK(r.dispatch(req("/api/interop/exec", {{"host", gh}, {"authorization", "Bearer " + guest.substr(1)}})).status == 401);
    CHECK(r.dispatch(req("/api/interop/exec", {{"host", "evil.example:17521"}, {"authorization", "Bearer " + guest}})).status == 403);
    CHECK(r.dispatch(req("/api/interop/exec", {{"host", "10.0.2.2:80"}, {"authorization", "Bearer " + guest}})).status == 403);
    CHECK(r.dispatch(req("/api/interop/exec", {{"host", gh}, {"origin", "http://10.0.2.2:17521"}, {"authorization", "Bearer " + guest}})).status == 403);
    CHECK(r.dispatch(req("/api/interop/exec", {{"host", lh}, {"origin", "http://127.0.0.1:17521"}, {"authorization", "Bearer " + guest}})).status == 403);
    CHECK(r.dispatch(req("/api/vm/status", {{"host", gh}, {"authorization", "Bearer " + api}})).status == 403);
    CHECK(r.dispatch(req("/api/vm/status", {{"host", lh}, {"authorization", "Bearer " + guest}})).status == 401);
    CHECK(r.dispatch(req("/api/vm/status", {{"host", lh}, {"authorization", "Bearer " + api}})).status == 200);

    // The token file: 32 lowercase hex, stable, separate from the API token.
    const auto root = std::filesystem::temp_directory_path() / ("wsmac-interop-" + std::to_string(GetCurrentProcessId()));
    const auto t1 = wsm::runtime::load_or_create_interop_token(root.string());
    CHECK(t1.size() == 32 && t1.find_first_not_of("0123456789abcdef") == std::string::npos);
    CHECK(wsm::runtime::load_or_create_interop_token(root.string()) == t1);
    const auto token_file = root / "runtime" / "config" / "interop-token";
    CHECK(std::filesystem::exists(token_file));
    CHECK(owner_only(token_file));
    {   // M4: a reused token file gets its owner-only DACL back.
        std::wstring name = token_file.wstring();
        EXPLICIT_ACCESSW everyone{};
        everyone.grfAccessPermissions = GENERIC_READ;
        everyone.grfAccessMode = GRANT_ACCESS;
        everyone.Trustee.TrusteeForm = TRUSTEE_IS_NAME;
        everyone.Trustee.ptstrName = const_cast<LPWSTR>(L"Everyone");
        PACL acl = nullptr;
        CHECK(SetEntriesInAclW(1, &everyone, nullptr, &acl) == ERROR_SUCCESS);
        CHECK(SetNamedSecurityInfoW(name.data(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION | UNPROTECTED_DACL_SECURITY_INFORMATION,
                                    nullptr, nullptr, acl, nullptr) == ERROR_SUCCESS);
        LocalFree(acl);
        CHECK(!owner_only(token_file));
        CHECK(wsm::runtime::load_or_create_interop_token(root.string()) == t1);
        CHECK(owner_only(token_file));
    }
    {   // L6: a token file that cannot be read (here: locked) is neither deleted nor replaced.
        HANDLE lock = CreateFileW(token_file.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        CHECK(lock != INVALID_HANDLE_VALUE);
        CHECK(wsm::runtime::load_or_create_interop_token(root.string()).empty());
        CloseHandle(lock);
        CHECK(wsm::runtime::load_or_create_interop_token(root.string()) == t1);
    }
    std::error_code ec;
    std::filesystem::remove_all(root, ec);

    // Owner's share policy: paths inside a folder share map to its folder; the rest of that drive does not.
    CHECK(ok(plan({"code", "/Volumes/proj/src"})) && P(plan({"code", "/Volumes/proj/src"})).args[0] == L"D:\\Code\\proj\\src");
    CHECK(ok(plan({"code", "x"}, "~/Windows/proj")) && P(plan({"code", "x"}, "~/Windows/proj")).args[0] == L"D:\\Code\\proj\\x");
    CHECK(!ok(plan({"code", "/Volumes/D/Code"})));                  // D: itself is not shared

    // H1: Code.exe never comes from PATH. A guest could plant bin\code.cmd and Code.exe in a
    // user-writable PATH folder through WebDAV.
    {
        const auto plant = std::filesystem::temp_directory_path() / ("wsmac-plant-" + std::to_string(GetCurrentProcessId()));
        std::filesystem::create_directories(plant / "bin");
        std::ofstream(plant / "bin" / "code.cmd") << "@echo off\r\n";
        wchar_t self[MAX_PATH]{};
        GetModuleFileNameW(nullptr, self, MAX_PATH);
        std::filesystem::copy_file(self, plant / "Code.exe");
        struct RestoreEnv {   // the later checks run cmd.exe through PATH
            std::wstring path = _wgetenv(L"PATH"), local = _wgetenv(L"LOCALAPPDATA"), pf = _wgetenv(L"ProgramFiles");
            ~RestoreEnv() {
                _wputenv_s(L"PATH", path.c_str());
                _wputenv_s(L"LOCALAPPDATA", local.c_str());
                _wputenv_s(L"ProgramFiles", pf.c_str());
            }
        } restore;
        _wputenv_s(L"PATH", (plant / "bin").wstring().c_str());
        _wputenv_s(L"LOCALAPPDATA", plant.wstring().c_str());
        _wputenv_s(L"ProgramFiles", plant.wstring().c_str());
        for (const auto& rule : wsm::runtime::default_interop_rules()) {
            CHECK(rule.exe.find(plant.wstring()) == std::wstring::npos);
            if (rule.name == "code") CHECK(rule.microsoft_signed);
        }
        // An unsigned Code.exe where VS Code installs per user is found, but never passes the check.
        std::filesystem::create_directories(plant / "Programs" / "Microsoft VS Code");
        std::filesystem::copy_file(self, plant / "Programs" / "Microsoft VS Code" / "Code.exe");
        const auto c = wsm::runtime::code_exe_candidates();
        CHECK(!c.empty() && c[0] == (plant / "Programs" / "Microsoft VS Code" / "Code.exe").wstring());
        CHECK(wsm::runtime::lock_microsoft_signed(c[0]) == nullptr);
        CHECK(wsm::runtime::lock_microsoft_signed(self) == nullptr);                       // unsigned
#ifdef WSMAC_OTHER_SIGNED
        CHECK(wsm::runtime::lock_microsoft_signed(WSMAC_OTHER_SIGNED) == nullptr);         // signed, not Microsoft
#endif
        wchar_t x86[MAX_PATH]{};
        if (GetEnvironmentVariableW(L"ProgramFiles(x86)", x86, MAX_PATH)) {
            const auto edge = std::filesystem::path(x86) / "Microsoft" / "Edge" / "Application" / "msedge.exe";
            if (std::filesystem::exists(edge)) {
                const auto copy = plant / "signed.exe";   // a copy keeps its embedded signature
                std::filesystem::copy_file(edge, copy);
                HANDLE h = wsm::runtime::lock_microsoft_signed(copy.wstring());
                CHECK(h != nullptr);
                // Held: the file cannot be swapped between the check and the launch.
                CHECK(!MoveFileExW(copy.c_str(), (plant / "moved.exe").c_str(), 0));
                CHECK(!DeleteFileW(copy.c_str()));
                CHECK(CreateFileW(copy.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                  OPEN_EXISTING, 0, nullptr) == INVALID_HANDLE_VALUE);
                CloseHandle(h);
                CHECK(DeleteFileW(copy.c_str()));
                // A held program still starts (in place: msedge.exe needs its folder; suspended, then killed).
                HANDLE held = wsm::runtime::lock_microsoft_signed(edge.wstring());
                CHECK(held != nullptr);
                STARTUPINFOW si{};
                si.cb = sizeof(si);
                PROCESS_INFORMATION pi{};
                std::wstring line = L"\"" + edge.wstring() + L"\"";
                const BOOL started = CreateProcessW(edge.c_str(), line.data(), nullptr, nullptr, FALSE, CREATE_SUSPENDED, nullptr,
                                                    nullptr, &si, &pi);
                if (!started) std::cerr << "CreateProcessW error " << GetLastError() << "\n";
                CloseHandle(held);
                CHECK(started);
                TerminateProcess(pi.hProcess, 0);
                WaitForSingleObject(pi.hProcess, 5000);
                CloseHandle(pi.hThread);
                CloseHandle(pi.hProcess);
                const auto bad = plant / "tampered.exe";   // one flipped byte inside the signed image
                std::filesystem::copy_file(edge, bad);
                {
                    std::fstream f(bad, std::ios::in | std::ios::out | std::ios::binary);
                    f.seekg(4096);
                    char b = 0;
                    f.read(&b, 1);
                    f.seekp(4096);
                    b = static_cast<char>(b ^ 0x5a);
                    f.write(&b, 1);
                }
                CHECK(wsm::runtime::lock_microsoft_signed(bad.wstring()) == nullptr);
            } else {
                std::cout << "msedge.exe not found: the positive signer check is skipped\n";
            }
        }
        std::error_code ec2;
        std::filesystem::remove_all(plant, ec2);
    }

    // H2: explorer gets a folder that is held open, is no link, and has no link above it.
    {
        namespace fs = std::filesystem;
        const auto base = fs::temp_directory_path() / ("wsmac-hold-" + std::to_string(GetCurrentProcessId()));
        fs::create_directories(base / "real" / "inner");
        std::ofstream(base / "real" / "file.txt") << "x";
        const std::wstring junction_cmd = L"cmd /c mklink /J \"" + (base / "link").wstring() + L"\" \"" +
                                          (base / "real").wstring() + L"\" >NUL";
        CHECK(_wsystem(junction_cmd.c_str()) == 0 && fs::exists(base / "link" / "inner"));
        const auto canonical = [](const fs::path& p) {
            HANDLE h = CreateFileW(p.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                   nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
            std::wstring out(32768, L'\0');
            out.resize(GetFinalPathNameByHandleW(h, out.data(), 32768, VOLUME_NAME_DOS));
            CloseHandle(h);
            return out.substr(4);   // drop the \\?\ prefix
        };
        const std::wstring inner = canonical(base / "real" / "inner");   // the temp folder may itself be a short name

        auto held = wsm::runtime::hold_folder(inner);
        CHECK(std::holds_alternative<wsm::runtime::HeldFolder>(held));
        auto& f = std::get<wsm::runtime::HeldFolder>(held);
        CHECK(_wcsicmp(f.path.c_str(), inner.c_str()) == 0);
        const std::wstring real = fs::path(inner).parent_path().wstring();
        CHECK(!MoveFileExW(inner.c_str(), (real + L"\\moved").c_str(), 0));               // the folder stays put
        CHECK(!MoveFileExW(real.c_str(), (real + L"-moved").c_str(), 0));                 // and so does its parent
        CloseHandle(f.handle);
        CHECK(MoveFileExW(inner.c_str(), (real + L"\\moved").c_str(), 0));
        CHECK(MoveFileExW((real + L"\\moved").c_str(), inner.c_str(), 0));

        const std::wstring link = fs::path(real).parent_path().wstring() + L"\\link";
        CHECK(std::holds_alternative<std::string>(wsm::runtime::hold_folder(link)));                // a junction
        CHECK(std::holds_alternative<std::string>(wsm::runtime::hold_folder(link + L"\\inner")));   // below one
        CHECK(std::holds_alternative<std::string>(wsm::runtime::hold_folder(real + L"\\file.txt"))); // a file
        CHECK(std::holds_alternative<std::string>(wsm::runtime::hold_folder(real + L"\\missing")));
        RemoveDirectoryW(link.c_str());   // the junction only, never its target
        std::error_code ec3;
        fs::remove_all(base, ec3);
    }
    return 0;
}

int main() {
    const int rc = run();
    if (rc == 0) std::cout << "wsmac_interop_tests passed\n";
    return rc;
}
