// The first-boot payload holds the runtime password in clear text: it is removed on every
// exit path, including a cancelled setup (an exception) and an early return.
#include "wsm/setup_payload.hpp"

#include <windows.h>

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

int main() {
    const fs::path base = fs::temp_directory_path() / ("wsmac-payload-" + std::to_string(GetCurrentProcessId()));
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
    fs::remove_all(base);
    std::cout << "wsmac_setup_payload_tests passed\n";
    return 0;
}
