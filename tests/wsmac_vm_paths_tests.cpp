// P3 I1: one value type names every per-instance file; the default instance keeps P0's places.
// K1: the QMP socket follows reims-ctl's own rule (qmp_socket_in, vm.rs:1021-1043).
#include "wsm/paths.hpp"
#include "wsm/vm_paths.hpp"

#include <unistd.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <iostream>
#include <string>

#define CHECK(cond) do { \
    if (!(cond)) { \
        std::cerr << "CHECK FAILED at line " << __LINE__ << ": " #cond "\n"; \
        return 1; \
    } \
} while (0)

// A VM dir whose "<dir>/qmp.sock" is exactly `len` bytes.
static std::filesystem::path dir_with_sock_len(size_t len) {
    return std::filesystem::path("/v") / std::string(len - 3 - 9, 'd');
}

int main() {
    namespace fs = std::filesystem;
    using namespace wsm::runtime;
    const fs::path root = fs::temp_directory_path() / ("wsmac-vm-paths-test-" + std::to_string(getpid()));
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root / "runtime" / "config");

    CHECK(valid_instance_name("wsmac-default") && valid_instance_name("sonoma-2"));
    CHECK(!valid_instance_name("") && !valid_instance_name("Sonoma") && !valid_instance_name("-a") && !valid_instance_name("a/b")
          && !valid_instance_name("..") && !valid_instance_name(std::string(33, 'a')));
    CHECK(valid_instance_name(std::string(32, 'a')));

    auto d = *vm_paths(root, "quince-default");  // default_instance_legacy_paths
    CHECK(d.is_default() && d.ready_marker() == root / "runtime/config/runtime-ready.json" && d.guest_dir() == root / "runtime/config/guest");
    CHECK(d.setup_running() == root / "runtime/config/setup-running");
    CHECK(d.vm_dir() == root / "runtime/reims-ctl/vms/quince-default");
    auto s = *vm_paths(root, "sonoma");
    CHECK(!s.is_default());
    CHECK(s.ready_marker() == root / "runtime/config/instances/sonoma/runtime-ready.json");
    CHECK(s.vm_toml() == root / "runtime/reims-ctl/vms/sonoma/vm.toml");
    CHECK(vm_paths("/r", "sonoma")->qmp_sock() == "/r/runtime/reims-ctl/vms/sonoma/qmp.sock");
    CHECK(s.qmp_sock() == wsm::core::qmp_socket_path(s.vm_dir(), "sonoma"));
    CHECK(!vm_paths(root, "Bad"));

    CHECK(default_instance(root) == "quince-default");
    std::string err;
    CHECK(set_default_instance(root, "sonoma", err) && default_instance(root) == "sonoma");
    CHECK(!set_default_instance(root, "Bad", err) && !err.empty());
    CHECK(default_instance(root) == "sonoma");
    std::ofstream(root / "runtime/config/default-instance", std::ios::trunc) << "Not Valid\n";
    CHECK(default_instance(root) == "quince-default");

    // qmp_socket_path: reims-ctl's rule, so Quince finds the socket reims-ctl made.
    using wsm::core::qmp_socket_path;
    setenv("XDG_RUNTIME_DIR", "/run/user/1000", 1);
    const fs::path d99 = dir_with_sock_len(99), d100 = dir_with_sock_len(100), d111 = dir_with_sock_len(111);
    CHECK((d99 / "qmp.sock").string().size() == 99 && (d100 / "qmp.sock").string().size() == 100);
    CHECK(qmp_socket_path(d99, "quince-default") == d99 / "qmp.sock");
    CHECK(qmp_socket_path(d100, "quince-default") == "/run/user/1000/reims-ctl/quince-default.qmp");
    CHECK(qmp_socket_path(d111, "quince-default") == "/run/user/1000/reims-ctl/quince-default.qmp");
    // Where "<name>.qmp" does not fit: 16 hex of FNV-1a of the name (as reims-ctl's
    // every_name_has_a_qmp_socket_that_binds, vm.rs:1200, names its sockets). The longest name
    // (63) needs a runtime dir longer than /run/user/1000 to reach this.
    const std::string long_rt = "/run/user/1000/" + std::string(26, 'r');
    setenv("XDG_RUNTIME_DIR", long_rt.c_str(), 1);
    CHECK(qmp_socket_path(d100, std::string(63, 'n')) == long_rt + "/reims-ctl/cf08b0f6233bc6a9.qmp");
    setenv("XDG_RUNTIME_DIR", "/run/user/1000", 1);
    // Only [a-z0-9-] names, 1-63: anything else would leave the runtime dir or is no instance.
    for (const std::string& bad : std::initializer_list<std::string>{"../x", "/x", "Bad Name", "", std::string(64, 'n')}) CHECK(qmp_socket_path(d100, bad).empty());
    CHECK(qmp_socket_path(d99, "../x").empty());
    // Parallel lanes under one long root never share a socket.
    const fs::path long_root = fs::path("/home/someone") / std::string(70, 'r');
    CHECK(vm_paths(long_root, "quince-b")->qmp_sock() != vm_paths(long_root, "quince-c")->qmp_sock());
    CHECK(vm_paths(long_root, "quince-b")->qmp_sock() == "/run/user/1000/reims-ctl/quince-b.qmp");
    // No absolute XDG_RUNTIME_DIR: $TMPDIR/reims-ctl-<uid>; a runtime dir too long even for the
    // hash: /tmp/reims-ctl-<uid>.
    const std::string uid = std::to_string(getuid());
    unsetenv("XDG_RUNTIME_DIR");
    const char* old_tmp = std::getenv("TMPDIR");
    const std::string saved_tmp = old_tmp ? old_tmp : "";
    setenv("TMPDIR", "/t", 1);
    CHECK(qmp_socket_path(d100, "a") == "/t/reims-ctl-" + uid + "/a.qmp");
    setenv("TMPDIR", ("/" + std::string(90, 't')).c_str(), 1);
    CHECK(qmp_socket_path(d100, "a") == "/tmp/reims-ctl-" + uid + "/" + "af63dc4c8601ec8c.qmp");
    setenv("TMPDIR", saved_tmp.c_str(), 1);

    fs::remove_all(root, ec);
    std::cout << "wsmac_vm_paths_tests passed\n";
    return 0;
}
