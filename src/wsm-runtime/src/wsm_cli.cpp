#include "wsm/app_registry.hpp"
#include "wsm/gpu_choice.hpp"
#include "wsm/host_probe.hpp"
#include "wsm/macos_profile.hpp"
#include "wsm/reims_runner.hpp"
#include "wsm/product.hpp"
#include "wsm/vm_manager.hpp"
#include "wsm/vm_paths.hpp"

#include <sys/utsname.h>

#include <chrono>
#include <filesystem>
#include <iostream>
#include <string>

namespace fs = std::filesystem;

static void print_usage() {
    const std::string x = wsm::product::kCliExe;
    std::cout << x << ": Quince debug CLI\n"
              << "Usage:\n"
              << "  " << x << " doctor   Check KVM, the GPU, Vulkan and storage; one ok:/fail: line each\n"
              << "  " << x << " vm-cmd   Print the configured QEMU command\n"
              << "  " << x << " apps     List registered macOS applications\n";
}

// Vulkan loader ICD manifests (*.json), where the loader reads them.
static bool vulkan_manifest_present() {
    for (const char* d : {"/usr/share/vulkan/icd.d", "/etc/vulkan/icd.d", "/usr/local/share/vulkan/icd.d"}) {
        std::error_code ec;
        for (fs::directory_iterator it(d, ec), end; !ec && it != end; it.increment(ec))
            if (it->path().extension() == ".json") return true;
    }
    return false;
}

static int doctor() {
    const std::string root = wsm::core::resolve_wsm_root();
    const auto r = wsm::core::probe_host_system(root);
    bool bad = false;
    auto line = [&](bool ok, const std::string& text) {
        std::cout << (ok ? "ok: " : "fail: ") << text << "\n";
        bad |= !ok;
    };
    if (wsm::core::runtime_emulated()) line(true, "TCG (slow): the runtime is emulated, /dev/kvm is not needed");
    else line(r.kvm.device_usable, r.kvm.device_usable ? "/dev/kvm usable" : wsm::core::kvm_unavailable_message(r.kvm));
    line(r.primary_gpu.vendor_id != 0, r.primary_gpu.vendor_id ? "primary GPU " + r.primary_gpu.name : "no primary GPU found in /sys/class/drm");
    // The GPUs reims-ctl can use, when it is installed; else only the Vulkan loader's manifests.
    const fs::path reims = root.empty() ? fs::path() : wsm::core::tool_path("reims-ctl", root);
    std::error_code ec;
    if (!reims.empty() && fs::is_regular_file(reims, ec)) {
        const auto run = wsm::runtime::run_reims(reims.string(), root, "gpus", std::chrono::seconds(10));
        const auto gpus = wsm::runtime::parse_reims_gpus(run.output);
        line(run.exit_code == 0 && !gpus.empty(), gpus.empty() ? "reims-ctl lists no usable GPU" : "reims-ctl lists " + std::to_string(gpus.size()) + " GPU(s), first: " + gpus.front().name);
    } else {
        const bool v = vulkan_manifest_present();
        line(v, v ? "Vulkan ICD manifest present (reims-ctl not found: its GPU list was skipped)" : "no Vulkan ICD manifest (install the GPU's Vulkan driver)");
    }
    // What setup would need: macOS's download plus the VM disk (the default macOS, no installer reused).
    const auto* profile = wsm::runtime::macos_profile("tahoe");
    const uint64_t need = profile ? wsm::runtime::setup_disk_needed(*profile, false) : 0;
    constexpr uint64_t kGiB = 1ull << 30;
    line(r.storage_free_bytes >= need, std::to_string(r.storage_free_bytes / kGiB) + " GiB free for " + r.wsm_root + (r.storage_free_bytes >= need ? "" : " (setup needs " + std::to_string((need + kGiB - 1) / kGiB) + ")"));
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
