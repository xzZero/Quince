// P5 W1: the setup sleep ledger.
#include "wsm/sleep_ledger.hpp"

#include <iostream>
#include <thread>

#define CHECK(cond) do { \
    if (!(cond)) { \
        std::cerr << "CHECK FAILED at line " << __LINE__ << ": " #cond "\n"; \
        return 1; \
    } \
} while (0)

using wsm::runtime::SleepLedger;
using Entry = std::pair<uint32_t, uint64_t>;

int main() {
    SleepLedger l;
    l.add(430, 1000); l.add(673, 15000); l.add(430, 1000); l.add(531, 800);
    auto t = l.top(2);
    CHECK((t.size() == 2 && t[0] == Entry{673, 15000} && t[1] == Entry{430, 2000}));
    CHECK(wsm::runtime::sleep_ledger_line(t) == "[sleeps] provisioner.cpp:673 15s, provisioner.cpp:430 2.0s");
    l.add(100, 2000);   // ties: line ascending
    t = l.top(5);
    CHECK((t.size() == 4 && t[1] == Entry{100, 2000} && t[2] == Entry{430, 2000} && t[3] == Entry{531, 800}));
    l.clear();
    CHECK(l.top(5).empty() && wsm::runtime::sleep_ledger_line(l.top(5)).empty());
    // Thread-safe: two threads adding at once lose nothing.
    std::thread a([&] { for (int i = 0; i < 10000; ++i) l.add(1, 1); });
    std::thread b([&] { for (int i = 0; i < 10000; ++i) l.add(1, 1); });
    a.join(); b.join();
    CHECK(l.top(1)[0].second == 20000);
    std::cout << "wsmac_sleep_ledger_tests passed\n";
    return 0;
}
