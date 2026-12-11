// Stand-in for ssh in the session, port forwarder and child process tests. Never connects anywhere.
//   WSMAC_FAKE_SSH_LOG        file to append to: "pid:<pid>", "arg:<argv[i]>" lines, then, unless -n is
//                             given, "--stdin--" and every stdin byte, then "--end--"
//   WSMAC_FAKE_SSH_STDOUT     text written to stdout
//   WSMAC_FAKE_SSH_STDERR     text written to stderr (as real ssh writes warnings)
//   WSMAC_FAKE_SSH_SLEEP_MS   sleep before exiting; skipped with -n (the stop and probe calls)
//   WSMAC_FAKE_SSH_RC         exit code (default 0)
//   WSMAC_FAKE_SSH_PROBE_RC   exit code with -n (stop and probe calls) instead of WSMAC_FAKE_SSH_RC
//   WSMAC_FAKE_SSH_PROBE_SLEEP_MS  sleep before exiting, with -n only (a slow stop call)
//   WSMAC_FAKE_SSH_PROBE_FD   an fd number of the parent's; logs "probe:open" if it was inherited, else "probe:closed"
//   WSMAC_FAKE_SSH_SKIP_STDIN set: never read stdin (a guest that exits before reading its input)
//   WSMAC_FAKE_SSH_CAT_STDOUT stdout in place of WSMAC_FAKE_SSH_STDOUT for a "cat -- ..." command
#include <fcntl.h>
#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>

int main(int argc, char** argv) {
    bool no_stdin = false;
    std::string log = "pid:" + std::to_string(getpid()) + "\n";
    for (int i = 0; i < argc; ++i) {
        if (std::string(argv[i]) == "-n") no_stdin = true;
        log += "arg:" + std::string(argv[i]) + "\n";
    }
    if (!no_stdin && !std::getenv("WSMAC_FAKE_SSH_SKIP_STDIN")) {
        log += "--stdin--\n";
        char buf[4096];
        size_t n;
        while ((n = std::fread(buf, 1, sizeof(buf), stdin)) > 0) log.append(buf, n);
    }
    log += "--end--\n";
    if (const char* probe = std::getenv("WSMAC_FAKE_SSH_PROBE_FD")) {
        const int fd = static_cast<int>(std::strtol(probe, nullptr, 10));
        log += fcntl(fd, F_GETFD) != -1 ? "probe:open\n" : "probe:closed\n";
    }
    if (const char* path = std::getenv("WSMAC_FAKE_SSH_LOG")) {
        if (FILE* f = std::fopen(path, "ab")) {
            std::fwrite(log.data(), 1, log.size(), f);
            std::fclose(f);
        }
    }
    const char* cat = std::getenv("WSMAC_FAKE_SSH_CAT_STDOUT");
    if (cat && std::string(argv[argc - 1]).rfind("cat -- ", 0) == 0) { std::fputs(cat, stdout); std::fflush(stdout); }
    else if (const char* out = std::getenv("WSMAC_FAKE_SSH_STDOUT")) { std::fputs(out, stdout); std::fflush(stdout); }
    if (const char* err = std::getenv("WSMAC_FAKE_SSH_STDERR")) std::fputs(err, stderr);
    if (const char* ms = std::getenv("WSMAC_FAKE_SSH_SLEEP_MS"); ms && !no_stdin)
        std::this_thread::sleep_for(std::chrono::milliseconds(std::strtoul(ms, nullptr, 10)));
    if (const char* ms = std::getenv("WSMAC_FAKE_SSH_PROBE_SLEEP_MS"); ms && no_stdin)
        std::this_thread::sleep_for(std::chrono::milliseconds(std::strtoul(ms, nullptr, 10)));
    const char* probe_rc = std::getenv("WSMAC_FAKE_SSH_PROBE_RC");
    const char* rc = no_stdin && probe_rc && *probe_rc ? probe_rc : std::getenv("WSMAC_FAKE_SSH_RC");
    return rc ? std::atoi(rc) : 0;
}
