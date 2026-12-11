#include "wsm/host_probe.hpp"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

namespace fs = std::filesystem;
using namespace wsm::core;

static int g_bad = 0;
#define CHECK(c) do { if (!(c)) { std::cerr << __LINE__ << ": CHECK failed: " #c "\n"; g_bad = 1; } } while (0)

static void put(const fs::path& p, const std::string& text = "") {
    fs::create_directories(p.parent_path());
    std::ofstream(p) << text;
}

int main() {
    const char* tmp = std::getenv("TMPDIR");
    const fs::path base = fs::path(tmp ? tmp : ".") / ("quince_nvidia_check." + std::to_string(::getpid()));
    fs::remove_all(base);
    NvidiaRoots roots{base / "sys", base / "lib_modules", base / "lib"};
    const auto intel = roots.sys / "bus/pci/devices/0000:00:02.0";
    const auto nv = roots.sys / "bus/pci/devices/0000:01:00.0";
    put(intel / "vendor", "0x8086\n");
    put(intel / "class", "0x030000\n");
    put(nv / "vendor", "0x10de\n");
    put(nv / "class", "0x030000\n");
    put(nv / "power/control", "on\n");
    put(nv / "power/runtime_status", "active\n");
    put(roots.lib_modules / "7.0.0-28-generic/kernel/nvidia-580/nvidia.ko");
    put(roots.lib_modules / "7.0.0-28-generic/kernel/nvidia-595/bits/nvidia.ko.sig");

    auto no_env = [](const char*) -> const char* { return nullptr; };
    const std::string k = "7.0.0-34-generic";

    auto c = check_nvidia(roots, k, no_env);
    CHECK(c.state == "no-module" && c.pci == "0000:01:00.0");
    CHECK(c.module_kernels == std::vector<std::string>{"7.0.0-28-generic"});
    CHECK(nvidia_doctor_lines(c)[0].find("linux-modules-nvidia-580-generic-hwe-24.04") != std::string::npos);
    CHECK(nvidia_doctor_lines(c)[0].find("7.0.0-28-generic") != std::string::npos);

    put(roots.lib_modules / k / "kernel/nvidia-580/nvidia.ko");
    CHECK(check_nvidia(roots, k, no_env).state == "not-loaded");

    put(roots.sys / "module/nvidia/version", "580.196.07\n");
    put(roots.libdir / "libnvidia-glcore.so.580.173.02");
    CHECK(check_nvidia(roots, k, no_env).state == "mismatch");

    fs::remove(roots.libdir / "libnvidia-glcore.so.580.173.02");
    put(roots.libdir / "libnvidia-glcore.so.580.196.07");
    auto ok = check_nvidia(roots, k, no_env);
    CHECK(ok.state == "ok" && ok.power == "on/active");
    CHECK(nvidia_doctor_lines(ok)[0] == "NVIDIA 0000:01:00.0: driver 580.196.07 on 7.0.0-34-generic, power on/active");
    CHECK(nvidia_doctor_lines(ok).size() == 1);

    // Sweep F4: several glcore versions: the one matching the module is taken, whatever the order.
    put(roots.libdir / "libnvidia-glcore.so.580.173.02");
    put(roots.libdir / "libnvidia-glcore.so.590.1.1");
    CHECK(check_nvidia(roots, k, no_env).state == "ok" && check_nvidia(roots, k, no_env).userspace == "580.196.07");
    fs::remove(roots.libdir / "libnvidia-glcore.so.580.173.02");
    fs::remove(roots.libdir / "libnvidia-glcore.so.590.1.1");
    // A loaded module is not "no-module", even when its .ko is outside the searched folders.
    CHECK(check_nvidia(roots, "7.0.0-99-custom", no_env).state == "ok");
    // sysfs lines are trimmed.
    put(roots.sys / "module/nvidia/version", "580.196.07 \r\n");
    CHECK(check_nvidia(roots, k, no_env).module == "580.196.07");
    // No power files: no power part, not "power /".
    fs::remove(nv / "power/control");
    fs::remove(nv / "power/runtime_status");
    auto np = check_nvidia(roots, k, no_env);
    CHECK(np.power.empty() && nvidia_doctor_lines(np)[0] == "NVIDIA 0000:01:00.0: driver 580.196.07 on 7.0.0-34-generic");
    put(nv / "power/control", "on\n");
    put(nv / "power/runtime_status", "active\n");
    // An override set to "" still counts as set (the loader reads it).
    auto empty_env = [](const char* n) -> const char* { return std::string(n) == "DRI_PRIME" ? "" : nullptr; };
    CHECK(check_nvidia(roots, k, empty_env).env_overrides == std::vector<std::string>{"DRI_PRIME"});

    auto icd_env = [](const char* n) -> const char* { return std::string(n) == "VK_ICD_FILENAMES" ? "intel_icd.json" : nullptr; };
    auto o = check_nvidia(roots, k, icd_env);
    CHECK(o.env_overrides == std::vector<std::string>{"VK_ICD_FILENAMES"});
    CHECK(nvidia_doctor_lines(o).size() == 2);
    CHECK(nvidia_doctor_lines(o)[1] == "VK_ICD_FILENAMES is set; it can hide or reorder Vulkan GPUs for reims. Unset it for quinced.");
    // Doctor: only the state line can fail; an override line is advice (ok), also beside a fail.
    CHECK(!nvidia_line_fails(o, 0) && !nvidia_line_fails(o, 1));
    fs::remove(roots.sys / "module/nvidia/version");
    const auto nm = check_nvidia(roots, "7.0.0-50-generic", icd_env);
    CHECK(nm.state == "no-module" && nvidia_doctor_lines(nm).size() == 2);
    CHECK(nvidia_line_fails(nm, 0) && !nvidia_line_fails(nm, 1));
    put(roots.sys / "module/nvidia/version", "580.196.07\n");

    fs::remove_all(nv);
    CHECK(check_nvidia(roots, k, no_env).state == "none");
    CHECK(nvidia_doctor_lines(check_nvidia(roots, k, no_env)).empty());

    fs::remove_all(base);
    return g_bad;
}
