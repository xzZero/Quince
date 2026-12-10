// P3 I1: one value type names every per-instance file; the default instance keeps P0's places.
#include "wsm/vm_paths.hpp"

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

int main() {
    namespace fs = std::filesystem;
    using namespace wsm::runtime;
    const fs::path root = fs::temp_directory_path() / ("wsmac-vm-paths-test-" + std::to_string(GetCurrentProcessId()));
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root / "runtime" / "config");

    CHECK(valid_instance_name("wsmac-default") && valid_instance_name("sonoma-2"));
    CHECK(!valid_instance_name("") && !valid_instance_name("Sonoma") && !valid_instance_name("-a") && !valid_instance_name("a/b")
          && !valid_instance_name("..") && !valid_instance_name(std::string(33, 'a')));
    CHECK(valid_instance_name(std::string(32, 'a')));

    auto d = *vm_paths(root, "wsmac-default");  // default_instance_legacy_paths
    CHECK(d.is_default() && d.ready_marker() == root / "runtime/config/runtime-ready.json" && d.guest_dir() == root / "runtime/config/guest");
    CHECK(d.setup_running() == root / "runtime/config/setup-running");
    CHECK(d.vm_dir() == root / "runtime/reims-ctl/vms/wsmac-default");
    auto s = *vm_paths(root, "sonoma");
    CHECK(!s.is_default());
    CHECK(s.ready_marker() == root / "runtime/config/instances/sonoma/runtime-ready.json");
    CHECK(s.vm_toml() == root / "runtime/reims-ctl/vms/sonoma/vm.toml");
    CHECK(s.qmp_sock() == root / "runtime/reims-ctl/vms/sonoma/qmp.sock");
    CHECK(!vm_paths(root, "Bad"));

    CHECK(default_instance(root) == "wsmac-default");
    std::string err;
    CHECK(set_default_instance(root, "sonoma", err) && default_instance(root) == "sonoma");
    CHECK(!set_default_instance(root, "Bad", err) && !err.empty());
    CHECK(default_instance(root) == "sonoma");
    std::ofstream(root / "runtime/config/default-instance", std::ios::trunc) << "Not Valid\n";
    CHECK(default_instance(root) == "wsmac-default");

    fs::remove_all(root, ec);
    std::cout << "wsmac_vm_paths_tests passed\n";
    return 0;
}
