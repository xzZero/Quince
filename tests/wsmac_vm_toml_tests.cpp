// P3 I2: one vm.toml reader with one set of defaults; the installer is chosen by macOS name (TD-39).
#include "wsm/vm_toml.hpp"

#include <unistd.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

#define CHECK(cond) do { \
    if (!(cond)) { \
        std::cerr << "CHECK FAILED at line " << __LINE__ << ": " #cond "\n"; \
        return 1; \
    } \
} while (0)

int main() {
    namespace fs = std::filesystem;
    using namespace wsm::runtime;
    const fs::path dir = fs::temp_directory_path() / ("wsmac-vm-toml-test-" + std::to_string(getpid()));
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir);

    // The owner's vm.toml (paths replaced): reims-ctl writes memory_mib and [network] ssh_port.
    auto owner = read_vm_toml(WSMAC_VM_TOML_FIXTURE);
    CHECK(owner && owner->cpus == 4 && owner->memory_mib == 5120 && owner->ssh_port == 2322);
    CHECK(owner->gpu == "8086:3e92");
    CHECK(owner->graphics == "reims-vgpu");
    std::ofstream(dir / "svga.toml") << "name = \"x\"\ngraphics = \"vmware-svga\"\n";
    CHECK(read_vm_toml(dir / "svga.toml")->graphics == "vmware-svga");

    std::ofstream(dir / "g.toml") << "name = \"x\"\ncpus = 6\nmemory = \"8G\"\nmacos = \"sonoma\"\n";
    auto g = read_vm_toml(dir / "g.toml");
    CHECK(g && g->memory_mib == 8192 && g->cpus == 6 && g->macos == "sonoma" && g->ssh_port == 0);
    std::ofstream(dir / "m.toml") << "memory = \"6144M\"\n";
    CHECK(read_vm_toml(dir / "m.toml")->memory_mib == 6144);
    std::ofstream(dir / "d.toml") << "name = \"x\"\n";
    auto d = read_vm_toml(dir / "d.toml");
    CHECK(d && d->cpus == 4 && d->memory_mib == 5120 && d->graphics == "reims-vgpu");   // reims-ctl: none named = reims-vgpu
    // ssh_port only counts in [network]; a same-named key elsewhere is ignored.
    std::ofstream(dir / "s.toml") << "[other]\nssh_port = 1\n[network]\nssh_port = 53222\n";
    CHECK(read_vm_toml(dir / "s.toml")->ssh_port == 53222);
    CHECK(!read_vm_toml(dir / "missing.toml"));

    // Security review H1: extra_args is the parsed top-level list, not text found anywhere in the
    // file, so a comment naming WSMac's options can't keep a foreign list.
    CHECK(owner->extra_args.size() == 10 && owner->extra_args[1] == "127.0.0.1:25,display=gfx" &&
          owner->extra_args[9] == "unix:X:/vm/wsm-cap.sock,server=on,wait=off");
    CHECK(owner->mac == "52:54:00:c0:67:bb");
    std::ofstream(dir / "x.toml") << "# unix:C:/s/cap.sock l2-cache-size=32M\nname = \"x\"\n"
                                     "extra_args = [\"-drive\", 'file=C:\\x', \"a\\\"b\"] # -qmp\n[q35]\nextra_args = [\"no\"]\n";
    const auto x = read_vm_toml(dir / "x.toml");
    CHECK(x && x->extra_args == (std::vector<std::string>{"-drive", "file=C:\\x", "a\"b"}));
    CHECK(read_vm_toml(dir / "d.toml")->extra_args.empty());

    // Installer by name, regardless of order; reims-util names them macOS-<Name>-<ver>-...
    const fs::path tahoe = dir / "macOS-Tahoe-26.7.3-25G342-offline-installer.img";
    const fs::path sonoma = dir / "macOS-Sonoma-14.7-23H124-offline-installer.img";
    std::ofstream(tahoe) << "t";
    std::ofstream(sonoma) << "s";
    CHECK(pick_installer({tahoe, sonoma}, "sonoma") == sonoma);
    CHECK(pick_installer({sonoma, tahoe}, "sonoma") == sonoma);
    CHECK(pick_installer({sonoma, tahoe}, "tahoe") == tahoe);
    CHECK(!pick_installer({tahoe, sonoma}, "sequoia"));
    // Several matches: the newest by write time, never "last entry wins".
    const fs::path sonoma2 = dir / "macOS-Sonoma-14.6-23G80-offline-installer.img";
    std::ofstream(sonoma2) << "s2";
    fs::last_write_time(sonoma2, fs::last_write_time(sonoma) - std::chrono::hours(24));
    CHECK(pick_installer({sonoma, sonoma2}, "sonoma") == sonoma);
    CHECK(pick_installer({sonoma2, sonoma}, "sonoma") == sonoma);

    fs::remove_all(dir, ec);
    std::cout << "wsmac_vm_toml_tests passed\n";
    return 0;
}
