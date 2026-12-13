// A6: the headless app pipeline. check_install_source refuses untrusted paths (outside a share,
// protected, wrong kind, symlink judged by target) and makes a shell-safe remote name; a full
// install runs through the fake ssh: the package bytes go over stdin from the checked fd, the
// install command is WSMac beta.1's, APP lines fill the registry, and a bad bundle id is skipped.
#include "wsm/app_installer.hpp"
#include "wsm/guest_link.hpp"
#include "wsm/share_policy.hpp"

#include <fcntl.h>
#include <map>
#include <nlohmann/json.hpp>

#include <sys/stat.h>
#include <unistd.h>

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <mutex>
#include <string>
#include <thread>
#include <variant>
#include <vector>

#define CHECK(cond) do { \
    if (!(cond)) { \
        std::cerr << "CHECK FAILED at line " << __LINE__ << ": " #cond "\n"; \
        return 1; \
    } \
} while (0)

namespace fs = std::filesystem;
using namespace std::chrono_literals;
using namespace wsm::runtime;

namespace {

std::string slurp(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), {});
}

template <class F> bool eventually(F f, std::chrono::milliseconds limit = 20s) {
    const auto end = std::chrono::steady_clock::now() + limit;
    while (std::chrono::steady_clock::now() < end) {
        if (f()) return true;
        std::this_thread::sleep_for(10ms);
    }
    return f();
}

// The fake's log split into calls: each "pid:" line starts one.
std::vector<std::string> calls_of(const std::string& log) {
    std::vector<std::string> out;
    for (size_t at = log.find("pid:"); at != std::string::npos;) {
        const size_t next = log.find("\npid:", at);
        out.push_back(log.substr(at, next == std::string::npos ? std::string::npos : next + 1 - at));
        at = next == std::string::npos ? next : next + 1;
    }
    return out;
}

std::vector<std::string> args_of(const std::string& call) {
    std::vector<std::string> a;
    size_t pos = 0;
    const std::string head = call.substr(0, call.find("--stdin--"));
    while ((pos = head.find("arg:", pos)) != std::string::npos) {
        const size_t nl = head.find('\n', pos);
        a.push_back(head.substr(pos + 4, nl - pos - 4));
        pos = nl;
    }
    return a;
}

bool starts(const std::string& s, const std::string& p) { return s.rfind(p, 0) == 0; }

} // namespace

