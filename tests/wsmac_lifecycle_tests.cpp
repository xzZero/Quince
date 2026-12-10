// SingleInstance (TD-11): a second wsmacd or WsmacManager must see the first and step back.
#include "wsm/single_instance.hpp"

#include <windows.h>

#include <iostream>
#include <memory>
#include <string>

#define CHECK(cond) do { \
    if (!(cond)) { \
        std::cerr << "CHECK FAILED at line " << __LINE__ << ": " #cond "\n"; \
        return 1; \
    } \
} while (0)

int main() {
    using wsm::core::SingleInstance;
    // A per-process name, so the test never meets a real WSMac (or WSM) instance.
    const std::wstring name = L"Local\\WSMac.test." + std::to_wstring(GetCurrentProcessId());
    auto first = std::make_unique<SingleInstance>(name.c_str());
    CHECK(first->acquired());
    {
        SingleInstance second(name.c_str());
        CHECK(!second.acquired());
    }
    first.reset();
    SingleInstance third(name.c_str());
    CHECK(third.acquired());
    std::cout << "lifecycle ok\n";
    return 0;
}
