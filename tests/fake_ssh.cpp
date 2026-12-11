// Stand-in for ssh.exe in wsmac_session_tests. Never connects anywhere.
//   WSMAC_FAKE_SSH_LOG        file to append to: "pid:<pid>", "arg:<argv[i]>" lines (UTF-8), then, unless -n is
//                             given, "--stdin--" and every stdin byte, then "--end--"
//   WSMAC_FAKE_SSH_STDOUT     text written to stdout
//   WSMAC_FAKE_SSH_SLEEP_MS   sleep before exiting; skipped with -n (the stop and probe calls)
//   WSMAC_FAKE_SSH_RC         exit code (default 0)
//   WSMAC_FAKE_SSH_PROBE_RC   exit code with -n (stop and probe calls) instead of WSMAC_FAKE_SSH_RC
#include <windows.h>
#include <io.h>
#include <fcntl.h>

#include <cstdio>
#include <cstdlib>
#include <string>

static std::string utf8(const wchar_t* w) {
    const int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    std::string s(n > 0 ? n - 1 : 0, '\0');
    if (n > 1) WideCharToMultiByte(CP_UTF8, 0, w, -1, s.data(), n, nullptr, nullptr);
    return s;
}

int wmain(int argc, wchar_t** argv) {
    bool no_stdin = false;
    std::string log = "pid:" + std::to_string(GetCurrentProcessId()) + "\n";
    for (int i = 0; i < argc; ++i) {
        if (std::wstring(argv[i]) == L"-n") no_stdin = true;
        log += "arg:" + utf8(argv[i]) + "\n";
    }
    if (!no_stdin) {
        log += "--stdin--\n";
        _setmode(_fileno(stdin), _O_BINARY);
        char buf[4096];
        size_t n;
        while ((n = std::fread(buf, 1, sizeof(buf), stdin)) > 0) log.append(buf, n);
    }
    log += "--end--\n";
    // WSMAC_FAKE_SSH_PROBE_HANDLE: a handle value of the parent's, of the event named WSMAC_FAKE_SSH_PROBE_NAME;
    // logs whether it was inherited. The value alone is not enough: this process may own another
    // handle with the same value, so it must also be the same object. It is checked as valid before
    // OpenEventW, which could otherwise return that very value.
    if (const char* probe = std::getenv("WSMAC_FAKE_SSH_PROBE_HANDLE")) {
        const auto h = reinterpret_cast<HANDLE>(static_cast<uintptr_t>(std::strtoull(probe, nullptr, 10)));
        DWORD flags = 0;
        const bool valid = GetHandleInformation(h, &flags) != FALSE;
        const wchar_t* name = _wgetenv(L"WSMAC_FAKE_SSH_PROBE_NAME");
        HANDLE mine = valid && name ? OpenEventW(SYNCHRONIZE, FALSE, name) : nullptr;
        // CompareObjectHandles (Windows 10 1607+) is only in umbrella import libraries, so look it up.
        using Compare = BOOL(WINAPI*)(HANDLE, HANDLE);
        const auto same = reinterpret_cast<Compare>(GetProcAddress(GetModuleHandleW(L"kernelbase.dll"), "CompareObjectHandles"));
        log += same && mine && same(h, mine) ? "probe:open\n" : "probe:closed\n";
        if (mine) CloseHandle(mine);
    }
    if (const wchar_t* path = _wgetenv(L"WSMAC_FAKE_SSH_LOG")) {
        if (FILE* f = _wfopen(path, L"ab")) {
            std::fwrite(log.data(), 1, log.size(), f);
            std::fclose(f);
        }
    }
    if (const char* out = std::getenv("WSMAC_FAKE_SSH_STDOUT")) { std::fputs(out, stdout); std::fflush(stdout); }
    if (const char* ms = std::getenv("WSMAC_FAKE_SSH_SLEEP_MS"); ms && !no_stdin) Sleep(static_cast<DWORD>(std::strtoul(ms, nullptr, 10)));
    const char* probe_rc = std::getenv("WSMAC_FAKE_SSH_PROBE_RC");
    const char* rc = no_stdin && probe_rc && *probe_rc ? probe_rc : std::getenv("WSMAC_FAKE_SSH_RC");
    return rc ? std::atoi(rc) : 0;
}
