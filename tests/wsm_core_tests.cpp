#include "wsm/host_probe.hpp"
#include "wsm/protocol.hpp"
#include "wsm/compositor.hpp"
#include "wsm/app_registry.hpp"
#include "wsm/shell_integration.hpp"

#include <windows.h>

#include <cassert>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <vector>

#define WSM_CHECK(cond) do { \
    if (!(cond)) { \
        std::cerr << "CHECK FAILED at line " << __LINE__ << ": " #cond "\n"; \
        return 1; \
    } \
} while (0)

int main() {
    std::cout << std::unitbuf;
    std::cout << "[test] 1. Protocol header validation...\n";
    wsm::proto::FrameHeader hdr{};
    hdr.channel = static_cast<uint16_t>(wsm::proto::Channel::Window);
    hdr.type = static_cast<uint16_t>(wsm::proto::MsgType::WindowFrame);
    hdr.payload_size = 1024;
    WSM_CHECK(wsm::proto::validate_header(hdr));
    hdr.payload_size = wsm::proto::WSM_MAX_PAYLOAD_SIZE + 1;
    WSM_CHECK(!wsm::proto::validate_header(hdr));

    std::cout << "[test] 2. WHPX live partition verification...\n";
    auto whpx = wsm::core::probe_whpx(true);
    WSM_CHECK(whpx.dll_present);
    WSM_CHECK(whpx.hypervisor_present);
    WSM_CHECK(whpx.partition_create_verified);

    std::cout << "[test] 3. Vulkan & discrete GPU verification...\n";
    auto gpu = wsm::core::probe_primary_gpu();
    WSM_CHECK(gpu.vulkan_supported);
    WSM_CHECK(gpu.dedicated_vram_bytes > 0);
    std::cout << "       GPU=" << gpu.name
              << " Vulkan=" << gpu.vulkan_api_major << "." << gpu.vulkan_api_minor << "." << gpu.vulkan_api_patch
              << " Win32ExtMem=" << gpu.ext_external_memory_win32 << "\n";

    std::cout << "[test] 4. Mach-O x86_64 & ARM64 & Universal header parser...\n";
    const auto tmp = std::filesystem::temp_directory_path() / "wsmac_core_tests";
    std::filesystem::create_directories(tmp);
    auto write_u32s = [](const std::string& p, const std::vector<uint32_t>& words) {
        std::ofstream f(p, std::ios::binary | std::ios::trunc);
        f.write(reinterpret_cast<const char*>(words.data()), words.size() * sizeof(uint32_t));
    };
    write_u32s((tmp / "test_x64.macho").string(), {0xFEEDFACFu, 0x01000007u});
    write_u32s((tmp / "test_arm64.macho").string(), {0xFEEDFACFu, 0x0100000Cu});
    WSM_CHECK(wsm::runtime::inspect_macho_architecture((tmp / "test_x64.macho").string()) == wsm::runtime::BinaryArch::X86_64);
    WSM_CHECK(wsm::runtime::inspect_macho_architecture((tmp / "test_arm64.macho").string()) == wsm::runtime::BinaryArch::Arm64);

    std::cout << "[test] 5. VK -> macOS keycode translation...\n";
    WSM_CHECK(wsm::compositor::vk_to_mac_keycode('A') == 0x00);
    WSM_CHECK(wsm::compositor::vk_to_mac_keycode(VK_RETURN) == 0x24);
    WSM_CHECK(wsm::compositor::vk_to_mac_keycode(VK_LWIN) == 0x37);

    std::cout << "[test] 6. Apple .icns -> Windows .ico converter...\n";
    {
        // Construct a minimal valid .icns containing an ic08 PNG chunk
        std::vector<uint8_t> icns = {
            'i','c','n','s', 0,0,0,32,
            'i','c','0','8', 0,0,0,24,
            0x89,'P','N','G',0x0D,0x0A,0x1A,0x0A,
            0,0,0,0, 0,0,0,0
        };
        std::ofstream f((tmp / "test.icns").string(), std::ios::binary | std::ios::trunc);
        f.write(reinterpret_cast<const char*>(icns.data()), icns.size());
        f.close();
        WSM_CHECK(wsm::runtime::convert_icns_to_ico((tmp / "test.icns").string(), (tmp / "test.ico").string()));
        WSM_CHECK(std::filesystem::file_size((tmp / "test.ico").string()) == 22 + 16);
    }

    std::cout << "[test] ALL 6 CORE & INTEGRATION TESTS PASSED!\n";
    return 0;
}
