// Quince must install and run beside WSM and WSMac: pins the product identifiers, the version,
// the XDG root resolver (no WSM/WSMac data picked up), the asset dir, the tool paths and the
// dev/test port and lock overrides.
#include "wsm/paths.hpp"
#include "wsm/process_identity.hpp"
#include "wsm/product.hpp"
#include "wsm/version.hpp"
#include "wsm/wsmac_config.hpp"

#include <sys/stat.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

#define CHECK(cond) do { \
    if (!(cond)) { \
        std::cerr << "CHECK FAILED at line " << __LINE__ << ": " #cond "\n"; \
        return 1; \
    } \
} while (0)

namespace fs = std::filesystem;

// First line of a command's stdout.
static std::string run(const std::string& cmd) {
    std::string out;
    if (FILE* p = popen(cmd.c_str(), "r")) {
        char buf[4096];
        if (fgets(buf, sizeof buf, p)) out = buf;
        pclose(p);
    }
    while (!out.empty() && out.back() == '\n') out.pop_back();
    return out;
}

int main(int argc, char** argv) {
    // The copies below run these to report what they find from their own location.
    if (argc == 2 && std::string(argv[1]) == "--asset-dir") { std::cout << wsm::core::asset_dir().string() << "\n"; return 0; }
    if (argc == 2 && std::string(argv[1]) == "--qemu-exe") { std::cout << wsm::runtime::runtime_qemu_executable("/nonexistent-root").string() << "\n"; return 0; }
    if (argc == 2 && std::string(argv[1]) == "--qemu-exe") { std::cout << wsm::runtime::runtime_qemu_executable("/nonexistent-root").string() << "\n"; return 0; }
    if (argc == 3 && std::string(argv[1]) == "--tool-path") {
        std::cout << wsm::core::tool_path(argv[2], "/nonexistent-root").string() << "\n";
        return 0;
    }

    CHECK(wsm::product::kApiPort == 17621);
    CHECK(std::string(wsm::kWsmVersion) == "0.1.0-alpha.1");
    CHECK(std::string(wsm::product::kUserCliExe) == "quince");
    CHECK(std::string(wsm::product::kDaemonExe) == "quinced");
    CHECK(std::string(wsm::product::kDaemonUnit) == "quinced.service");
    CHECK(std::string(wsm::product::kShareName) == "Quince-share");
    CHECK(std::string(wsm::product::kRootEnvVar) == "QUINCE_ROOT" && std::string(wsm::product::kDataDirName) == "quince");
    CHECK(std::string(wsm::product::kVmName) == "quince-default" && std::string(wsm::product::kGuestHostKeyAlias) == "quince-guest");
    CHECK(std::string(wsm::product::kPathToolName) == "quincepath" && std::string(wsm::product::kCliExe) == "quince-debug");

    const fs::path temp = fs::temp_directory_path() / ("wsmac-product-test-" + std::to_string(getpid()));
    std::error_code ec;
    fs::remove_all(temp, ec);
    fs::create_directories(temp);

    // Dev/test overrides (ruling 17): only with QUINCE_ROOT set.
    unsetenv("QUINCE_DEV_API_PORT"); unsetenv("QUINCE_ROOT");
    CHECK(wsm::core::api_port() == 17621 && wsm::core::webdav_port() == 17622 && wsm::core::daemon_lock_name() == "quinced.lock");
    setenv("QUINCE_DEV_API_PORT", "17631", 1);
    CHECK(wsm::core::api_port() == 17621);                                   // ignored without QUINCE_ROOT
    setenv("QUINCE_ROOT", (temp / "lane1").c_str(), 1);
    CHECK(wsm::core::api_port() == 17631 && wsm::core::webdav_port() == 17632);
    setenv("QUINCE_DEV_API_PORT", "65535", 1); CHECK(wsm::core::api_port() == 17621);   // no room for WebDAV
    CHECK(wsm::core::daemon_lock_name().rfind("quinced-", 0) == 0 && wsm::core::daemon_lock_name().size() == 21);
    setenv("QUINCE_DEV_API_PORT", "80", 1);  CHECK(wsm::core::api_port() == 17621);   // out of range
    setenv("QUINCE_DEV_API_PORT", "x", 1);   CHECK(wsm::core::api_port() == 17621);
    unsetenv("QUINCE_DEV_API_PORT"); unsetenv("QUINCE_ROOT");

    // The root: XDG dirs only; the data folder of a WSM or WSMac install is never picked up.
    setenv("XDG_DATA_HOME", (temp / "data").c_str(), 1);
    setenv("XDG_CONFIG_HOME", (temp / "config").c_str(), 1);
    CHECK(wsm::core::resolve_wsm_root() == (temp / "data" / "quince").string());
    fs::create_directories(temp / "data" / "WSMac");                        // a WSMac/WSM data dir is never picked up
    CHECK(wsm::core::resolve_wsm_root() == (temp / "data" / "quince").string());
    CHECK(!wsm::core::save_wsm_root("rel/q"));                              // relative refused
    CHECK(!wsm::core::save_wsm_root((temp / "a\nb").string()) && !wsm::core::save_wsm_root((temp / "a\rb").string()));   // one line only
    CHECK(wsm::core::save_wsm_root((temp / "big disk" / "q").string()));
    CHECK(wsm::core::resolve_wsm_root() == (temp / "big disk" / "q").string());
    CHECK(!fs::exists((temp / "config/quince/root.txt.tmp-").string() + std::to_string(getpid())));   // written via a temp file, renamed
    setenv("QUINCE_ROOT", "relative/root", 1);                              // skipped, next step wins
    CHECK(wsm::core::resolve_wsm_root() == (temp / "big disk" / "q").string());
    setenv("QUINCE_ROOT", (temp / "env").c_str(), 1);
    CHECK(wsm::core::resolve_wsm_root() == (temp / "env").string());
    unsetenv("QUINCE_ROOT");
    CHECK(fs::exists(wsm::core::asset_dir() / "guest/agent/wsmac-boot.sh"));   // dev build finds the staged tree
    CHECK(fs::equivalent(wsm::core::asset_dir(), wsm::core::exe_dir() / ".." / "share/quince"));
    CHECK(wsm::core::tool_path("qemu-img", temp / "r") == temp / "r/runtime/reims-ctl/qemu/current/bin/qemu-img");   // dev path
    CHECK(wsm::core::tool_path("reims-ctl", temp / "r") == temp / "r/cache/cargo/bin/reims-ctl");
    CHECK(wsm::core::tool_path("reims-util", temp / "r") == temp / "r/cache/cargo/bin/reims-util");
    CHECK(wsm::core::tool_path("sh", temp / "r").empty());
    setenv("XDG_CONFIG_HOME", "relative/x", 1); setenv("HOME", temp.c_str(), 1);
    CHECK(wsm::runtime::wsmac_config_path() == temp / ".config/quince/quince.conf");    // relative XDG ignored
    setenv("HOME", "rel", 1);
    CHECK(wsm::core::home_dir().is_absolute());                              // passwd fallback

    // A binary with no staged tree beside it gets an empty asset dir (no parent or cwd search).
    const fs::path self = wsm::core::exe_dir() / "wsmac_product_tests";
    fs::create_directories(temp / "lonely");
    fs::copy_file(self, temp / "lonely/wsmac_product_tests");
    CHECK(run("'" + (temp / "lonely/wsmac_product_tests").string() + "' --asset-dir").empty());

    // The AppImage layout (P8 A3): bundled tools and usr/share/quince beside usr/bin.
    const fs::path app = temp / "app/usr";
    fs::create_directories(app / "bin");
    fs::create_directories(app / "lib/quince/runtime/bin");
    fs::create_directories(app / "share/quince/guest/agent");
    fs::copy_file(self, app / "bin/wsmac_product_tests");
    // tool_path_bundled: all three stubs, then a stub that is not executable falls back to the dev path.
    const std::string me = (app / "bin/wsmac_product_tests").string();
    for (const char* n : {"reims-ctl", "reims-util", "qemu-img"}) {
        std::ofstream(app / "lib/quince/runtime/bin" / n) << "#!/bin/sh\n";
        chmod((app / "lib/quince/runtime/bin" / n).c_str(), 0755);
        const std::string tool = run("'" + me + "' --tool-path " + n);
        CHECK(!tool.empty() && fs::equivalent(tool, app / "lib/quince/runtime/bin" / n));
    }
    chmod((app / "lib/quince/runtime/bin/qemu-img").c_str(), 0644);
    CHECK(run("'" + me + "' --tool-path qemu-img") == "/nonexistent-root/runtime/reims-ctl/qemu/current/bin/qemu-img");
    chmod((app / "lib/quince/runtime/bin/qemu-img").c_str(), 0755);
    // tool_path_wrapper (P8 A1): the library wrapper in lib/quince/bin wins over the real binary.
    fs::create_directories(app / "lib/quince/bin");
    std::ofstream(app / "lib/quince/bin/qemu-img") << "#!/bin/sh\n";
    chmod((app / "lib/quince/bin/qemu-img").c_str(), 0755);
    const std::string wrapped = run("'" + me + "' --tool-path qemu-img");
    CHECK(!wrapped.empty() && fs::equivalent(wrapped, app / "lib/quince/bin/qemu-img"));
    fs::remove(app / "lib/quince/bin/qemu-img");
    // qemu_identity_appimage (A1 round 2): QEMU is identified by the real binary in runtime/bin, not its wrapper.
    CHECK(run("'" + me + "' --qemu-exe") == "/nonexistent-root/runtime/reims-ctl/qemu/current/bin/qemu-system-x86_64");
    for (const char* sub : {"lib/quince/bin", "lib/quince/runtime/bin"}) {
        std::ofstream(app / sub / "qemu-system-x86_64") << "#!/bin/sh\n";
        chmod((app / sub / "qemu-system-x86_64").c_str(), 0755);
    }
    const std::string qemu_exe = run("'" + me + "' --qemu-exe");
    CHECK(!qemu_exe.empty() && fs::equivalent(qemu_exe, app / "lib/quince/runtime/bin/qemu-system-x86_64"));
    const std::string assets = run("'" + (app / "bin/wsmac_product_tests").string() + "' --asset-dir");
    CHECK(!assets.empty() && fs::path(assets).lexically_normal() == fs::path(assets) && fs::equivalent(assets, app / "share/quince"));

    // stable_tool_path_appimage: $HOME/.local/bin/<tool> when it is the same file as $APPIMAGE.
    {
        const fs::path home = temp / "stable-home";
        fs::create_directories(home / ".local/bin");
        const fs::path image = temp / "Quince.AppImage";
        std::ofstream(image) << "image";
        setenv("HOME", home.c_str(), 1);
        unsetenv("APPIMAGE");
        CHECK(wsm::core::stable_tool_path("quince") == wsm::core::exe_dir() / "quince");
        setenv("APPIMAGE", "", 1);
        CHECK(wsm::core::stable_tool_path("quince") == wsm::core::exe_dir() / "quince");
        setenv("APPIMAGE", image.c_str(), 1);
        CHECK(wsm::core::stable_tool_path("quince").empty());                       // no link yet
        fs::create_symlink(image, home / ".local/bin/quince");
        CHECK(wsm::core::stable_tool_path("quince") == home / ".local/bin/quince");
        std::ofstream(temp / "other") << "x";
        fs::create_symlink(temp / "other", home / ".local/bin/quinced");
        CHECK(wsm::core::stable_tool_path("quinced").empty());                      // a link to another file
        fs::create_symlink(temp / "gone", home / ".local/bin/dangling");
        CHECK(wsm::core::stable_tool_path("dangling").empty());
        setenv("APPIMAGE", (temp / "missing.AppImage").c_str(), 1);
        CHECK(wsm::core::stable_tool_path("quince").empty());                       // APPIMAGE itself gone
        // M2: another image run beside the installed one still pins the installed links.
        const fs::path dest = home / ".local/share/quince/app/Quince.AppImage";
        fs::create_directories(dest.parent_path());
        std::ofstream(dest) << "installed";
        fs::create_symlink(dest, home / ".local/bin/quince-launch");
        setenv("XDG_DATA_HOME", (home / ".local/share").c_str(), 1);
        setenv("APPIMAGE", image.c_str(), 1);
        CHECK(wsm::core::stable_tool_path("quince-launch") == home / ".local/bin/quince-launch");
        setenv("APPIMAGE", image.c_str(), 1);
        setenv("HOME", "rel", 1);
        CHECK(wsm::core::stable_tool_path("quince").empty());                       // a relative HOME is no home
        unsetenv("APPIMAGE");
        setenv("HOME", temp.c_str(), 1);
    }

    fs::remove_all(temp, ec);
    std::cout << "wsmac_product_tests passed\n";
    return 0;
}
