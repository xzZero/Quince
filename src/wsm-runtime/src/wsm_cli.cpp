#include "wsm/app_registry.hpp"
#include "wsm/host_probe.hpp"
#include "wsm/product.hpp"
#include "wsm/vm_manager.hpp"
#include "wsm/vm_paths.hpp"

#include <sys/utsname.h>

#include <filesystem>
#include <iostream>
#include <string>

namespace fs = std::filesystem;

static void print_usage() {
    const std::string x = wsm::product::kCliExe;
    std::cout << x << ": Quince debug CLI\n"
              << "Usage:\n"
              << "  " << x << " doctor   Check /dev/kvm, the GPU, Vulkan and storage; one ok:/fail: line each\n"
              << "  " << x << " vm-cmd   Print the configured QEMU command\n"
              << "  " << x << " apps     List registered macOS applications\n";
}

// Vulkan loader ICD manifests: the same places the loader reads (system and /etc).
static bool vulkan_icd_present() {
    for (const char* d : {"/usr/share/vulkan/icd.d", "/etc/vulkan/icd.d", "/usr/local/share/vulkan/icd.d"}) {
        std::error_code ec;
        if (fs::directory_iterator(d, ec) != fs::directory_iterator()) return true;
    }
    return false;
}

static int doctor() {
    const auto r = wsm::core::probe_host_system();
    bool bad = false;
    auto line = [&](bool ok, const std::string& text) {
        std::cout << (ok ? "ok: " : "fail: ") << text << "\n";
        bad |= !ok;
    };
    line(r.kvm.device_usable, r.kvm.device_usable ? "/dev/kvm usable" : wsm::core::kvm_unavailable_message(r.kvm));
    line(r.primary_gpu.vendor_id != 0, r.primary_gpu.vendor_id ? "primary GPU " + r.primary_gpu.name : "no primary GPU found in /sys/class/drm");
    line(vulkan_icd_present(), vulkan_icd_present() ? "Vulkan ICD installed" : "no Vulkan ICD manifest (install the GPU's Vulkan driver)");
    // shortcut: 20 GiB is a rough floor for a first import, not the installer's real need; upgrade when one is defined.
    const uint64_t gib = r.storage_free_bytes >> 30;
    line(gib >= 20, std::to_string(gib) + " GiB free under " + r.wsm_root + (gib >= 20 ? "" : " (need 20)"));
    const auto nv = wsm::core::check_nvidia({}, [] { utsname u{}; ::uname(&u); return std::string(u.release); }(), ::getenv);
    const auto nvl = wsm::core::nvidia_doctor_lines(nv);
    for (size_t i = 0; i < nvl.size(); ++i) line(i > 0 || (nv.state != "no-module" && nv.state != "mismatch"), nvl[i]);
    return bad ? 1 : 0;
}

int main(int argc, char** argv) {
    const std::string cmd = argc >= 2 ? argv[1] : "";

    if (cmd == "doctor") return doctor();

    if (cmd == "vm-cmd") {
        std::cout << wsm::core::VmManager().build_qemu_command(wsm::core::VmConfig{}) << "\n";
        return 0;
    }

    if (cmd == "apps") {
        const fs::path root = wsm::core::resolve_wsm_root();
        wsm::runtime::AppRegistry reg(wsm::runtime::instance_apps_file(wsm::runtime::active_vm(root)));
        reg.load();
        std::cout << reg.to_json();
        return 0;
    }

    print_usage();
    return 1;
}
