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

    // L-326: a Manager started while WSMac quits waits (bounded) instead of exiting silently.
    using wsm::core::ManagerStart;
    using wsm::core::manager_start_action;
    CHECK(manager_start_action(true, false, 0, 90000) == ManagerStart::Run);
    CHECK(manager_start_action(false, false, 0, 90000) == ManagerStart::Activate);
    CHECK(manager_start_action(false, true, 0, 90000) == ManagerStart::Wait);
    CHECK(manager_start_action(false, true, 89999, 90000) == ManagerStart::Wait);
    CHECK(manager_start_action(false, true, 90000, 90000) == ManagerStart::GiveUp);
    // The old Manager is gone but wsmacd still shuts down: wait, or the new Manager would
    // talk to a wsmacd that is about to exit.
    CHECK(manager_start_action(true, true, 1000, 90000) == ManagerStart::Wait);
    // The quit ended while waiting, and another Manager won the race: bring that one forward.
    CHECK(manager_start_action(false, false, 5000, 90000) == ManagerStart::Activate);

    // A waiting Manager holds its per-process marker; wsmacd's quit skips a Manager that has one.
    CHECK(wsm::core::manager_waiting_name(1234) == L"Local\\WSMac.ManagerWaiting.1234");
    const std::wstring marker = wsm::core::manager_waiting_name(GetCurrentProcessId());
    CHECK(!wsm::core::event_exists(marker));
    HANDLE held = CreateEventW(nullptr, TRUE, FALSE, marker.c_str());
    CHECK(held != nullptr);
    CHECK(wsm::core::event_exists(marker));
    CHECK(wsm::core::event_exists(marker));   // asking does not keep it alive
    CloseHandle(held);
    CHECK(!wsm::core::event_exists(marker));
    std::cout << "lifecycle ok\n";
    return 0;
}
