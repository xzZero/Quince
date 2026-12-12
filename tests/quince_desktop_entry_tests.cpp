// P3 L1: .desktop launchers. Every directory is under $TMPDIR; update-desktop-database and xdg-mime are injected.
#include "wsm/shell_integration.hpp"

#include <sys/stat.h>
#include <unistd.h>

#include <cstdlib>
#include <fstream>
#include <iostream>
#include <iterator>
#include <sstream>
#include <thread>

#define CHECK(cond) do { \
    if (!(cond)) { \
        std::cerr << "CHECK FAILED at line " << __LINE__ << ": " #cond "\n"; \
        return 1; \
    } \
} while (0)

namespace fs = std::filesystem;
using namespace wsm::runtime;

namespace {
std::string slurp(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
}
void put(const fs::path& p, const std::string& s) { fs::create_directories(p.parent_path()); std::ofstream(p, std::ios::binary) << s; }
size_t count(const std::string& s, const std::string& what) {
    size_t n = 0;
    for (auto p = s.find(what); p != std::string::npos; p = s.find(what, p + 1)) ++n;
    return n;
}
AppBundleInfo app(const std::string& id, const std::string& name) { AppBundleInfo a; a.id = id; a.name = name; return a; }
}

int main() {
    // WSMac's bundle id checks (wsmac_bundle_id_tests ported to Linux values) plus the 200/201 boundary.
    CHECK(valid_bundle_id("com.apple.TextEdit") && valid_bundle_id("org.mozilla.firefox") && valid_bundle_id("a-b.C9"));
    CHECK(!valid_bundle_id("") && !valid_bundle_id(std::string(256, 'a')) && valid_bundle_id(std::string(255, 'a')));
    CHECK(!valid_bundle_id("..") && !valid_bundle_id("com..x") && !valid_bundle_id("../../.config/x"));
    CHECK(!valid_bundle_id("a/b") && !valid_bundle_id("a\\b") && !valid_bundle_id("C:x") && !valid_bundle_id("a b"));
    CHECK(!valid_bundle_id("com.x_y") && !valid_bundle_id("caf\xC3\xA9"));
    CHECK(app_icon_file("/data/Q", "com.apple.TextEdit", ".png") == "/data/Q/runtime/apps/icons/com.apple.TextEdit.png");
    CHECK(app_icon_file("/data/Q", "../../x", ".png").empty());
    CHECK(valid_desktop_bundle_id(std::string(200, 'a')) && !valid_desktop_bundle_id(std::string(201, 'a')));

    const char* tmp = std::getenv("TMPDIR");
    const fs::path base = fs::path(tmp && *tmp ? tmp : ".") / ("quince-desktop-" + std::to_string(::getpid()));
    fs::remove_all(base);
    fs::create_directories(base);

    // The exact text.
    const fs::path launcher = "/opt/q b/quince-launch";
    CHECK(desktop_file_id("com.apple.Safari") == "quince.com.apple.Safari.desktop");
    CHECK(desktop_entry_text({"com.apple.Safari", "Safari", {}}, launcher) ==
          "[Desktop Entry]\nType=Application\nVersion=1.5\nName=Safari\nComment=macOS app in Quince\n"
          "Exec=\"/opt/q b/quince-launch\" com.apple.Safari %U\nTryExec=/opt/q b/quince-launch\nIcon=quince.com.apple.Safari\n"
          "StartupWMClass=quince.com.apple.Safari\nStartupNotify=true\nX-Quince-Bundle=com.apple.Safari\n");
    // final review M5: TryExec= is a string value too: its backslash is escaped.
    CHECK(desktop_entry_text({"com.x", "X", {}}, R"(/opt/a\b/quince-launch)").find(R"(TryExec=/opt/a\\b/quince-launch)" "\n") != std::string::npos);
    CHECK(desktop_entry_text({"com.x", "X", {"text/plain", "bad type", "image/png"}}, launcher).find("MimeType=text/plain;image/png;\n") != std::string::npos);

    // desktop_injection_newline
    const std::string evil = desktop_entry_text({"com.x", "Evil\nExec=rm -rf ~\n[Desktop Entry]", {}}, launcher);
    CHECK(evil.find("\nName=Evil Exec=rm -rf ~ [Desktop Entry]\n") != std::string::npos);
    CHECK(count(evil, "\nExec=") == 1 && count(evil, "[Desktop Entry]") == 2);
    CHECK(count(evil, "\n[Desktop Entry]") == 0 && evil.rfind("[Desktop Entry]\n", 0) == 0);
    // desktop_field_code
    CHECK(desktop_entry_text({"com.x", "100% %U", {}}, launcher).find("\nName=100% %U\n") != std::string::npos);
    CHECK(desktop_entry_text({"com.x", "x", {}}, "/a%b").find("Exec=\"/a%%b\" com.x %U") != std::string::npos);
    CHECK(desktop_entry_text({"com.x", "x", {}}, "/a\nb").empty());
    // backslash, length, empty, C1, invalid UTF-8
    CHECK(desktop_string("a\\b", "f") == "a\\\\b");
    const std::string cut = desktop_string(std::string(127, 'a') + "\xC3\xA9\xC3\xA9", "f");   // the 128th byte is mid-character
    CHECK(cut == std::string(127, 'a'));
    CHECK(desktop_string(std::string(300, 'b'), "f").size() == 128);
    CHECK(desktop_string("  \t ", "com.x") == "com.x" && desktop_string("", "com.x") == "com.x");
    CHECK(desktop_string("a\xC2\x85z\x7F" "y", "f") == "a z y");
    CHECK(desktop_string("a\xFF" "b\xC0\xAF", "f") == "a\xEF\xBF\xBD" "b\xEF\xBF\xBD\xEF\xBF\xBD");
    CHECK(desktop_string("caf\xC3\xA9", "f") == "caf\xC3\xA9");
    // bundle_id_too_long
    CHECK(desktop_entry_text({std::string(201, 'a'), "x", {}}, launcher).empty());
    CHECK(desktop_entry_text({"bad id", "x", {}}, launcher).empty());
    {
        const std::string id(200, 'a');
        CHECK(!desktop_entry_text({id, "x", {}}, launcher).empty() && desktop_file_id(id).size() <= 255);
    }

    // An id that starts with - or . would be an option of quince-launch in Exec, or a hidden file.
    CHECK(!valid_desktop_bundle_id("--install") && !valid_desktop_bundle_id("-h") && !valid_desktop_bundle_id(".hidden") && valid_desktop_bundle_id("a-b.c"));
    CHECK(desktop_entry_text({"--install", "x", {}}, launcher).empty());
    // sync_app_launchers
    LauncherPaths lp{base / "data/applications", base / "data/icons/hicolor", launcher, "/opt/q b/quince-manager"};
    std::vector<std::string> runs, icons, gone;
    const RunFn run = [&](const std::vector<std::string>& a) { runs.push_back(a.back()); return 0; };
    const auto inst = [&](const std::string& id) { icons.push_back(id); };
    const auto rm = [&](const std::string& id) { gone.push_back(id); };
    put(lp.apps_dir / "quince.x.desktop", "[Desktop Entry]\nName=foreign\n");
    const fs::path victim = base / "victim.txt";
    put(victim, "keep me");
    fs::create_directories(lp.apps_dir);
    fs::create_symlink(victim, lp.apps_dir / "quince.com.apple.Safari.desktop");
    sync_app_launchers(lp, {app("com.apple.Safari", "Safari"), app("com.apple.TextEdit", "TextEdit"), app("bad id", "x")}, inst, rm, run);
    CHECK(fs::is_regular_file(lp.apps_dir / "quince.com.apple.Safari.desktop") && !fs::is_symlink(lp.apps_dir / "quince.com.apple.Safari.desktop"));
    CHECK(slurp(victim) == "keep me");
    CHECK(fs::is_regular_file(lp.apps_dir / "quince.com.apple.TextEdit.desktop"));
    CHECK(!fs::exists(lp.apps_dir / "quince.bad id.desktop"));
    CHECK(slurp(lp.apps_dir / "quince.x.desktop") == "[Desktop Entry]\nName=foreign\n");
    CHECK(fs::exists(lp.apps_dir / "io.github.xzzero.Quince.desktop") && fs::exists(lp.apps_dir / "quince-install.desktop"));
    const std::string mgr = slurp(lp.apps_dir / "io.github.xzzero.Quince.desktop");
    CHECK(mgr.find("Exec=\"/opt/q b/quince-manager\"\n") != std::string::npos && mgr.find("Icon=quince\n") != std::string::npos &&
          mgr.find("StartupWMClass=io.github.xzzero.Quince\n") != std::string::npos && mgr.find("Categories=System;Emulator;\n") != std::string::npos);
    CHECK(icons.size() == 2 && runs.size() == 1 && runs[0] == lp.apps_dir.string());
    size_t files = 0;
    for (auto& e : fs::directory_iterator(lp.apps_dir)) { (void)e; ++files; }
    CHECK(files == 5);   // two apps, Manager, installer, the foreign file; no temp files left
    // install_handler_types
    const std::string install = slurp(lp.apps_dir / "quince-install.desktop");
    CHECK(install.find("NoDisplay=true\n") != std::string::npos && install.find("Exec=\"/opt/q b/quince-launch\" --install %f\n") != std::string::npos);
    CHECK(install.find("MimeType=application/x-apple-diskimage;application/x-xar;\n") != std::string::npos &&   // final review M6: no zip or tar
          install.find("Icon=quince\n") != std::string::npos);
    // validator
    if (fs::exists("/usr/bin/desktop-file-validate")) {
        for (auto& e : fs::directory_iterator(lp.apps_dir)) {
            if (e.path().filename() == "quince.x.desktop") continue;
            CHECK(std::system(("/usr/bin/desktop-file-validate '" + e.path().string() + "'").c_str()) == 0);
        }
    }
    // Removing an app removes its file and calls the icon remover.
    sync_app_launchers(lp, {app("com.apple.TextEdit", "TextEdit")}, inst, rm, run);
    CHECK(!fs::exists(lp.apps_dir / "quince.com.apple.Safari.desktop") && fs::exists(lp.apps_dir / "quince.com.apple.TextEdit.desktop"));
    CHECK(gone == std::vector<std::string>{"com.apple.Safari"} && fs::exists(lp.apps_dir / "quince.x.desktop"));

    // The J13 hooks.
    {
        std::vector<AppBundleInfo> reg = {app("com.x", "X"), app("com.y", "Y")};
        std::vector<std::string> launched;
        gone.clear();
        LauncherSync ls{lp, [&] { return reg; }, inst, rm, run, [&](const std::string& id) { launched.push_back(id); }};
        const size_t before = runs.size();
        ls.on_installed({"com.x"}, true);
        CHECK(runs.size() == before + 1 && launched == std::vector<std::string>{"com.x"} && fs::exists(lp.apps_dir / "quince.com.x.desktop"));
        ls.on_installed({"com.y"}, false);
        CHECK(runs.size() == before + 2 && launched.size() == 1);
        gone.clear();
        ls.on_app_removed(reg[0]);   // the registry still lists it when the hook runs
        CHECK(!fs::exists(lp.apps_dir / "quince.com.x.desktop") && fs::exists(lp.apps_dir / "quince.com.y.desktop"));
        CHECK(gone == std::vector<std::string>{"com.x"});
    }

    // Concurrent syncs (start-up, install job, HTTP remove) never lose a launcher or leave a temp file.
    {
        std::vector<AppBundleInfo> reg;
        for (int i = 0; i < 12; ++i) reg.push_back(app("com.c" + std::to_string(i), "C"));
        put(lp.apps_dir / ".quince.old.desktop.abcdef", "stale temp");
        LauncherSync ls{lp, [&] { return reg; }, {}, {}, [](const std::vector<std::string>&) { return 0; }};
        std::vector<std::thread> ts;
        for (int t = 0; t < 4; ++t) ts.emplace_back([&] { for (int k = 0; k < 25; ++k) ls.sync(); });
        for (auto& t : ts) t.join();
        for (const auto& a : reg) CHECK(fs::is_regular_file(lp.apps_dir / desktop_file_id(a.id)));
        for (auto& e : fs::directory_iterator(lp.apps_dir)) CHECK(e.path().filename().string().rfind(".quince", 0) != 0);
    }

    // set_install_associations
    std::vector<std::string> argv;
    CHECK(set_install_associations(true, [&](const std::vector<std::string>& a) { argv = a; return 0; }));
    CHECK(argv == (std::vector<std::string>{"/usr/bin/xdg-mime", "default", "quince-install.desktop", "application/x-apple-diskimage", "application/x-xar"}));
    const fs::path mimeapps = base / "cfg/mimeapps.list";
    put(mimeapps, "[Default Applications]\napplication/x-apple-diskimage=quince-install.desktop;\nimage/png=eog.desktop;\n\n[Added Associations]\ntext/plain=gedit.desktop;\n");
    CHECK(set_install_associations(false, {}, mimeapps));
    CHECK(slurp(mimeapps) == "[Default Applications]\nimage/png=eog.desktop;\n\n[Added Associations]\ntext/plain=gedit.desktop;\n");

    // launcher_paths_appimage (P8 C1): never the per-run mount; the stable link once installed; no manager entry.
    {
        const fs::path home = base / "ai-home";
        fs::create_directories(home / ".local/bin");
        const fs::path image = base / "Quince.AppImage";
        put(image, "image");
        setenv("HOME", home.c_str(), 1);
        setenv("XDG_DATA_HOME", (home / ".local/share").c_str(), 1);
        setenv("APPIMAGE", image.c_str(), 1);
        CHECK(launcher_paths().apps_dir.empty());   // not installed: nothing is written
        fs::create_symlink(image, home / ".local/bin/quince-launch");
        const auto p = launcher_paths();
        CHECK(p.apps_dir == home / ".local/share/applications");
        CHECK(p.launcher_exe == home / ".local/bin/quince-launch" && p.manager_exe.empty());
        unsetenv("APPIMAGE");
        const auto dev = launcher_paths();
        CHECK(dev.launcher_exe.filename() == "quince-launch" && dev.launcher_exe.parent_path() != home / ".local/bin");
        CHECK(dev.manager_exe.filename() == "quince-manager");
    }

    fs::remove_all(base);
    std::cout << "quince_desktop_entry_tests passed\n";
    return 0;
}
