// apps.json through nlohmann/json (TD-19): any text survives a save and load, and a broken
// file never throws.
#include "wsm/app_registry.hpp"
#include "wsm/product.hpp"

#include <nlohmann/json.hpp>

#include <sys/stat.h>
#include <unistd.h>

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

static int run(const fs::path& base) {
    const std::string file = (base / "apps.json").string();
    wsm::runtime::AppRegistry reg(file);
    wsm::runtime::AppBundleInfo a;
    a.id = "com.example.tab";
    a.name = "Tab\there \"q\" \\ back";
    a.bundle_path = "/Applications/\xC3\x9Cn\xC3\xAF.app";
    a.icon_path = "/home/u/.local/share/quince/runtime/apps/icons/a.png";
    a.arch = wsm::runtime::BinaryArch::Arm64;
    a.requires_arm64_translation = true;
    reg.upsert(a);
    CHECK(reg.save());
    CHECK(!nlohmann::json::parse(reg.to_json(), nullptr, false).is_discarded());
    {   // A6: apps.json is 0600, written through the secret writer
        struct stat st{};
        CHECK(::stat(file.c_str(), &st) == 0 && (st.st_mode & 0777) == 0600);
    }
    // A6: icon files only for valid bundle ids, under <root>/runtime/apps/icons
    CHECK(wsm::runtime::app_icon_file("/r", "../x", ".png").empty());
    CHECK(wsm::runtime::app_icon_file("/r", "", ".png").empty());
    CHECK(wsm::runtime::app_icon_file("/r", "com.example.a", ".png") == "/r/runtime/apps/icons/com.example.a.png");
    CHECK(wsm::runtime::valid_bundle_id("com.example-1.A") && !wsm::runtime::valid_bundle_id("a/b") && !wsm::runtime::valid_bundle_id("a b"));
    CHECK(wsm::runtime::arch_to_string(wsm::runtime::BinaryArch::Arm64) == "arm64");

    wsm::runtime::AppRegistry again(file);
    CHECK(again.load());
    wsm::runtime::AppBundleInfo b;
    CHECK(again.find("com.example.tab", b));
    CHECK(b.name == a.name && b.bundle_path == a.bundle_path && b.icon_path == a.icon_path);
    CHECK(b.arch == wsm::runtime::BinaryArch::Arm64 && b.requires_arm64_translation);
    {   // moved from wsm_app_sync_tests: quotes, braces and an apostrophe survive a save and reload
        wsm::runtime::AppBundleInfo q;
        q.id = "com.example.app"; q.name = "An \"App\" {Example}";
        q.bundle_path = "/Applications/Alice's App.app"; q.executable_path = q.bundle_path;
        again.upsert(q);
        CHECK(again.save());
        wsm::runtime::AppRegistry reopened(file);
        wsm::runtime::AppBundleInfo found;
        CHECK(reopened.load() && reopened.find(q.id, found));
        CHECK(found.name == q.name && found.bundle_path == q.bundle_path);
    }

    { std::ofstream(file, std::ios::trunc) << "{not json"; }
    wsm::runtime::AppRegistry broken(file);
    CHECK(!broken.load() && broken.list().empty());
    // Review item 7: the broken file is kept as a backup before anything is saved over it.
    std::string backup;
    for (const auto& e : fs::directory_iterator(base))
        if (e.path().filename().string().rfind("apps.json.corrupt-", 0) == 0) backup = e.path().string();
    CHECK(!backup.empty());
    {
        std::ifstream in(backup);
        std::string kept;
        std::getline(in, kept);
        CHECK(kept == "{not json");
    }
    broken.upsert(a);
    CHECK(broken.save());
    wsm::runtime::AppRegistry fixed(file);
    CHECK(fixed.load() && fixed.list().size() == 1);
    int temps = 0;
    for (const auto& e : fs::directory_iterator(base)) temps += e.path().filename().string().find(".tmp") != std::string::npos;
    CHECK(temps == 0);                                   // saved through a temp file, renamed into place
    wsm::runtime::AppRegistry missing((base / "none.json").string());
    CHECK(missing.load() && missing.list().empty());   // no file yet: empty and fine
    return 0;
}

// L-319: one app list per instance, in the instance's config folder. The default instance
// (quince-default) keeps P0's runtime/config/apps.json. That global file moves to the default
// instance only when quince-default is gone; otherwise it stays quince-default's list.
static int per_instance(const fs::path& base) {
    using wsm::runtime::VmPaths;
    using wsm::runtime::instance_apps_file;
    const fs::path root = base / "root";
    const fs::path global = root / "runtime" / "config" / "apps.json";
    const auto list_of = [](const fs::path& file) {
        wsm::runtime::AppRegistry r(file.string());
        r.load();
        std::string ids;
        for (const auto& a : r.list()) ids += a.id + ";";
        return ids;
    };
    {
        wsm::runtime::AppRegistry g(global.string());
        wsm::runtime::AppBundleInfo a;
        a.id = "com.example.alpha";
        g.upsert(a);
        CHECK(g.save());
    }
    const VmPaths def{root, wsm::product::kVmName}, son{root, "sonoma-t"};
    CHECK(instance_apps_file(def) == global.string());
    CHECK(instance_apps_file(son) == (son.config_dir() / "apps.json").string());
    CHECK(!fs::exists(son.config_dir() / "apps.json") && list_of(global) == "com.example.alpha;");   // not the default: nothing moves

    // sonoma-t is the default, but quince-default still exists: the global list stays its own.
    fs::create_directories(def.vm_dir());
    { std::ofstream(def.vm_toml()) << "name = \"quince-default\"\n"; }
    { std::ofstream(root / "runtime" / "config" / "default-instance") << "sonoma-t\n"; }
    CHECK(instance_apps_file(son) == (son.config_dir() / "apps.json").string());
    CHECK(!fs::exists(son.config_dir() / "apps.json") && list_of(global) == "com.example.alpha;");

    // quince-default is gone: its list is the alpha's single list, and moves to the default.
    fs::remove_all(def.vm_dir());
    CHECK(instance_apps_file(son) == (son.config_dir() / "apps.json").string());
    CHECK(!fs::exists(global) && list_of(son.config_dir() / "apps.json") == "com.example.alpha;");

    // An instance that has a list already keeps it; a later global file is not merged in.
    {
        wsm::runtime::AppRegistry g(global.string());
        wsm::runtime::AppBundleInfo b;
        b.id = "com.example.later";
        g.upsert(b);
        CHECK(g.save());
    }
    instance_apps_file(son);
    CHECK(list_of(son.config_dir() / "apps.json") == "com.example.alpha;" && fs::exists(global));
    return 0;
}

int main() {
    const auto base = fs::temp_directory_path() / ("wsmac-registry-json-" + std::to_string(getpid()));
    std::error_code ec;
    fs::remove_all(base, ec);
    fs::create_directories(base);
    int rc = run(base);
    if (rc == 0) rc = per_instance(base);
    fs::remove_all(base, ec);
    if (rc == 0) std::cout << "wsmac_app_registry_json_tests passed\n";
    return rc;
}
