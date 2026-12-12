// The first-boot payload holds the runtime password and kcpassword in clear text: it is removed on
// every exit path, including a cancelled setup (an exception) and an early return. While it exists
// it is private (0700 folder, 0600 files). The setup plan reports KVM from probe_kvm.
// K5: the create step finds reims-util's online installers (checked, SHA-256 before create), uses
// reims-ctl's catalog only for Tahoe, and gives each version its display (graphics_for).
#include "wsm/host_probe.hpp"
#include "wsm/provisioner.hpp"
#include "wsm/secret_file.hpp"
#include "wsm/setup_payload.hpp"
#include "wsm/vm_paths.hpp"

#include <sys/stat.h>
#include <unistd.h>

#include <filesystem>
#include <fstream>
#include <functional>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <iterator>
#include <map>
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

static std::string slurp(const fs::path& p) {
    std::ifstream in(p);
    return std::string(std::istreambuf_iterator<char>(in), {});
}

// A fake online installer: sparse (no disk blocks), its last 512 bytes start "koly" when koly is
// set, plus a .sha256 sidecar written by sha256sum in the file's folder. Identical fakes are
// hashed once (each is hundreds of MiB).
static void make_dmg(const fs::path& f, uint64_t size, bool koly) {
    static std::map<std::pair<uint64_t, bool>, std::string> hashed;
    fs::create_directories(f.parent_path());
    { std::ofstream(f, std::ios::binary | std::ios::trunc); }
    fs::resize_file(f, size);
    if (koly) {
        std::fstream io(f, std::ios::binary | std::ios::in | std::ios::out);
        io.seekp(static_cast<std::streamoff>(size - 512));
        io.write("koly", 4);
    }
    const fs::path sidecar = f.string() + ".sha256";
    if (const auto it = hashed.find({size, koly}); it != hashed.end()) {
        std::ofstream(sidecar) << it->second << "  " << f.filename().string() << "\n";
        return;
    }
    const std::string cmd = "cd '" + f.parent_path().string() + "' && sha256sum '" + f.filename().string() + "' > '" +
                            f.filename().string() + ".sha256'";
    if (std::system(cmd.c_str()) != 0) std::cerr << "sha256sum failed for " << f << "\n";
    hashed[{size, koly}] = slurp(sidecar).substr(0, 64);
}

// Cancels p, then runs its create step: "cancelled" when it ends with SetupCancelled (the normal
// cancel outcome), else "returned: <error>".
namespace wsm::runtime {
struct ProvisionerTestAccess {
    static std::string cancelled_create(Provisioner& p) {
        p.cancel_.cancel();
        try {
            p.step_create_runtime();
            return "returned: " + p.snapshot().error;
        } catch (const Provisioner::SetupCancelled&) {
            return "cancelled";
        }
    }
    static bool installer_online(const Provisioner& p) { return p.installer_online(); }
    // WSMac L-120: the detail a cancel shows while reims-ctl's group ends (a cancel needs a running setup).
    static std::string cancel_detail(Provisioner& p) {
        p.running_ = true;
        std::string err;
        const bool ok = p.cancel(err);
        p.running_ = false;
        p.cancel_.reset();
        return ok ? p.snapshot().detail : err;
    }
};
} // namespace wsm::runtime

