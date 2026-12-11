#include "wsm/host_probe.hpp"
#include "wsm/protocol.hpp"
#include "wsm/vm_manager.hpp"

#include <sys/stat.h>
#include <unistd.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <tuple>

#define WSM_CHECK(cond) do { \
    if (!(cond)) { \
        std::cerr << "CHECK FAILED at line " << __LINE__ << ": " #cond "\n"; \
        return 1; \
    } \
} while (0)

int main() {
    namespace fs = std::filesystem;
    const char* td = std::getenv("TMPDIR");
    const fs::path tmp = fs::path(td ? td : ".") / ("wsm_core_tests-" + std::to_string(getpid()));
    fs::remove_all(tmp);
    fs::create_directories(tmp);

    wsm::proto::FrameHeader hdr{};
    hdr.channel = static_cast<uint16_t>(wsm::proto::Channel::Window);
    hdr.type = static_cast<uint16_t>(wsm::proto::MsgType::WindowFrame);
    hdr.payload_size = 1024;
    WSM_CHECK(wsm::proto::validate_header(hdr));
    hdr.payload_size = wsm::proto::WSM_MAX_PAYLOAD_SIZE + 1;
    WSM_CHECK(!wsm::proto::validate_header(hdr));

    // KVM probe against fake device paths.
    auto none = wsm::core::probe_kvm((tmp / "nokvm").c_str());
    WSM_CHECK(!none.device_present && none.failed_step == "device");
    WSM_CHECK(!wsm::core::kvm_unavailable_message(none).empty());
    std::ofstream(tmp / "fakekvm") << "x";
    auto notkvm = wsm::core::probe_kvm((tmp / "fakekvm").c_str());  // opens, ioctl fails
    WSM_CHECK(notkvm.device_present && !notkvm.device_usable && notkvm.failed_step == "api");
    fs::create_directories(tmp / "dirkvm");   // open gives EISDIR: not a kvm-group problem
    WSM_CHECK(wsm::core::probe_kvm((tmp / "dirkvm").c_str()).failed_step == "device");
    if (geteuid() != 0) {  // root ignores mode 0
        chmod((tmp / "fakekvm").c_str(), 0);
        auto denied = wsm::core::probe_kvm((tmp / "fakekvm").c_str());
        WSM_CHECK(denied.failed_step == "access");
        const auto msg = wsm::core::kvm_unavailable_message(denied);
        WSM_CHECK(msg.find("usermod -aG kvm") != std::string::npos);
        WSM_CHECK(msg.find("log out and back in") != std::string::npos);
    }

    WSM_CHECK(wsm::core::host_total_ram_bytes() > 0);
    WSM_CHECK(wsm::core::host_avail_ram_bytes() > 0);

    std::ofstream(tmp / "cpuinfo") << "processor\t: 0\nvendor_id\t: GenuineIntel\n"
        "model name\t: Intel(R) Xeon(R) CPU E3-1505M v6 @ 3.00GHz\nprocessor\t: 1\nmodel name\t: other\n";
    WSM_CHECK(wsm::core::host_cpu_name(tmp / "cpuinfo") == "Intel(R) Xeon(R) CPU E3-1505M v6 @ 3.00GHz");

    // Fake DRM tree: card0 is not the boot GPU, card1 is.
    for (auto [card, boot, ven, dev] : {std::tuple{"card0", "0", "0x8086", "0x591b"}, {"card1", "1", "0x10de", "0x1430"}}) {
        fs::create_directories(tmp / "drm" / card / "device");
        std::ofstream(tmp / "drm" / card / "device/boot_vga") << boot << "\n";
        std::ofstream(tmp / "drm" / card / "device/vendor") << ven << "\n";
        std::ofstream(tmp / "drm" / card / "device/device") << dev << "\n";
    }
    auto gpu = wsm::core::probe_primary_gpu(tmp / "drm");
    WSM_CHECK(gpu.vendor_id == 0x10de && gpu.device_id == 0x1430 && gpu.name == "10de:1430");
    WSM_CHECK(wsm::core::probe_primary_gpu(tmp / "nodrm").name.empty());

    // Whole report: os-release, free space, kvm.
    auto rep = wsm::core::probe_host_system(tmp.string());
    WSM_CHECK(!rep.os_version.empty() && rep.logical_cpus > 0 && rep.total_ram_bytes > 0 && rep.storage_free_bytes > 0);
    WSM_CHECK(wsm::core::host_report_to_json(rep).find("\"kvm\"") != std::string::npos);
    // A data root not made yet reports its nearest existing parent's free space, not 0.
    WSM_CHECK(wsm::core::probe_host_system((tmp / "no" / "such" / "root").string()).storage_free_bytes > 0);
    WSM_CHECK(wsm::core::probe_host_system("no-such-dir/root").storage_free_bytes > 0);   // relative: from the cwd

    // QEMU command builder uses KVM.
    wsm::core::VmConfig cfg;
    const auto cmd = wsm::core::VmManager{}.build_qemu_command(cfg);
    WSM_CHECK(cmd.find("-accel kvm") != std::string::npos && cmd.find("whpx") == std::string::npos);

    fs::remove_all(tmp);
    std::cout << "wsm_core_tests passed\n";
    return 0;
}
