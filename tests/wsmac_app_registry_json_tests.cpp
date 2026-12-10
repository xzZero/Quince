// apps.json through nlohmann/json (TD-19): any text survives a save and load, and a broken
// file never throws.
#include "wsm/app_registry.hpp"

#include <nlohmann/json.hpp>

#include <windows.h>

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
    a.icon_path = "C:\\icons\\a.icns";
    a.arch = wsm::runtime::BinaryArch::Arm64;
    a.requires_arm64_translation = true;
    reg.upsert(a);
    CHECK(reg.save());
    CHECK(!nlohmann::json::parse(reg.to_json(), nullptr, false).is_discarded());

    wsm::runtime::AppRegistry again(file);
    CHECK(again.load());
    wsm::runtime::AppBundleInfo b;
    CHECK(again.find("com.example.tab", b));
    CHECK(b.name == a.name && b.bundle_path == a.bundle_path && b.icon_path == a.icon_path);
    CHECK(b.arch == wsm::runtime::BinaryArch::Arm64 && b.requires_arm64_translation);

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

int main() {
    const auto base = fs::temp_directory_path() / ("wsmac-registry-json-" + std::to_string(GetCurrentProcessId()));
    std::error_code ec;
    fs::remove_all(base, ec);
    fs::create_directories(base);
    const int rc = run(base);
    fs::remove_all(base, ec);
    if (rc == 0) std::cout << "wsmac_app_registry_json_tests passed\n";
    return rc;
}