int main(int argc, char** argv) {
    if (argc < 2) { std::cerr << "usage: wsmac_setup_payload_tests <fake_reims_ctl>\n"; return 2; }
    const fs::path fake = argv[1];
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
    // K5: the create step per macOS version, against the fake reims-ctl (it records its argv).
    setenv("XDG_CONFIG_HOME", (base / "config").c_str(), 1);   // quince.conf's [runtime] graphics
    const auto conf = [&](const char* g) {
        fs::create_directories(base / "config/quince");
        std::ofstream(base / "config/quince/quince.conf") << "[runtime]\ngraphics = " << g << "\n";
    };
    conf("reims-vgpu");
    struct Created { bool ok; std::string error, calls; bool reuse, online; };
    int n = 0;
    // A fresh root whose default instance records slug; prepare adds installers or config.
    const auto create = [&](const char* slug, const std::function<void(const fs::path&)>& prepare) {
        const fs::path r = base / ("k5-" + std::to_string(++n));
        fs::create_directories(r / "cache/cargo/bin");
        fs::copy_file(fake, r / "cache/cargo/bin/reims-ctl");
        { std::ofstream(r / "cache/cargo/bin/calls.log"); }
        const auto vm = wsm::runtime::active_vm(r.string());
        fs::create_directories(vm.config_dir());
        std::ofstream(vm.config_dir() / "macos") << slug << "\n";
        prepare(r);
        wsm::runtime::Provisioner p(r.string());
        const auto plan = p.plan();
        const bool ok = p.step_create_runtime();
        return Created{ok, p.snapshot().error, slurp(r / "cache/cargo/bin/calls.log"), plan.reuse_installer, plan.installer_online};
    };
    const auto installers = [](const fs::path& r) { return r / "runtime/reims-ctl/installers"; };
    const auto none = [](const fs::path&) {};
    const auto sonoma_dmg = [&](const fs::path& r) { make_dmg(installers(r) / "macOS-Sonoma-online-installer.dmg", 400ull << 20, true); };
    const std::string needs = "macOS Sonoma needs an installer image: put macOS-Sonoma-online-installer.dmg";
    {   // sonoma, no installer: not in reims-ctl's catalog, so it fails before any download
        const auto c = create("sonoma", none);
        CHECK(!c.ok && c.error.rfind(needs, 0) == 0 && c.calls.find("create") == std::string::npos);
    }
    {   // sonoma, an online installer: found, checked, created from it with the network on
        fs::path dmg;
        const auto c = create("sonoma", [&](const fs::path& r) { sonoma_dmg(r); dmg = installers(r) / "macOS-Sonoma-online-installer.dmg"; });
        CHECK(c.ok && c.reuse && c.online);
        CHECK(c.calls.find("create quince-default --installer " + dmg.string() + " ") != std::string::npos);
        CHECK(c.calls.find("--graphics vmware-svga") != std::string::npos && c.calls.find("--network true") != std::string::npos);
        CHECK(c.calls.find("--offline") == std::string::npos && c.calls.find("--macos") == std::string::npos);
    }
    {   // a cancel during "Checking the installer" is setup's cancel, not a failed check
        const fs::path r = base / "k5-cancel";
        fs::create_directories(r / "cache/cargo/bin");
        fs::copy_file(fake, r / "cache/cargo/bin/reims-ctl");
        const auto vm = wsm::runtime::active_vm(r.string());
        fs::create_directories(vm.config_dir());
        std::ofstream(vm.config_dir() / "macos") << "sonoma\n";
        sonoma_dmg(r);
        wsm::runtime::Provisioner p(r.string());
        CHECK(wsm::runtime::ProvisionerTestAccess::cancelled_create(p) == "cancelled");
        CHECK(wsm::runtime::ProvisionerTestAccess::cancel_detail(p) == "Stopping. This can take a few minutes.");
    }
    {   // a wrong sidecar: refused before create
        const auto c = create("sonoma", [&](const fs::path& r) {
            sonoma_dmg(r);
            std::ofstream(installers(r) / "macOS-Sonoma-online-installer.dmg.sha256")
                << std::string(64, 'a') << "  macOS-Sonoma-online-installer.dmg\n";
        });
        CHECK(!c.ok && c.error.find("does not match its recorded SHA-256") != std::string::npos);
        CHECK(c.calls.find("create") == std::string::npos);
    }
    {   // without koly, or at 1 KB: not an installer
        auto c = create("sonoma", [&](const fs::path& r) { make_dmg(installers(r) / "macOS-Sonoma-online-installer.dmg", 400ull << 20, false); });
        CHECK(!c.ok && !c.reuse && c.error.rfind(needs, 0) == 0 && c.calls.find("create") == std::string::npos);
        c = create("sonoma", [&](const fs::path& r) { make_dmg(installers(r) / "macOS-Sonoma-online-installer.dmg", 1024, true); });
        CHECK(!c.ok && !c.reuse && c.error.rfind(needs, 0) == 0 && c.calls.find("create") == std::string::npos);
    }
    {   // tahoe, no installer: reims-ctl's own catalog, offline, reims Metal
        auto c = create("tahoe", none);
        CHECK(c.ok && !c.reuse && c.calls.find("--macos tahoe --offline") != std::string::npos);
        CHECK(c.calls.find("--graphics reims-vgpu") != std::string::npos && c.calls.find("--network false") != std::string::npos);
        conf("vmware-svga");
        c = create("tahoe", none);
        CHECK(c.ok && c.calls.find("--graphics vmware-svga") != std::string::npos);
        conf("reims-vgpu");
        // P1-M4: the owner's Tahoe online installer
        c = create("tahoe", [&](const fs::path& r) { make_dmg(installers(r) / "macOS-Tahoe-online-installer.dmg", 400ull << 20, true); });
        CHECK(c.ok && c.online && c.calls.find("--installer ") != std::string::npos && c.calls.find("--offline") == std::string::npos);
        CHECK(c.calls.find("--graphics reims-vgpu") != std::string::npos && c.calls.find("--network true") != std::string::npos);
    }
    {   // L-111: reims-ctl gpus says "No Vulkan GPU found" (and exits 0): refused before any download or create
        const auto c = create("tahoe", [](const fs::path& r) { std::ofstream(r / "cache/cargo/bin/no-vulkan"); });
        CHECK(!c.ok && c.error.rfind("This PC's graphics driver has no Vulkan support", 0) == 0);
        CHECK(c.calls.find("create") == std::string::npos);
        // Only reims-vgpu needs Vulkan: a Sonoma create (vmware-svga, the CLI-only display) still goes through,
        // and so does Tahoe with [runtime] graphics = vmware-svga.
        const auto no_vulkan = [&](const fs::path& r) { std::ofstream(r / "cache/cargo/bin/no-vulkan"); };
        auto s = create("sonoma", [&](const fs::path& r) { sonoma_dmg(r); no_vulkan(r); });
        CHECK(s.ok && s.calls.find("--graphics vmware-svga") != std::string::npos);
        conf("vmware-svga");
        s = create("tahoe", no_vulkan);
        conf("reims-vgpu");
        CHECK(s.ok && s.calls.find("--graphics vmware-svga") != std::string::npos);
    }
    {   // installer-path.txt naming a Sonoma dmg outside the installers folder
        fs::path dmg;
        const auto c = create("sonoma", [&](const fs::path& r) {
            dmg = r / "elsewhere/macOS-Sonoma-online-installer.dmg";
            make_dmg(dmg, 400ull << 20, true);
            fs::create_directories(r / "runtime/config");
            std::ofstream(r / "runtime/config/installer-path.txt") << dmg.string() << "\n";
        });
        CHECK(c.ok && c.online && c.calls.find("--installer " + dmg.string() + " ") != std::string::npos);
    }
    {   // a backslash in the path: sha256sum prefixes its line with "\", which is not part of the hash
        fs::path dmg;
        const auto c = create("sonoma", [&](const fs::path& r) {
            dmg = r / "else\\where/macOS-Sonoma-online-installer.dmg";
            make_dmg(dmg, 400ull << 20, true);
            fs::create_directories(r / "runtime/config");
            std::ofstream(r / "runtime/config/installer-path.txt") << dmg.string() << "\n";
        });
        CHECK(c.ok && c.online && c.calls.find("--installer " + dmg.string() + " ") != std::string::npos);
    }
    {   // L-114 fix round 1: the route is the one recorded at create, whatever the folder holds on Try again
        const auto fresh = [&](const char* name, const char* slug) {
            const fs::path r = base / name;
            fs::create_directories(r / "cache/cargo/bin");
            fs::copy_file(fake, r / "cache/cargo/bin/reims-ctl");
            { std::ofstream(r / "cache/cargo/bin/calls.log"); }
            fs::create_directories(wsm::runtime::active_vm(r.string()).config_dir());
            std::ofstream(wsm::runtime::active_vm(r.string()).config_dir() / "macos") << slug << "\n";
            return r;
        };
        // the fake reims-ctl writes no vm.toml; a real create does
        const auto created = [](const fs::path& r) {
            const auto vm = wsm::runtime::active_vm(r.string());
            fs::create_directories(vm.vm_dir());
            std::ofstream(vm.vm_toml()) << "name = 'x'\n";
        };
        const auto offline_img = [&](const fs::path& r, const char* name) {
            const fs::path img = installers(r) / name;
            { std::ofstream(img, std::ios::binary); }
            fs::resize_file(img, 11ull * 1000 * 1000 * 1000);   // sparse: no disk blocks
        };
        using wsm::runtime::ProvisionerTestAccess;
        {   // created online; then the online image goes and an offline one arrives
            const fs::path r = fresh("k5-route-online", "sonoma");
            sonoma_dmg(r);
            { wsm::runtime::Provisioner p(r.string()); CHECK(p.step_create_runtime()); CHECK(ProvisionerTestAccess::installer_online(p)); }
            created(r);
            fs::remove(installers(r) / "macOS-Sonoma-online-installer.dmg");
            fs::remove(installers(r) / "macOS-Sonoma-online-installer.dmg.sha256");
            offline_img(r, "macOS-Sonoma-14.8-23J0-offline-installer.img");
            { std::ofstream(r / "cache/cargo/bin/calls.log", std::ios::trunc); }
            wsm::runtime::Provisioner p(r.string());
            CHECK(p.plan().reuse_installer && !p.plan().installer_online);   // the folder now says offline
            CHECK(p.step_create_runtime());                                   // Try again: reuses the runtime
            CHECK(slurp(r / "cache/cargo/bin/calls.log").find("create") == std::string::npos);   // no new create or download
            CHECK(ProvisionerTestAccess::installer_online(p));                // still the attached recovery image
        }
        {   // created offline (Tahoe catalog); then an online image appears: never an inferred online install
            const fs::path r = fresh("k5-route-offline", "tahoe");
            { wsm::runtime::Provisioner p(r.string()); CHECK(p.step_create_runtime()); CHECK(!ProvisionerTestAccess::installer_online(p)); }
            created(r);
            make_dmg(installers(r) / "macOS-Tahoe-online-installer.dmg", 400ull << 20, true);
            wsm::runtime::Provisioner p(r.string());
            CHECK(p.plan().installer_online);
            CHECK(p.step_create_runtime());
            CHECK(!ProvisionerTestAccess::installer_online(p));
        }
    }
    {   // L-114: only the online installer's staging call carries the flag
        using wsm::runtime::stage_installer_command;
        CHECK(stage_installer_command(true) == "WSM_INSTALL_ONLINE=1 sh /tmp/wsm-stage-installer.sh \"$V\"");
        CHECK(stage_installer_command(false) == "sh /tmp/wsm-stage-installer.sh \"$V\"");
        // online install wait: disk 0 -> 15 (download) -> 30 (prepared) -> 32.5 GB (first boot), rising, under 92 %
        using wsm::runtime::install_wait_percent;
        double last = 0;
        for (const uint64_t gb10 : {0, 150, 300, 325}) {
            const double pct = install_wait_percent(gb10 * 100000000ull);
            CHECK(pct >= 58 && pct < 92 && (gb10 == 0 || pct > last));
            last = pct;
        }
        CHECK(install_wait_percent(100ull << 30) == 92);
        // cap: 4 h offline; online adds the download at 1 MB/s (Sequoia 17 GB: +17000 s)
        CHECK(wsm::runtime::install_wait_cap_s(false, 17000000000ull) == 4 * 3600);
        CHECK(wsm::runtime::install_wait_cap_s(true, 17000000000ull) == 4 * 3600 + 17000);
    }
    unsetenv("XDG_CONFIG_HOME");
    fs::remove_all(base);
    std::cout << "wsmac_setup_payload_tests passed\n";
    return 0;
}
