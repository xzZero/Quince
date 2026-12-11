// Stand-in for reims-ctl.exe in wsmac_reims_runner_tests:
//   sleep <ms>     prints "started", then sleeps
//   echo <text>    prints the text, exits 0
//   exit <code>    exits with the code
//   start <vm>     waits while start-gate exists beside it (see below)
//   progress       prints "10%" and "50%", exits 0
//   --version      prints a version line that differs from kReimsCtlVersion (P3 B2)
#include <windows.h>

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

int main(int argc, char** argv) {
    if (argc < 2) return 2;
    if (std::strcmp(argv[1], "sleep") == 0 && argc > 2) {
        std::printf("started\n");
        std::fflush(stdout);
        Sleep(static_cast<DWORD>(std::strtoul(argv[2], nullptr, 10)));
        return 0;
    }
    if (std::strcmp(argv[1], "echo") == 0) {
        for (int i = 2; i < argc; ++i) std::printf(i > 2 ? " %s" : "%s", argv[i]);
        std::printf("\n");
        return 0;
    }
    if (std::strcmp(argv[1], "exit") == 0 && argc > 2) return std::atoi(argv[2]);
    // start <vm> while a file start-gate is beside this exe: writes start-entered there and waits
    // (at most 20 s) until the gate is removed, a slow QEMU start (security review DL2).
    if (std::strcmp(argv[1], "start") == 0 && argc > 2 && !std::isdigit(static_cast<unsigned char>(argv[2][0]))) {
        char self[MAX_PATH]{};
        GetModuleFileNameA(nullptr, self, MAX_PATH);
        std::string dir(self);
        dir.resize(dir.find_last_of('\\') + 1);
        if (GetFileAttributesA((dir + "start-gate").c_str()) != INVALID_FILE_ATTRIBUTES) {
            if (FILE* f = std::fopen((dir + "start-entered").c_str(), "wb")) std::fclose(f);
            for (int i = 0; i < 800 && GetFileAttributesA((dir + "start-gate").c_str()) != INVALID_FILE_ATTRIBUTES; ++i) Sleep(25);
        }
    }
    // zerofill <mb>: like reims-util's .part (L-120): a non-sparse file of <mb> MB, then one
    // write-through write at its end, which NTFS zero-fills in the kernel first. A terminate
    // does not end the process before that write is done (seconds per GB on a slow disk).
    if (std::strcmp(argv[1], "zerofill") == 0 && argc > 2) {
        char self[MAX_PATH]{};
        GetModuleFileNameA(nullptr, self, MAX_PATH);
        char path[MAX_PATH + 64];
        std::snprintf(path, sizeof(path), "%s.zerofill-%lu.part", self, GetCurrentProcessId());
        HANDLE f = CreateFileA(path, GENERIC_READ | GENERIC_WRITE | DELETE, 0, nullptr, CREATE_ALWAYS,
                               FILE_FLAG_WRITE_THROUGH | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
        if (f == INVALID_HANDLE_VALUE) return 4;
        LARGE_INTEGER end{};
        end.QuadPart = static_cast<LONGLONG>(std::strtoull(argv[2], nullptr, 10)) << 20;
        static char block[4096] = {1};
        LARGE_INTEGER last{};
        last.QuadPart = end.QuadPart - sizeof(block);
        DWORD n = 0;
        if (!SetFilePointerEx(f, end, nullptr, FILE_BEGIN) || !SetEndOfFile(f) ||
            !SetFilePointerEx(f, last, nullptr, FILE_BEGIN) || !WriteFile(f, block, sizeof(block), &n, nullptr)) return 5;
        CloseHandle(f);
        return 0;
    }
    // download <mb>: a zerofill grandchild (reims-util), prints "pid <n>", then "downloading"
    // once it is in its write, then sleeps.
    if (std::strcmp(argv[1], "download") == 0 && argc > 2) {
        char self[MAX_PATH]{};
        GetModuleFileNameA(nullptr, self, MAX_PATH);
        char line[MAX_PATH + 64];
        std::snprintf(line, sizeof(line), "\"%s\" zerofill %s", self, argv[2]);
        STARTUPINFOA si{}; si.cb = sizeof(si);
        PROCESS_INFORMATION pi{};
        if (!CreateProcessA(nullptr, line, nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) return 3;
        std::printf("pid %lu\n", pi.dwProcessId);
        std::fflush(stdout);
        CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
        Sleep(500);
        std::printf("downloading\n");
        std::fflush(stdout);
        Sleep(60000);
        return 0;
    }
    // spawn <ms>: a grandchild that sleeps (like QEMU), prints "pid <n>", then sleeps itself.
    // start <ms>: the same grandchild, then exits at once (reims-ctl start leaves QEMU running).
    if ((std::strcmp(argv[1], "spawn") == 0 || std::strcmp(argv[1], "start") == 0) && argc > 2) {
        char self[MAX_PATH]{};
        GetModuleFileNameA(nullptr, self, MAX_PATH);
        char line[MAX_PATH + 64];
        std::snprintf(line, sizeof(line), "\"%s\" sleep %s", self, argv[2]);
        STARTUPINFOA si{}; si.cb = sizeof(si);
        PROCESS_INFORMATION pi{};
        if (!CreateProcessA(nullptr, line, nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) return 3;
        std::printf("pid %lu\n", pi.dwProcessId);
        std::fflush(stdout);
        CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
        if (argv[1][1] == 'p') Sleep(static_cast<DWORD>(std::strtoul(argv[2], nullptr, 10)));
        return 0;
    }
    // handle <value>: resets the event with that handle value. Only an inherited handle reaches
    // the caller's event (a handle of our own with the same value is not it), so the caller
    // sees the reset only when the handle was inherited.
    if (std::strcmp(argv[1], "handle") == 0 && argc > 2) {
        const auto h = reinterpret_cast<HANDLE>(static_cast<uintptr_t>(std::strtoull(argv[2], nullptr, 10)));
        ResetEvent(h);
        return 0;
    }
    if (std::strcmp(argv[1], "--version") == 0) {
        std::printf("reims-ctl 0.0.1\n");
        return 0;
    }
    // list --json: reims-ctl's shape (docs/reims-ctl-contract.md), two stopped VMs (P3 L1).
    if (std::strcmp(argv[1], "list") == 0 && argc > 2 && std::strcmp(argv[2], "--json") == 0) {
        std::printf("[\n  {\n    \"dir\": \"X:\\\\vms\\\\sonoma\",\n    \"name\": \"sonoma\",\n    \"pid\": null,\n    \"state\": \"stopped\"\n  },\n"
                    "  {\n    \"dir\": \"X:\\\\vms\\\\wsmac-default\",\n    \"name\": \"wsmac-default\",\n    \"pid\": null,\n    \"state\": \"stopped\"\n  }\n]\n");
        return 0;
    }
    // gpus: reims-ctl's layout (cli.rs gpus, numbered from 1), the owner's two GPUs (P3 R3).
    if (std::strcmp(argv[1], "gpus") == 0) {
        std::printf("By default a VM gets the only GPU, or, of several, a discrete GPU before an integrated one.\n"
                    " 1. NVIDIA GeForce GTX 1050 Ti  [10de:1c82]  C:\\nv-vk64.json\n"
                    " 2. Intel(R) UHD Graphics 630  [8086:3e92]  C:\\igvk64.json\n"
                    "Give a VM one with: reims-ctl set NAME --gpu NUMBER\n");
        return 0;
    }
    if (std::strcmp(argv[1], "progress") == 0) {
        std::printf("10%%\n");
        std::fflush(stdout);
        std::printf("50%%\n");
        return 0;
    }
    return 2;
}
