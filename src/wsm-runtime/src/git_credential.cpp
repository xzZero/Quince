#include "wsm/git_credential.hpp"

#include "wsm/port_forwarder.hpp"

#include <atomic>
#include <thread>
#include <vector>

namespace wsm::runtime {

std::filesystem::path git_for_windows_exe() {
    wchar_t dir[MAX_PATH] = {};
    DWORD size = sizeof(dir);
    if (RegGetValueW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\GitForWindows", L"InstallPath", RRF_RT_REG_SZ, nullptr, dir, &size) != ERROR_SUCCESS)
        return {};
    std::error_code ec;
    const auto git = std::filesystem::path(dir) / L"cmd" / L"git.exe";
    return std::filesystem::is_regular_file(git, ec) ? git : std::filesystem::path();
}

int run_git_credential(const std::filesystem::path& git, const char* verb, const std::string& input, std::string& output,
                       DWORD timeout_ms, const std::filesystem::path& work_dir) {
    output.clear();
    std::error_code ec;
    if (!verb || !std::filesystem::is_regular_file(git, ec)) return -1;
    // Security review L2: a fixed folder, and no repository search above it, so no repository's
    // .git\config (in a share, or around wsmacd's working folder) can name a helper command.
    std::filesystem::create_directories(work_dir, ec);
    if (work_dir.empty() || !std::filesystem::is_directory(work_dir, ec)) return -1;
    SetEnvironmentVariableW(L"GIT_CEILING_DIRECTORIES", work_dir.parent_path().c_str());
    // Inherited by git: no terminal prompt (wsmacd has no console). wsmacd itself never runs git
    // interactively, so setting it process-wide changes nothing else.
    SetEnvironmentVariableW(L"GIT_TERMINAL_PROMPT", L"0");
    // Security review L1: cmd\git.exe is a launcher; the real git and its helper (Git Credential
    // Manager) hold the stdout pipe too. Their own job ends them all on timeout, and on return.
    HANDLE job = CreateJobObjectW(nullptr, nullptr);
    if (!job) return -1;
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof(limits))) { CloseHandle(job); return -1; }
    const std::wstring verb_w(verb, verb + std::char_traits<char>::length(verb));
    HANDLE in = nullptr, out = nullptr;
    HANDLE process = spawn_owned_io_in_job({git.wstring(), L"credential", verb_w}, &out, &in, job, work_dir);
    if (!process) { CloseHandle(job); return -1; }
    HANDLE done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    std::atomic<bool> sent{false}, timed_out{false};
    std::thread writer([in, &input, &sent] {
        DWORD written = 0;
        sent = WriteFile(in, input.data(), static_cast<DWORD>(input.size()), &written, nullptr) && written == input.size();
        CloseHandle(in);   // EOF: git reads the request to its end
    });
    // Waits on "done", not on the launcher: whatever holds the pipe, the job is ended at timeout_ms.
    std::thread watchdog([job, done, timeout_ms, &timed_out] {
        if (!done || WaitForSingleObject(done, timeout_ms) != WAIT_OBJECT_0) {
            timed_out = true;
            TerminateJobObject(job, 255);
        }
    });
    char buf[4096];
    DWORD got = 0;
    while (ReadFile(out, buf, sizeof(buf), &got, nullptr) && got > 0)
        if (output.size() < 65536) output.append(buf, std::min<size_t>(got, 65536 - output.size()));
    CloseHandle(out);
    WaitForSingleObject(process, INFINITE);   // bounded: the watchdog ends the job at timeout_ms
    if (done) SetEvent(done);
    watchdog.join();
    writer.join();
    DWORD code = 255;
    GetExitCodeProcess(process, &code);
    CloseHandle(process);
    if (done) CloseHandle(done);
    CloseHandle(job);   // KILL_ON_JOB_CLOSE: nothing git started outlives the call
    if (timed_out) {
        output.clear();
        return 255;
    }
    return sent ? static_cast<int>(code) : -1;
}

} // namespace wsm::runtime
