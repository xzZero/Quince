// P3 R3 (TD-52): a GPU that QEMU refuses falls back to the next one reims-ctl lists.
#include "wsm/gpu_choice.hpp"

#include <unistd.h>

#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#define CHECK(cond) do { \
    if (!(cond)) { \
        std::cerr << "CHECK FAILED at line " << __LINE__ << ": " #cond "\n"; \
        return 1; \
    } \
} while (0)

namespace fs = std::filesystem;
using namespace wsm::runtime;

static std::string read_file(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    std::ostringstream s; s << f.rdbuf(); return s.str();
}

int main() {
    const std::string listing = read_file(fs::path(WSM_TEST_FIXTURE_DIR) / "reims-gpus.txt");
    const auto gpus = parse_reims_gpus(listing);
    CHECK(gpus.size() == 2);
    CHECK(gpus[0].index == 1 && gpus[0].name == "NVIDIA GeForce GTX 1050 Ti" && gpus[0].ids == "10de:1c82");
    CHECK(gpus[1].index == 2 && gpus[1].name == "Intel(R) UHD Graphics 630" && gpus[1].ids == "8086:3e92");
    CHECK(parse_reims_gpus("No Vulkan GPU found (is the Vulkan loader, vulkan-1.dll, installed with your GPU's driver?)\n").empty());
    // reims-ctl numbers GPUs from 1 (docs/reims-ctl-contract.md).
    CHECK(next_gpu(gpus, std::nullopt) == 1);
    CHECK(next_gpu(gpus, 1) == 2);
    CHECK(!next_gpu(gpus, 2));
    CHECK(!next_gpu({}, std::nullopt));
    CHECK(selected_gpu(gpus, "8086:3e92") == 2 && !selected_gpu(gpus, "") && !selected_gpu(gpus, "1234:5678"));
    // The refusal as QEMU and metal2vulkan log it (L-01, P3-nvidia-diagnosis.md); a clean log from
    // the P3-nvidia build test is not one.
    CHECK(gpu_refused("rvg_graphics_device_create: the host refused memory, a pipe, a thread or a GPU device\n"));
    CHECK(gpu_refused("InvalidDescriptor(DeviceDescription { detail: _ })"));
    CHECK(!gpu_refused("the rt platform's device: NVIDIA GeForce GTX 1050 Ti (10de:1c82), driver NVIDIA 560.94\n"));
    CHECK(!gpu_refused("Unable to find a Vulkan driver"));
    // P7 (Xid 13 on a Quadro M2200): reims's own lines from the 2026-12-12 baseline qemu.log. The loss
    // line sets it; the in-flight lines and the exit counters alone do not; a later start clears it.
    const std::string start = "reims-ctl 0.1.0 started p7-tahoe at 2026-12-12 19:28:20 +0100\n";
    const std::string lost = "reims-vgpu: the rt platform's device on Quadro M2200 (10de:1436) was lost at vkQueueSubmit2 "
        "(ERROR_DEVICE_LOST), with 44 command buffers committed and not complete: every command buffer fails from here on, "
        "and nothing makes the device again (rt-device-lost)\n";
    const std::string in_flight = "reims-vgpu: the guest's command buffer 0x420000001377 was lost in flight on the rt platform's "
        "device on Quadro M2200 (10de:1436), its encoders' first compute pipeline state 0x420000001293 and first render "
        "pipeline state none (rt-device-lost-in-flight)\n";
    CHECK(!gpu_lost_after(start + in_flight, false));
    CHECK(gpu_lost_after(start + lost + in_flight, false));
    CHECK(gpu_lost_after(in_flight, true));                 // a later chunk keeps it
    CHECK(!gpu_lost_after(lost + start, false));            // macOS restarted after the loss
    CHECK(gpu_lost_after(start + lost.substr(0, lost.size() - 1), false));   // no final newline yet

    const auto root = fs::temp_directory_path() / ("wsmac-gpu-" + std::to_string(getpid()));
    fs::create_directories(root);
    const VmPaths vm = *vm_paths(root, "sonoma");
    std::vector<std::string> calls, logs;
    std::string pinned;   // "" = automatic; QEMU refuses every GPU except `works`
    std::string works = "2";
    auto reims = [&](const std::string& args, std::string* out) {
        calls.push_back(args);
        if (args == "gpus") { if (out) *out = listing; return 0; }
        if (args.rfind("set sonoma --gpu ", 0) == 0) { pinned = args.substr(17); return 0; }
        if (args == "start sonoma") {
            if (pinned == works) return 0;
            if (out) *out = "QEMU exited:\nrvg_graphics_device_create: the host refused memory, a pipe, a thread or a GPU device\n";
            return 1;
        }
        return 2;
    };
    auto log = [&](const std::string& line) { logs.push_back(line); };
    {   // automatic choice refused, then GPU 1 refused, then GPU 2 starts and stays pinned
        std::string out, err;
        CHECK(start_with_gpu_fallback(vm, reims, log, out, err) && err.empty());
        const std::vector<std::string> want{"start sonoma", "gpus", "set sonoma --gpu 1", "start sonoma", "set sonoma --gpu 2", "start sonoma"};
        CHECK(calls == want && pinned == "2");
        CHECK(logs.size() == 2 && logs[1] == "GPU NVIDIA GeForce GTX 1050 Ti refused; using Intel(R) UHD Graphics 630");
    }
    {   // the pinned GPU (vm.toml [gpu] select) is refused: straight to the next one
        calls.clear(); logs.clear(); pinned = "1";
        fs::create_directories(vm.vm_dir());
        std::ofstream(vm.vm_toml()) << "name = \"sonoma\"\n[gpu]\nselect = \"10de:1c82\"\nname = \"NVIDIA GeForce GTX 1050 Ti\"\n";
        std::string out, err;
        CHECK(start_with_gpu_fallback(vm, reims, log, out, err));
        CHECK(calls == std::vector<std::string>({"start sonoma", "gpus", "set sonoma --gpu 2", "start sonoma"}));
        fs::remove(vm.vm_toml());
    }
    {   // every GPU refused
        calls.clear(); logs.clear(); pinned.clear(); works = "none";
        std::string out, err;
        CHECK(!start_with_gpu_fallback(vm, reims, log, out, err));
        CHECK(err == "No GPU on this PC worked for macOS graphics: NVIDIA GeForce GTX 1050 Ti, Intel(R) UHD Graphics 630. Save a diagnostic report.");
    }
    {   // the refusal only in the QEMU log reims-ctl writes, <vm>/logs/qemu.log (L-220)
        calls.clear(); pinned.clear(); works = "1";
        fs::create_directories(vm.vm_dir() / "logs");
        std::ofstream(vm.vm_dir() / "logs" / "qemu.log") << "an earlier start\n";
        auto log_only = [&](const std::string& args, std::string* out) {
            calls.push_back(args);
            if (args == "gpus") { if (out) *out = listing; return 0; }
            if (args.rfind("set sonoma --gpu ", 0) == 0) { pinned = args.substr(17); return 0; }
            if (pinned == works) return 0;
            std::ofstream(vm.vm_dir() / "logs" / "qemu.log", std::ios::app) << "rvg_graphics_device_create: the host refused memory\n";
            if (out) *out = "QEMU exited\n";
            return 1;
        };
        std::string out, err;
        CHECK(start_with_gpu_fallback(vm, log_only, log, out, err) && pinned == "1");
    }
    {   // Linux PRIME laptop (fixture synthesized until NVIDIA N1 captures the real one): discrete NVIDIA
        // first, Intel second, llvmpipe never a candidate.
        const std::string lin = read_file(fs::path(WSM_TEST_FIXTURE_DIR) / "reims-gpus-linux.txt");
        const auto lg = parse_reims_gpus(lin);
        CHECK(lg.size() == 2);
        CHECK(lg[0].index == 1 && lg[0].ids == "10de:1436" && lg[0].name.find("M2200") != std::string::npos);
        CHECK(lg[1].index == 2 && lg[1].ids == "8086:591b");
        CHECK(next_gpu(lg, std::nullopt) == 1);
        CHECK(next_gpu(lg, 1) == 2);
        CHECK(!next_gpu(lg, 2));
        CHECK(selected_gpu(lg, "10de:1436") == 1);
        // Quince L-116: provision.log names the GPU reims-vgpu uses, not the boot VGA (the HD 630 here).
        CHECK(wsm::runtime::reims_gpu_line(lin, "") == "GPU for reims-vgpu: Quadro M2200 [10de:1436] (reims-ctl GPU 1, automatic choice)");
        CHECK(wsm::runtime::reims_gpu_line(lin, "8086:591b") == "GPU for reims-vgpu: Intel(R) HD Graphics 630 (KBL GT2) [8086:591b] (reims-ctl GPU 2, set for this VM)");
        CHECK(wsm::runtime::reims_gpu_line("", "") == "GPU for reims-vgpu: none listed by reims-ctl gpus");
        // NVIDIA module missing (kernel drift, L-003): reims-ctl lists only the HD 630.
        const auto intel_only = parse_reims_gpus(
            " 1. Intel(R) HD Graphics 630 (KBL GT2)  [8086:591b]  /usr/share/vulkan/icd.d/intel_icd.json\n");
        CHECK(next_gpu(intel_only, std::nullopt) == 1);
        CHECK(!selected_gpu(intel_only, "10de:1436"));
        std::vector<std::string> lcalls, llogs;
        std::string lpin;
        auto lreims = [&](const std::string& args, std::string* out) {
            lcalls.push_back(args);
            if (args == "gpus") { if (out) *out = lin; return 0; }
            if (args.rfind("set sonoma --gpu ", 0) == 0) { lpin = args.substr(17); return 0; }
            if (args == "start sonoma") {
                if (lpin == "2") return 0;
                if (out) *out = "qemu-system-x86_64: -device reims-graphics-pci: rvg_graphics_device_create: the host refused ...\n";
                return 1;
            }
            return 2;
        };
        auto llog = [&](const std::string& l) { llogs.push_back(l); };
        std::string out, err;
        CHECK(start_with_gpu_fallback(vm, lreims, llog, out, err) && err.empty());
        bool saw2 = false, saw3 = false;
        for (const auto& c : lcalls) { saw2 |= c.find("--gpu 2") != std::string::npos; saw3 |= c.find("--gpu 3") != std::string::npos; }
        CHECK(saw2 && !saw3);
        bool refused_line = false;
        for (const auto& l : llogs) refused_line |= l.find("refused; using Intel(R) HD Graphics 630") != std::string::npos;
        CHECK(refused_line);
        auto never = [&](const std::string& args, std::string* o) {
            if (args == "gpus") { if (o) *o = lin; return 0; }
            if (args.rfind("set ", 0) == 0) return 0;
            if (o) *o = "rvg_graphics_device_create: the host refused ...\n";
            return 1;
        };
        out.clear(); err.clear();
        CHECK(!start_with_gpu_fallback(vm, never, llog, out, err));
        CHECK(err.rfind("No GPU on this PC worked for macOS graphics: ", 0) == 0);
        CHECK(err.find("M2200") != std::string::npos && err.find("HD Graphics 630") != std::string::npos);
    }
    {   // another failure: no GPU change, the caller's own message (err stays empty)
        calls.clear();
        auto other = [&](const std::string& args, std::string* out) {
            calls.push_back(args);
            if (out) *out = "QEMU exited:\nFailed to create a virtual processor\n";
            return 1;
        };
        std::string out, err;
        CHECK(!start_with_gpu_fallback(vm, other, log, out, err) && err.empty());
        CHECK(calls == std::vector<std::string>{"start sonoma"} && out.find("virtual processor") != std::string::npos);
    }
    // L-320: reims-ctl's own reason (its last "reims-ctl: " line) for the start job's message.
    CHECK(reims_failure_reason("note\r\nreims-ctl: old\nreims-ctl: the firmware /vm/OVMF_CODE.fd is missing\r\n\nqemu log") ==
          "the firmware /vm/OVMF_CODE.fd is missing");
    CHECK(reims_failure_reason("QEMU exited:\nFailed to create a virtual processor\n").empty() && reims_failure_reason("reims-ctl: ").empty());
    CHECK(reims_failure_reason("reims-ctl: " + std::string(600, 'x')).size() == 300);   // bounded
    fs::remove_all(root);
    std::cout << "wsmac_gpu_choice_tests passed\n";
    return 0;
}
