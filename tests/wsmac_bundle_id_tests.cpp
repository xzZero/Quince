// App icon paths built from a CFBundleIdentifier the guest controls (review item 13).
#include "wsm/app_registry.hpp"

#include <iostream>
#include <string>

#define CHECK(cond) do { \
    if (!(cond)) { \
        std::cerr << "CHECK FAILED at line " << __LINE__ << ": " #cond "\n"; \
        return 1; \
    } \
} while (0)

int main() {
    using wsm::runtime::app_icon_file;
    using wsm::runtime::valid_bundle_id;
    CHECK(valid_bundle_id("com.apple.TextEdit") && valid_bundle_id("org.mozilla.firefox") && valid_bundle_id("a-b.C9"));
    CHECK(!valid_bundle_id("") && !valid_bundle_id(std::string(256, 'a')) && valid_bundle_id(std::string(255, 'a')));
    CHECK(!valid_bundle_id("..") && !valid_bundle_id("com..x") && !valid_bundle_id("..\\..\\Startup\\x"));
    CHECK(!valid_bundle_id("a/b") && !valid_bundle_id("a\\b") && !valid_bundle_id("C:x") && !valid_bundle_id("a b"));
    CHECK(!valid_bundle_id("com.x_y") && !valid_bundle_id("caf\xC3\xA9"));
    CHECK(app_icon_file("H:\\WSMac", "com.apple.TextEdit", ".ico") == "H:\\WSMac\\runtime\\apps\\icons\\com.apple.TextEdit.ico");
    CHECK(app_icon_file("H:\\WSMac", "..\\..\\x", ".png").empty());
    std::cout << "wsmac_bundle_id_tests passed\n";
    return 0;
}