static int run(const fs::path& tmp) {
    const fs::path home = tmp / "home", S = tmp / "S", root = tmp / "root";
    fs::create_directories(home / ".ssh");
    fs::create_directories(S);
    fs::create_directories(root);
    setenv("HOME", home.c_str(), 1);
    setenv("QUINCE_ROOT", root.c_str(), 1);
    const std::vector<Share> shares{{"S", fs::canonical(S), DriveAccess::ReadWrite}};
    const auto prot = share_protected_paths(root, tmp / "bin", tmp / "ui");
    const std::string dmg_bytes = "DMG-BYTES\x01\x02 payload";
    for (const char* n : {"My App (1).dmg", "a;rm -rf ~;$(id)`x`.dmg", "notes.txt", "Fake.app", "x.zip", "Tool 2.tar.gz",
                          "Xcode.xip", "setup.exe"})
        std::ofstream(S / n) << dmg_bytes;
    std::ofstream(tmp / "outside.dmg") << "x";
    std::ofstream(home / ".ssh" / "x.dmg") << "x";

    {   // check_install_source and install_kind_of: the brief's cases (`protected` is a keyword: prot)
        auto ok = std::get<InstallSource>(check_install_source((S / "My App (1).dmg").string(), false, shares, prot));
        CHECK(ok.kind == InstallKind::Dmg && ok.remote_name == "My_App__1_.dmg");
        auto evil = std::get<InstallSource>(check_install_source((S / "a;rm -rf ~;$(id)`x`.dmg").string(), false, shares, prot));
        CHECK(evil.remote_name.find_first_of(";$`() ") == std::string::npos);                      // no shell injection
        CHECK(std::holds_alternative<std::string>(check_install_source((tmp / "outside.dmg").string(), false, shares, prot)));
        CHECK(std::holds_alternative<InstallSource>(check_install_source((tmp / "outside.dmg").string(), true, shares, prot)));
        CHECK(std::holds_alternative<std::string>(check_install_source((S / "notes.txt").string(), true, shares, prot)));
        CHECK(std::holds_alternative<std::string>(check_install_source((S / "Fake.app").string(), true, shares, prot)));   // a file, not a dir
        fs::create_symlink(tmp / "outside.dmg", S / "link.dmg");
        CHECK(std::holds_alternative<std::string>(check_install_source((S / "link.dmg").string(), false, shares, prot)));  // judged by target
        CHECK(std::holds_alternative<std::string>(check_install_source((home / ".ssh/x.dmg").string(), true, shares, prot))); // protected
        CHECK(std::holds_alternative<std::string>(check_install_source("rel/x.dmg", true, shares, prot)));
        CHECK(std::get<InstallSource>(check_install_source((S / "x.zip").string(), true, shares, prot)).kind == InstallKind::Archive);
        CHECK(std::get<InstallSource>(check_install_source((S / "Tool 2.tar.gz").string(), true, shares, prot)).remote_name == "Tool_2.tar.gz");
        CHECK(std::get<InstallSource>(check_install_source((S / "Xcode.xip").string(), true, shares, prot)).kind == InstallKind::Archive);
        CHECK(std::holds_alternative<std::string>(check_install_source((S / "setup.exe").string(), true, shares, prot)));
        CHECK(install_kind_of("/x/Tool.TGZ") == InstallKind::Archive && install_kind_of("a.xip") == InstallKind::Archive);   // install_kind_of
        // L-112: packing a .app gets the copy's bound (it was 10 minutes against the copy's 2 hours).
        static_assert(kInstallCopyTimeout >= std::chrono::hours(2));
        CHECK(install_kind_of("a.tar.bz2") == InstallKind::Archive && install_kind_of("A.MPKG") == InstallKind::Pkg && !install_kind_of("a.exe"));
        // Extra: a NUL, a missing file and a real .app folder (remote name gets ".tar").
        CHECK(std::holds_alternative<std::string>(check_install_source(S.string() + std::string("/x\0y.dmg", 8), true, shares, prot)));
        CHECK(std::holds_alternative<std::string>(check_install_source((S / "gone.dmg").string(), true, shares, prot)));
        fs::create_directories(S / "Real App.app" / "Contents");
        const auto app = std::get<InstallSource>(check_install_source((S / "Real App.app").string(), false, shares, prot));
        CHECK(app.kind == InstallKind::App && app.remote_name == "Real_App.app.tar");
        // A .app folder that holds a protected path is refused: tar would pack it.
        fs::create_directories(S / "Box.app");
        const auto prot_in = share_protected_paths(root, S / "Box.app" / "bin", tmp / "ui");
        CHECK(std::holds_alternative<std::string>(check_install_source((S / "Box.app").string(), true, shares, prot_in)));
        CHECK(std::holds_alternative<InstallSource>(check_install_source((S / "Box.app").string(), true, shares, prot)));
        // L-106: a hard-linked file may be a protected one: refused as the source, and inside a .app.
        fs::create_hard_link(home / ".ssh" / "x.dmg", S / "hl.dmg");
        CHECK(std::holds_alternative<std::string>(check_install_source((S / "hl.dmg").string(), true, shares, prot)));
        fs::create_directories(S / "Linked.app" / "Contents");
        fs::create_hard_link(home / ".ssh" / "x.dmg", S / "Linked.app" / "Contents" / "key");
        CHECK(std::holds_alternative<std::string>(check_install_source((S / "Linked.app").string(), true, shares, prot)));
        fs::remove(S / "hl.dmg");
        fs::remove_all(S / "Linked.app");
    }

    // The runtime: a vm.toml and a qemu.pid naming this process, whose exe is "Quince's QEMU".
    const fs::path vm = root / "runtime" / "reims-ctl" / "vms" / wsm::product::kVmName;
    fs::create_directories(vm);
    std::ofstream(vm / "vm.toml") << "name = \"quince-default\"\n";
    std::ofstream(vm / "qemu.pid") << getpid();
    const fs::path qemu = runtime_qemu_executable(root);
    fs::create_directories(qemu.parent_path());
    fs::create_symlink(fs::read_symlink("/proc/self/exe"), qemu);
    RuntimeHost runtime(root.string());

    const fs::path kh = tmp / "known_hosts", log = tmp / "ssh.log";
    std::ofstream(kh) << "quince-guest ssh-ed25519 AAAA\n";   // pinned: no squat check
    const GuestSsh g{WSMAC_FAKE_SSH, tmp / "id", kh, 2422, {}};
    GuestLink link([&] { return std::optional<GuestSsh>(g); }, [](const GuestSsh&) { return 0; }, 10ms);
    link.start();
    CHECK(eventually([&] { return link.connected(); }));

    AppRegistry registry((root / "runtime/config/apps.json").string());
    std::mutex registry_mu;
    AppInstaller installer(root.string(), runtime, link, [&] { return std::optional<GuestSsh>(g); }, registry, registry_mu);
    std::vector<std::vector<std::string>> installed;
    installer.on_installed = [&](const std::vector<std::string>& ids, bool) { installed.push_back(ids); };

    const auto ok = std::get<InstallSource>(check_install_source((S / "My App (1).dmg").string(), false, shares, prot));
    setenv("WSMAC_FAKE_SSH_LOG", log.c_str(), 1);
    setenv("WSMAC_FAKE_SSH_RC", "0", 1);
    setenv("WSMAC_FAKE_SSH_STDOUT",
           "STAGE Installing\nAPP com.example.Hello\tHello\t1.0\t/Applications/Hello.app\t/Users/wsm/Library/Caches/WSM/icons/com.example.Hello.png\n", 1);
    const std::string golden = "WSM_XCODE_LICENSE=accept zsh ~/Library/Caches/WSM/wsm-install.sh ~/Library/Caches/WSM/inbox/My_App__1_.dmg "
                               "~/Library/Caches/WSM/icons; rc=$?; rm -f ~/Library/Caches/WSM/inbox/My_App__1_.dmg; exit $rc";
    {
        const uint64_t job = installer.start(ok);
        CHECK(job != 0);
        CHECK(eventually([&] { return installer.status().done && !installer.busy(); }));
        const auto st = installer.status();
        CHECK(st.ok && st.job == job && !installer.busy());
        AppBundleInfo hello;
        CHECK(registry.find("com.example.Hello", hello) && hello.name == "Hello" && hello.version == "1.0");
        CHECK(hello.bundle_path == "/Applications/Hello.app");
        CHECK(!fs::exists(app_icon_file(root.string(), "com.example.Hello", ".png")));   // fake's cat output is not a PNG
        CHECK(hello.icon_path.empty());
        CHECK(installed.size() == 1 && installed[0] == std::vector<std::string>{"com.example.Hello"});
        const auto j = nlohmann::json::parse(installer.status_json());
        CHECK(j["ok"] == true && j["apps"][0]["id"] == "com.example.Hello" && j["accept_xcode_license"] == true);

        const std::string text = slurp(log);
        bool copied = false, ran = false;
        for (const auto& call : calls_of(text)) {
            const auto a = args_of(call);
            CHECK(a.size() > 4);
            CHECK((a[1] == "-T" && a[2] == "-n" && a[3] == "-F" && a[4] == "/dev/null") ||
                  (a[1] == "-T" && a[2] == "-F" && a[3] == "/dev/null"));
            const std::string& remote = a.back();
            const std::string want = "cat > ~/Library/Caches/WSM/inbox/My_App__1_.dmg";
            if (remote.size() >= want.size() && remote.compare(remote.size() - want.size(), want.size(), want) == 0) {
                copied = call.find("--stdin--\n" + dmg_bytes + "--end--") != std::string::npos;
            }
            if (remote == golden) ran = true;
            for (const auto& arg : a) CHECK(arg.find("My App (1)") == std::string::npos);
            if (remote.find("~/") != std::string::npos && remote != golden && remote.find("cat -- ") != 0)
                CHECK(remote.find("inbox/My App") == std::string::npos);
        }
        CHECK(copied && ran);
    }
    {   // The icon: a PNG from the guest is kept; a later non-PNG never replaces it (checked before rename).
        const fs::path icon = app_icon_file(root.string(), "com.example.Hello", ".png");
        const std::string png = std::string("\x89PNG\r\n\x1a\n", 8) + "pixels";
        setenv("WSMAC_FAKE_SSH_CAT_STDOUT", png.c_str(), 1);
        CHECK(installer.start(ok) != 0);
        CHECK(eventually([&] { return installer.status().done && !installer.busy(); }));
        AppBundleInfo hello;
        CHECK(installer.status().ok && slurp(icon) == png && registry.find("com.example.Hello", hello) && hello.icon_path == icon.string());
        setenv("WSMAC_FAKE_SSH_CAT_STDOUT", "not a png", 1);
        CHECK(installer.start(ok) != 0);
        CHECK(eventually([&] { return installer.status().done && !installer.busy(); }));
        CHECK(installer.status().ok && slurp(icon) == png);
        for (const auto& e : fs::directory_iterator(icon.parent_path())) CHECK(e.path() == icon);   // no .new left
        unsetenv("WSMAC_FAKE_SSH_CAT_STDOUT");
    }
    {   // A file swapped after its check is refused (TOCTOU); a FIFO in its place never hangs the worker.
        const auto checked = std::get<InstallSource>(check_install_source((S / "x.zip").string(), true, shares, prot));
        fs::create_hard_link(S / "x.zip", S / "orig");   // keeps the checked inode alive: the swap below can never be handed its number
        fs::remove(S / "x.zip");
        CHECK(::mkfifo((S / "x.zip").c_str(), 0600) == 0);
        CHECK(installer.start(checked) != 0);
        CHECK(eventually([&] { return installer.status().done && !installer.busy(); }));
        CHECK(!installer.status().ok && installer.status().error.find("changed after it was checked") != std::string::npos);
        std::ofstream(S / "swap") << dmg_bytes;   // made while x.zip exists: a new inode
        fs::rename(S / "swap", S / "x.zip");
        CHECK(installer.start(checked) != 0);
        CHECK(eventually([&] { return installer.status().done && !installer.busy(); }));
        CHECK(!installer.status().ok && installer.status().error.find("changed after it was checked") != std::string::npos);
    }
    {   // Without consent: no prefix. And an APP line with id ../../etc is skipped.
        fs::remove(log);
        setenv("WSMAC_FAKE_SSH_STDOUT",
               "APP ../../etc\tEvil\t1\t/Applications/Evil.app\t/etc/passwd\n"
               "APP com.example.Two\tTwo\t2.0\t/Applications/Two.app\t/x.png\n", 1);
        installed.clear();
        CHECK(installer.start(ok, true, false, false) != 0);
        CHECK(eventually([&] { return installer.status().done && !installer.busy(); }));
        CHECK(installer.status().ok);
        CHECK(installed.size() == 1 && installed[0] == std::vector<std::string>{"com.example.Two"});
        AppBundleInfo evil;
        CHECK(!registry.find("../../etc", evil));
        bool plain = false;
        for (const auto& call : calls_of(slurp(log))) {
            const auto a = args_of(call);
            if (starts(a.back(), "zsh ~/Library/Caches/WSM/wsm-install.sh ~/Library/Caches/WSM/inbox/My_App__1_.dmg")) plain = true;
            CHECK(a.back().find("WSM_XCODE_LICENSE") == std::string::npos);
        }
        CHECK(plain);
        CHECK(!fs::exists(root / "etc") && !fs::exists(root / "runtime" / "etc"));
        for (const auto& e : fs::recursive_directory_iterator(root / "runtime"))
            CHECK(e.path().string().find("etc.png") == std::string::npos);
    }
    {   // Only APP lines with bad ids: the install fails, nothing is registered.
        setenv("WSMAC_FAKE_SSH_STDOUT", "APP ../../etc\tEvil\t1\t/Applications/Evil.app\t/etc/passwd\nERROR nope\n", 1);
        CHECK(installer.start(ok) != 0);
        CHECK(eventually([&] { return installer.status().done && !installer.busy(); }));
        CHECK(!installer.status().ok && installer.status().error.find("nope") != std::string::npos);
    }
    {   // A .app folder is packed with tar and the pack removed afterwards.
        fs::remove(log);
        setenv("WSMAC_FAKE_SSH_STDOUT", "APP com.example.Real\tReal\t1\t/Applications/Real App.app\t/x.png\n", 1);
        std::ofstream(S / "Real App.app" / "Contents" / "Info.plist") << "plist";
        const auto app = std::get<InstallSource>(check_install_source((S / "Real App.app").string(), false, shares, prot));
        CHECK(installer.start(app) != 0);
        CHECK(eventually([&] { return installer.status().done && !installer.busy(); }));
        CHECK(installer.status().ok);
        const std::string text = slurp(log);
        CHECK(text.find("cat > ~/Library/Caches/WSM/inbox/Real_App.app.tar") != std::string::npos);
        CHECK(text.find("Contents/Info.plist") != std::string::npos);   // the tar went over stdin
        CHECK(fs::is_empty(root / "cache" / "tmp" / "wsm-import"));
        // The pack keeps the folder's own name as its top entry (the guest installs that .app).
        CHECK(text.find("./Real App.app/Contents/Info.plist") != std::string::npos);
    }
    {   // L-104: the re-walk of the held folder sees a later hard link or a swapped entry.
        fs::create_directories(S / "Walk.app" / "Contents");
        std::ofstream(S / "Walk.app" / "Contents" / "a.txt") << "a";
        const int held = ::open((S / "Walk.app").c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        std::map<std::string, std::string> one, two, three;
        CHECK(held >= 0 && snapshot_tree(held, one) && one.size() == 2 && snapshot_tree(held, two) && one == two);
        std::ofstream(S / "Walk.app" / "Contents" / "n.txt") << "b";
        fs::rename(S / "Walk.app" / "Contents" / "n.txt", S / "Walk.app" / "Contents" / "a.txt");   // swapped entry
        CHECK(snapshot_tree(held, three) && three != one);
        fs::create_hard_link(S / "Walk.app" / "Contents" / "a.txt", S / "Walk.app" / "h");
        std::map<std::string, std::string> four;
        CHECK(!snapshot_tree(held, four));                                              // nlink > 1
        ::close(held);
        fs::remove_all(S / "Walk.app");
    }
    {   // L-104: a .app folder swapped after its check is never packed: the pack reads the checked folder.
        fs::remove(log);
        fs::create_directories(S / "Swap.app" / "Contents");
        std::ofstream(S / "Swap.app" / "Contents" / "Info.plist") << "plist";
        const auto app = std::get<InstallSource>(check_install_source((S / "Swap.app").string(), false, shares, prot));
        fs::rename(S / "Swap.app", S / "Checked.app");
        fs::create_directories(S / "Swap.app" / "Contents");
        std::ofstream(S / "Swap.app" / "Contents" / "Swapped-In.txt") << "unchecked";
        CHECK(installer.start(app) != 0);
        CHECK(eventually([&] { return installer.status().done && !installer.busy(); }));
        CHECK(!installer.status().ok && slurp(log).find("Swapped-In") == std::string::npos);
        CHECK(fs::is_empty(root / "cache" / "tmp" / "wsm-import"));
    }
    {   // L2: the app sync never brings back a hidden app; an explicit user add does (and unhides it).
        const fs::path hf = root / "runtime/config/hidden-apps.txt";
        std::ofstream(hf) << "com.example.Hidden\ncom.example.Other\n";
        const std::string hid = "APP com.example.Hidden\tHidden\t1\t/Applications/Hidden.app\t/x.png\n";
        setenv("WSMAC_FAKE_SSH_STDOUT", hid.c_str(), 1);
        installed.clear();
        AppBundleInfo h;
        CHECK(installer.start_builtin("/Applications/Hidden.app", false) != 0);   // the sync
        CHECK(eventually([&] { return installer.status().done && !installer.busy(); }));
        CHECK(!installer.status().ok && installer.status().error.find("Couldn't add") == 0 && installed.empty());
        CHECK(!registry.find("com.example.Hidden", h) && !fs::exists(app_icon_file(root.string(), "com.example.Hidden", ".png")));
        CHECK(installer.start_builtin("/Applications/Wanted.app", false) != 0);   // the guest answers with another app only
        CHECK(eventually([&] { return installer.status().done && !installer.busy(); }));
        CHECK(!installer.status().ok && installed.empty() && !registry.find("com.example.Hidden", h));
        CHECK(installer.start_builtin("/Applications/Hidden.app", true, true) != 0);   // the user adds it back
        CHECK(eventually([&] { return installer.status().done && !installer.busy(); }));
        CHECK(installer.status().ok && registry.find("com.example.Hidden", h));
        CHECK(slurp(hf) == "com.example.Other\n");
        fs::remove(hf);   // no hidden file: nothing is skipped
        setenv("WSMAC_FAKE_SSH_STDOUT", "APP com.example.Wanted\tWanted\t1\t/Applications/Wanted.app\t/x.png\n", 1);
        CHECK(installer.start_builtin("/Applications/Wanted.app", false) != 0);
        CHECK(eventually([&] { return installer.status().done && !installer.busy(); }));
        CHECK(installer.status().ok && registry.find("com.example.Wanted", h));
    }
    {   // guest_copy_to refuses a remote path outside the allowed set; guest_copy_from keeps a bounded copy.
        const int fd = ::open((S / "x.zip").c_str(), O_RDONLY | O_CLOEXEC);
        CHECK(!guest_copy_to(g, fd, "../x", 1000) && !guest_copy_to(g, fd, "a/../../x", 1000));
        CHECK(!guest_copy_to(g, fd, "a b", 1000) && !guest_copy_to(g, fd, "a;b", 1000) && !guest_copy_to(g, fd, "", 1000));
        CHECK(!guest_copy_to(g, fd, std::string(201, 'a'), 1000));
        ::close(fd);
        setenv("WSMAC_FAKE_SSH_STDOUT", "0123456789", 1);
        const fs::path out = tmp / "copied";
        CHECK(guest_copy_from(g, "/Users/wsm/it's.png", out, 10, 5000) && slurp(out) == "0123456789");
        struct stat st{};
        CHECK(::stat(out.c_str(), &st) == 0 && (st.st_mode & 0777) == 0600);
        CHECK(slurp(log).find("arg:cat -- '/Users/wsm/it'\\''s.png'") != std::string::npos);
        fs::remove(out);
        CHECK(!guest_copy_from(g, "/x", out, 9, 5000) && !fs::exists(out));
        for (const auto& e : fs::directory_iterator(tmp)) CHECK(e.path().filename().string().find("copied") == std::string::npos);
    }
    link.stop();
    unsetenv("WSMAC_FAKE_SSH_LOG");
    unsetenv("WSMAC_FAKE_SSH_STDOUT");

    {   // plan_app_sync (the guest app sync): built-ins seeded around the scan, hidden and invalid
        // entries skipped; hidden ids of apps gone from macOS dropped, Apple's kept.
        const std::string scan = "APP|com.example.Foo|/Applications/Foo.app\n"
                                 "APP|bad id;rm|/Applications/X.app\n"
                                 "APP|com.example.Hid|/Applications/Hid.app\r\n"
                                 "APP|com.example.Evil|/etc/passwd.app\n"
                                 "APP|../x|/Applications/Up.app\n"
                                 "junk\n";
        const auto p = plan_app_sync(scan, {"com.example.Hid", "com.example.Gone", "com.apple.Gone"});
        std::vector<std::string> ids;
        for (const auto& a : p.add) ids.push_back(a.first);
        CHECK((ids == std::vector<std::string>{"com.apple.Safari", "com.apple.AppStore", "com.example.Foo", "com.apple.finder",
                                               "com.apple.systempreferences", "com.apple.Console", "com.apple.DiskUtility"}));
        CHECK(p.add[2].second == "/Applications/Foo.app" && p.add[1].second == "/System/Applications/App Store.app");
        CHECK(p.hidden_changed && (p.hidden == std::set<std::string>{"com.apple.Gone", "com.example.Hid"}));
        const auto same = plan_app_sync(scan, {"com.example.Hid"});
        CHECK(!same.hidden_changed && same.hidden.size() == 1);
        CHECK(std::string(kAppScanCommand).find("/Applications/*.app") != std::string::npos);
    }
    {   // L-105: an app removed after the scan (now in hidden-apps.txt) is not started again; the
        // check and the start run under the library lock /api/apps/remove takes.
        const fs::path hidden = tmp / "hidden-apps.txt";
        AppSyncPlan p;
        p.add = {{"com.example.Gone", "/Applications/Gone.app"}, {"com.example.Known", "/Applications/Known.app"},
                 {"com.example.New", "/Applications/New.app"}};
        AppBundleInfo known;
        known.id = "com.example.Known";
        registry.upsert(known);
        std::ofstream(hidden) << "com.example.Gone\n";
        std::vector<std::string> started;
        bool locked = false;
        CHECK(app_sync_start_next(p, registry, registry_mu, hidden, [&](const std::string& path) {
            locked = !registry_mu.try_lock();
            if (!locked) registry_mu.unlock();
            started.push_back(path);
            return uint64_t{1};
        }));
        CHECK(started == std::vector<std::string>{"/Applications/New.app"} && locked);
        started.clear();   // a refused start (busy): false, nothing started
        CHECK(!app_sync_start_next(p, registry, registry_mu, hidden, [&](const std::string& path) { started.push_back(path); return uint64_t{0}; }));
        CHECK(started.size() == 1);
    }
    {   // P8-021: a user install waits for the app sync's background add, never for another user install.
        setenv("WSMAC_FAKE_SSH_SLEEP_MS", "300", 1);   // each guest call 300 ms: an add takes over a second
        const auto settle = [&] { return eventually([&] { return installer.status().done && !installer.busy(); }); };
        installer.user_wait = 10s;
        CHECK(installer.start_builtin("/Applications/Safari.app", false) != 0);   // the app sync's add
        const uint64_t job = installer.start(ok);
        CHECK(job != 0);                                                        // waited, then took the slot
        CHECK(settle());
        CHECK(installer.status().job == job && installer.status().file == "My App (1).dmg");   // the user's ran
        installer.user_wait = 50ms;                                             // the add outlasts the cap: 409
        CHECK(installer.start_builtin("/Applications/Safari.app", false) != 0);
        CHECK(installer.start(ok) == 0);
        CHECK(settle());
        installer.user_wait = 10s;                                              // another user install: 409 at once
        CHECK(installer.start(ok) != 0);
        const auto t0 = std::chrono::steady_clock::now();
        CHECK(installer.start(ok) == 0);
        CHECK(installer.start_builtin("/Applications/Safari.app", true, true) == 0);
        CHECK(std::chrono::steady_clock::now() - t0 < 1s);
        CHECK(settle());
        unsetenv("WSMAC_FAKE_SSH_SLEEP_MS");
    }
    return 0;
}

int main() {
    const auto base = fs::temp_directory_path() / ("wsmac-app-installer-" + std::to_string(getpid()));
    std::error_code ec;
    fs::remove_all(base, ec);
    fs::create_directories(base);
    const int rc = run(fs::canonical(base));
    fs::remove_all(base, ec);
    if (rc == 0) std::cout << "wsmac_app_installer_tests passed\n";
    return rc;
}
