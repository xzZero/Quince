// P3 B2 (TD-07): every reims-ctl command line comes from one builder; --extra-args replaces the
// whole list, so its value is built in one place; the reims-ctl version is checked.
#include "wsm/reims_args.hpp"
#include "wsm/reims_contract.hpp"

#include <windows.h>

#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

#define CHECK(cond) do { \
    if (!(cond)) { \
        std::cerr << "CHECK FAILED at line " << __LINE__ << ": " #cond "\n"; \
        return 1; \
    } \
} while (0)

static size_t count(const std::string& s, const std::string& sub) {
    size_t n = 0;
    for (size_t at = s.find(sub); at != std::string::npos; at = s.find(sub, at + sub.size())) ++n;
    return n;
}

int main() {
    using namespace wsm::runtime;
    const auto sonoma = *vm_paths("X:\\root", "sonoma");

    const std::string all = extra_args_value({true, "X:\\p", "X:\\s"});
    CHECK(count(all, "drive.disk.l2-cache-size=32M") == 1 && count(all, "drive.disk.cache.no-flush=on") == 1);
    CHECK(count(all, "X:/p") + count(all, "X:\\p") == 1);   // the payload drive, once
    CHECK(count(all, "X:/s/cap.sock") == 1 && count(all, "X:/s/in.sock") == 1);
    CHECK(extra_args_value(ExtraArgs{}).empty());
    // The list reims-ctl saves for a value (its shlex split), which apply_profile compares (H1).
    CHECK(extra_args_list(ExtraArgs{false, {}, "X:\\s"}) ==
          (std::vector<std::string>{"-vnc", "unix:X:/s/vnc.sock,display=gfx", "-set", "drive.disk.detect-zeroes=on", "-set",
                                    "drive.disk.l2-cache-size=32M", "-qmp", "unix:X:/s/in.sock,server=on,wait=off", "-qmp",
                                    "unix:X:/s/cap.sock,server=on,wait=off"}));
    CHECK(extra_args_list(ExtraArgs{false, {}, "X:\\it's"})[1] == "unix:X:/it's/vnc.sock,display=gfx");
    CHECK(extra_args_list(ExtraArgs{}).empty());

    const std::string c = create_args(sonoma, "sonoma", std::nullopt, 5120, 4, 53222);
    CHECK(c.rfind("create sonoma --macos sonoma --offline", 0) == 0);
    CHECK(c.find("--memory 5120M --cpus 4 --ssh-port 53222") != std::string::npos);
    CHECK(c.find("--network false") != std::string::npos && c.find("--audio false") != std::string::npos);
    const std::string ci = create_args(sonoma, "sonoma", std::filesystem::path("X:\\i\\macOS-Sonoma-x-offline-installer.img"), 8192, 6, 2322);
    CHECK(ci.rfind("create sonoma --installer \"X:\\i\\macOS-Sonoma-x-offline-installer.img\"", 0) == 0);
    CHECK(ci.find("--macos") == std::string::npos);   // reims-ctl: --macos conflicts with --installer

    bool threw = false;
    try { (void)extra_args_value({false, "X:\\bad\"dir", ""}); } catch (const std::invalid_argument&) { threw = true; }
    CHECK(threw);
    threw = false;
    try { (void)create_args(sonoma, "sonoma", std::filesystem::path("X:\\a\"b.img"), 5120, 4, 0); } catch (const std::invalid_argument&) { threw = true; }
    CHECK(threw);
    threw = false;
    try { (void)set_gpu_args(VmPaths{"X:\\root", "Bad Name"}, "auto"); } catch (const std::invalid_argument&) { threw = true; }
    CHECK(threw);

    CHECK(set_extra_args(sonoma, ExtraArgs{}) == "set sonoma --extra-args \"\"");
    CHECK(set_gpu_args(sonoma, "auto") == "set sonoma --gpu auto");
    CHECK(delete_args(sonoma, false) == "delete sonoma --yes");
    CHECK(delete_args(sonoma, true) == "delete sonoma --keep-files --yes");

    CHECK(check_reims_version(kReimsCtlVersion) == ReimsVersion::Match);
    CHECK(check_reims_version(std::string(kReimsCtlVersion) + "\r\n") == ReimsVersion::Match);
    CHECK(check_reims_version("reims-ctl 0.0.1") == ReimsVersion::Mismatch);
    CHECK(check_reims_version("") == ReimsVersion::Missing);
    std::cout << "wsmac_reims_args_tests passed\n";
    return 0;
}
