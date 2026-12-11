// The first-boot payload holds the runtime password and kcpassword in clear text: it is removed on
// every exit path, including a cancelled setup (an exception) and an early return. While it exists
// it is private (0700 folder, 0600 files). The setup plan reports KVM from probe_kvm.
#include "wsm/host_probe.hpp"
#include "wsm/provisioner.hpp"
#include "wsm/secret_file.hpp"
#include "wsm/setup_payload.hpp"
#include "wsm/vm_paths.hpp"

#include <sys/stat.h>
#include <unistd.h>

#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>

#define CHECK(cond) do { \
    if (!(cond)) { \
        std::cerr << "CHECK FAILED at line " << __LINE__ << ": " #cond "\n"; \
        return 1; \
    } \
} while (0)

namespace fs = std::filesystem;

static unsigned mode_of(const fs::path& p) {
    struct stat st{};
    return lstat(p.c_str(), &st) == 0 ? (st.st_mode & 07777) : 0xffff;
}

// The folder is 0700 and every file in it 0600.
static bool payload_private(const fs::path& dir) {
    if (mode_of(dir) != 0700) return false;
    int files = 0;
    for (const auto& e : fs::directory_iterator(dir)) {
        if (mode_of(e.path()) != 0600) { std::cerr << e.path() << " has mode " << std::oct << mode_of(e.path()) << "\n"; return false; }
        ++files;
    }
    return files > 0;
}

int main() {
    const fs::path base = fs::temp_directory_path() / ("wsmac-payload-" + std::to_string(getpid()));
    const fs::path dir = base / "wsm-payload";
    auto fill = [&] {
        fs::create_directories(dir);
        std::ofstream(dir / "password") << "secret";
        std::ofstream(dir / "kcpassword") << "xored";
    };
    {
        wsm::runtime::SetupPayloadGuard guard(dir.string());
        fill();
    }
    CHECK(!fs::exists(dir));                       // normal or early return
    try {
        wsm::runtime::SetupPayloadGuard guard(dir.string());
        fill();
        throw std::runtime_error("cancelled");
    } catch (const std::runtime_error&) {}
    CHECK(!fs::exists(dir));                       // cancel unwinds through it
    { wsm::runtime::SetupPayloadGuard guard(dir.string()); }   // nothing there: no error

    // C2: the plan's KVM state is probe_kvm's, and the sockets fit with XDG_RUNTIME_DIR set (CTest sets it).
    const fs::path root = base / "root";
    fs::create_directories(root);
    {
        wsm::runtime::Provisioner p(root.string());
        const auto plan = p.plan();
        CHECK(plan.kvm_ready == wsm::core::probe_kvm().device_usable);
        CHECK(plan.kvm_ready == plan.kvm_problem.empty());
        CHECK(plan.socket_path_ok);
    }
    // C2: make_payload with a saved password: a private folder, private files, the password kept.
    {
        const auto guest = wsm::runtime::active_vm(root.string()).guest_dir();
        CHECK(wsm::core::write_secret_file(guest / "password", "saved-password-1"));
        wsm::runtime::Provisioner p(root.string());
        const fs::path payload = root / "cache" / "tmp" / "wsm-payload";
        std::string err;
        CHECK(p.make_payload(payload.string(), err));
        CHECK(err.empty());
        CHECK(mode_of(payload) == 0700);
        CHECK(payload_private(payload));
        std::ifstream pw(payload / "password");
        std::string text;
        std::getline(pw, text);
        CHECK(text == "saved-password-1");
        CHECK(fs::exists(payload / "authorized_keys") && fs::exists(payload / "kcpassword") &&
              fs::exists(payload / "wsm-offline-setup.sh") && !fs::exists(payload / "password-new"));
        CHECK(*wsm::core::read_secret_file(guest / "password") == "saved-password-1");
        CHECK(mode_of(guest / "id_ed25519") == 0600);
    }
    fs::remove_all(base);
    std::cout << "wsmac_setup_payload_tests passed\n";
    return 0;
}
