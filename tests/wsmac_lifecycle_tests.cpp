// SingleInstance (TD-11) and the stop signals (TD-14): a second quinced must see the first and step back.
#include "wsm/single_instance.hpp"

#include <pthread.h>
#include <signal.h>
#include <sys/stat.h>
#include <unistd.h>

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <memory>
#include <string>
#include <thread>

#define CHECK(cond) do { \
    if (!(cond)) { \
        std::cerr << "CHECK FAILED at line " << __LINE__ << ": " #cond "\n"; \
        return 1; \
    } \
} while (0)

int main() {
    using namespace std::chrono_literals;
    using wsm::core::SingleInstance;
    namespace fs = std::filesystem;
    const char* t = std::getenv("TMPDIR");
    CHECK(t && fs::path(t).is_absolute());
    const fs::path dir = fs::path(t) / ("lt-" + std::to_string(::getpid()));
    fs::remove_all(dir);
    const fs::path lock = dir / "quinced.lock";
    auto first = std::make_unique<SingleInstance>(lock);
    CHECK(first->acquired());
    {
        SingleInstance second(lock);
        CHECK(!second.acquired());
    }
    struct stat st{};
    CHECK(::stat(dir.c_str(), &st) == 0 && (st.st_mode & 0777) == 0700);
    first.reset();
    SingleInstance third(lock);
    CHECK(third.acquired());

    // A symlink planted at the lock path is not followed.
    const fs::path target = dir / "target";
    const fs::path link = dir / "planted.lock";
    fs::create_symlink(target, link);
    CHECK(!SingleInstance(link).acquired());
    CHECK(!fs::exists(target));

    // L-326: a Manager started while Quince quits waits (bounded) instead of exiting silently.
    using wsm::core::ManagerStart;
    using wsm::core::manager_start_action;
    CHECK(manager_start_action(true, false, 0, 90000) == ManagerStart::Run);
    CHECK(manager_start_action(false, false, 0, 90000) == ManagerStart::Activate);
    CHECK(manager_start_action(false, true, 0, 90000) == ManagerStart::Wait);
    CHECK(manager_start_action(false, true, 89999, 90000) == ManagerStart::Wait);
    CHECK(manager_start_action(false, true, 90000, 90000) == ManagerStart::GiveUp);
    // The old Manager is gone but quinced still shuts down: wait.
    CHECK(manager_start_action(true, true, 1000, 90000) == ManagerStart::Wait);
    // The quit ended while waiting, and another Manager won the race: bring that one forward.
    CHECK(manager_start_action(false, false, 5000, 90000) == ManagerStart::Activate);

    // runtime_dir: a private dir under XDG_RUNTIME_DIR, "" when that is unusable.
    const fs::path xdg = dir / "xdg";
    fs::create_directories(xdg);
    ::chmod(xdg.c_str(), 0700);
    ::setenv("XDG_RUNTIME_DIR", xdg.c_str(), 1);
    CHECK(wsm::core::runtime_dir() == xdg / "quince");
    ::setenv("XDG_RUNTIME_DIR", "relative", 1);
    CHECK(wsm::core::runtime_dir().empty());
    ::unsetenv("XDG_RUNTIME_DIR");
    CHECK(wsm::core::runtime_dir().empty());

    // stop_signal_waits
    wsm::core::block_stop_signals();
    ::kill(::getpid(), SIGTERM);
    CHECK(wsm::core::wait_for_stop_signal(1s) == SIGTERM);
    CHECK(wsm::core::wait_for_stop_signal(50ms) == 0);
    // Another signal (EINTR) is not a timeout: the wait goes on for the time left.
    struct sigaction sa{};
    sa.sa_handler = [](int) {};
    ::sigaction(SIGUSR1, &sa, nullptr);   // no SA_RESTART: sigtimedwait gets EINTR
    const pthread_t waiter = ::pthread_self();
    std::thread poke([waiter] {
        std::this_thread::sleep_for(50ms);
        ::pthread_kill(waiter, SIGUSR1);
        std::this_thread::sleep_for(100ms);
        ::kill(::getpid(), SIGTERM);
    });
    CHECK(wsm::core::wait_for_stop_signal(2s) == SIGTERM);
    poke.join();
    std::thread poke2([waiter] { std::this_thread::sleep_for(50ms); ::pthread_kill(waiter, SIGUSR1); });
    const auto t1 = std::chrono::steady_clock::now();
    CHECK(wsm::core::wait_for_stop_signal(300ms) == 0 && std::chrono::steady_clock::now() - t1 >= 290ms);
    poke2.join();

    fs::remove_all(dir);
    std::cout << "lifecycle ok\n";
    return 0;
}
