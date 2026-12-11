#include "wsm/reims_runner.hpp"

#include "wsm/child_processes.hpp"

#include <future>
#include <mutex>
#include <thread>
#include <vector>

namespace wsm::runtime {

std::chrono::milliseconds reims_timeout(std::string_view args) {
    using namespace std::chrono_literals;
    const std::string_view verb = args.substr(0, args.find(' '));
    if (verb == "create") return 6h;
    if (verb == "start") return 10min;
    if (verb == "stop") return 3min;
    return 2min;
}

ReimsRun run_reims(const std::string& exe, const std::string& root, const std::string& args,
                   std::chrono::milliseconds timeout, const CancelToken* cancel,
                   const std::function<void(const std::string&)>& on_output) {
    ReimsRun run;
    // reims-ctl keeps its VMs and downloads under XDG_DATA_HOME; QEMU must never open a visible window.
    SetEnvironmentVariableA("XDG_DATA_HOME", (root + "\\runtime").c_str());
    SetEnvironmentVariableA("XDG_CACHE_HOME", (root + "\\cache").c_str());

    // Not inheritable: only this child gets them, through its handle list.
    HANDLE rd = nullptr, wr = nullptr;
    if (!CreatePipe(&rd, &wr, nullptr, 0)) return run;
    STARTUPINFOA si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    // An empty input: with wsmd's own (a background service has none worth reading) the macOS
    // download in `reims-ctl create` waited on it forever and setup stuck at 2 %.
    HANDLE nul = CreateFileA("NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    si.hStdOutput = wr;
    si.hStdError = wr;
    si.hStdInput = nul;
    std::vector<HANDLE> inherited{wr};
    if (nul != INVALID_HANDLE_VALUE) inherited.push_back(nul);
    PROCESS_INFORMATION pi{};
    const std::string cmd = "\"" + exe + "\" " + args;
    std::vector<char> line(cmd.begin(), cmd.end());
    line.push_back(0);
    // Its own job (nested in wsmacd's), so a timeout or cancel ends every process it started.
    // Not for `start`: the QEMU it launches must outlive it.
    const bool own_tree = args.substr(0, args.find(' ')) != "start";
    HANDLE tree = own_tree ? CreateJobObjectW(nullptr, nullptr) : nullptr;
    const BOOL started = create_owned_process_inheriting_a(line.data(), CREATE_NO_WINDOW | CREATE_SUSPENDED, root.c_str(),
                                                           si, inherited, &pi);
    if (nul != INVALID_HANDLE_VALUE) CloseHandle(nul);
    CloseHandle(wr);
    if (!started) {
        CloseHandle(rd);
        if (tree) CloseHandle(tree);
        return run;
    }
    if (tree && !AssignProcessToJobObject(tree, pi.hProcess)) { CloseHandle(tree); tree = nullptr; }   // falls back to the process only
    ResumeThread(pi.hThread);
    run.started = true;

    std::mutex out_mu;
    std::string acc;
    std::promise<void> reader_done;
    auto reader_finished = reader_done.get_future();
    std::thread reader([&] {
        char chunk[4096];
        DWORD n = 0;
        while (ReadFile(rd, chunk, sizeof(chunk), &n, nullptr) && n) {
            // No copy: `create` prints progress for hours, and the caller only scans the end.
            std::lock_guard<std::mutex> lock(out_mu);
            acc.append(chunk, n);
            if (on_output) on_output(acc);
        }
        reader_done.set_value();
    });

    HANDLE waits[2] = {pi.hProcess, cancel ? cancel->handle() : nullptr};
    const auto ms = timeout.count() <= 0 ? 0 : (timeout.count() >= INFINITE ? INFINITE - 1 : static_cast<DWORD>(timeout.count()));
    const DWORD wait = WaitForMultipleObjects(cancel ? 2 : 1, waits, FALSE, ms);
    if (wait == WAIT_OBJECT_0) {
        DWORD code = 1;
        GetExitCodeProcess(pi.hProcess, &code);
        run.exit_code = static_cast<int>(code);
    } else {
        run.cancelled = wait == WAIT_OBJECT_0 + 1;
        run.timed_out = !run.cancelled;
        // L-120: a terminated reims-util lives on until NTFS has zero-filled its .part up to its last
        // write, minutes for 19.7 GB. Return only once the tree is gone, so nothing writes after a
        // cancel and setup stays busy (Install, update and uninstall held) until then. The job's
        // own count drops at once, so wait on the processes it held before the terminate.
        std::vector<HANDLE> members;
        if (tree) {
            struct { JOBOBJECT_BASIC_PROCESS_ID_LIST head; ULONG_PTR more[255]; } list{};
            list.head.NumberOfAssignedProcesses = 256;
            if (QueryInformationJobObject(tree, JobObjectBasicProcessIdList, &list, sizeof(list), nullptr))
                for (DWORD i = 0; i < list.head.NumberOfProcessIdsInList; ++i) {
                    HANDLE h = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, static_cast<DWORD>(list.head.ProcessIdList[i]));
                    BOOL in_tree = FALSE;
                    if (h && IsProcessInJob(h, tree, &in_tree) && in_tree) members.push_back(h);   // not a reused id
                    else if (h) CloseHandle(h);
                }
        }
        if (!tree || !TerminateJobObject(tree, 1)) TerminateProcess(pi.hProcess, 1);
        WaitForSingleObject(pi.hProcess, 5000);
        const auto give_up = std::chrono::steady_clock::now() + std::chrono::minutes(10);
        for (HANDLE h : members) {
            const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(give_up - std::chrono::steady_clock::now()).count();
            WaitForSingleObject(h, left > 0 ? static_cast<DWORD>(left) : 0);
            CloseHandle(h);
        }
    }
    if (tree) CloseHandle(tree);   // no kill-on-close: a normal exit leaves its children alone
    // A grandchild (QEMU) may still hold the pipe's write end: stop the read after 5 s.
    if (reader_finished.wait_for(std::chrono::seconds(5)) != std::future_status::ready)
        while (reader_finished.wait_for(std::chrono::milliseconds(100)) != std::future_status::ready)
            CancelSynchronousIo(reader.native_handle());
    reader.join();
    CloseHandle(rd);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    run.output = std::move(acc);
    return run;
}

} // namespace wsm::runtime
