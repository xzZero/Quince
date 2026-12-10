#include "wsmac/cli.hpp"

#include <windows.h>

#include <algorithm>
#include <iostream>
#include <mutex>
#include <vector>

namespace wsmac {
namespace {

constexpr const wchar_t* kDestination = L"wsm@127.0.0.1";   // the existing guest user (G1)
constexpr DWORD kSideCallMs = 5000;                          // stop and probe calls

std::wstring widen(const std::string& s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(n > 0 ? static_cast<size_t>(n) : 0, L'\0');
    if (n > 0) MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

// The session Ctrl+C acts on. Guarded by g_mu; ssh stays open while g_active points here.
struct Active {
    const wsm::runtime::GuestSsh* g;
    Mode mode;
    std::string run_id;
    HANDLE ssh;
    int presses = 0;
};
std::mutex g_mu;
Active* g_active = nullptr;

// Starts ssh.exe inside a job that is killed when wsmac.exe's last handle to it closes, so a
// hard-killed wsmac.exe cannot leave ssh.exe running. The job handle is never closed on purpose.
BOOL create_ssh_process(const wsm::runtime::GuestSsh& g, std::wstring& line, BOOL inherit, STARTUPINFOW& si,
                        PROCESS_INFORMATION& pi, DWORD flags = 0) {
    static const HANDLE job = [] {
        HANDLE j = CreateJobObjectW(nullptr, nullptr);
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION info{};
        info.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if (j && !SetInformationJobObject(j, JobObjectExtendedLimitInformation, &info, sizeof(info))) {
            CloseHandle(j);
            j = nullptr;
        }
        return j;
    }();
    if (!job) return FALSE;
    // With inherit, ssh.exe gets si's std handles and nothing else wsmac has open as inheritable (L3).
    std::vector<HANDLE> handles;
    if (inherit && (si.dwFlags & STARTF_USESTDHANDLES))
        for (HANDLE h : {si.hStdInput, si.hStdOutput, si.hStdError})
            if (h && h != INVALID_HANDLE_VALUE && std::find(handles.begin(), handles.end(), h) == handles.end()) handles.push_back(h);
    STARTUPINFOEXW six{};
    six.StartupInfo = si;
    six.StartupInfo.cb = sizeof(six);
    std::vector<char> attrs_buf;
    if (!handles.empty()) {
        SIZE_T size = 0;
        InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
        attrs_buf.resize(size);
        six.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attrs_buf.data());
        if (!InitializeProcThreadAttributeList(six.lpAttributeList, 1, 0, &size)) return FALSE;
        if (!UpdateProcThreadAttribute(six.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, handles.data(),
                                       handles.size() * sizeof(HANDLE), nullptr, nullptr)) {
            DeleteProcThreadAttributeList(six.lpAttributeList);
            return FALSE;
        }
    }
    const BOOL created = CreateProcessW(g.ssh_exe.c_str(), line.data(), nullptr, nullptr, !handles.empty(),
                                        CREATE_SUSPENDED | flags | (handles.empty() ? 0 : EXTENDED_STARTUPINFO_PRESENT),
                                        nullptr, nullptr, &six.StartupInfo, &pi);
    if (six.lpAttributeList) DeleteProcThreadAttributeList(six.lpAttributeList);
    if (!created) return FALSE;
    if (!AssignProcessToJobObject(job, pi.hProcess)) {
        const DWORD error = GetLastError();
        TerminateProcess(pi.hProcess, 1);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        pi = {};
        SetLastError(error);
        return FALSE;
    }
    ResumeThread(pi.hThread);
    return TRUE;
}

// A short extra call (stop or probe): ssh -n, no inherited handles, killed after kSideCallMs.
// Returns ssh's exit code, or -1 when it could not run or timed out.
int side_call(const wsm::runtime::GuestSsh& g, const std::string& remote) {
    std::vector<std::wstring> argv = {g.ssh_exe.wstring(), L"-T", L"-n"};
    for (auto& o : wsm::runtime::guest_ssh_options(g)) argv.push_back(std::move(o));
    argv.insert(argv.end(), {L"--", kDestination, widen(remote)});
    std::wstring line = wsm::runtime::windows_command_line(argv);
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!create_ssh_process(g, line, FALSE, si, pi)) return -1;
    CloseHandle(pi.hThread);
    DWORD code = static_cast<DWORD>(-1);
    if (WaitForSingleObject(pi.hProcess, kSideCallMs) == WAIT_OBJECT_0) GetExitCodeProcess(pi.hProcess, &code);
    else TerminateProcess(pi.hProcess, 1);
    CloseHandle(pi.hProcess);
    return static_cast<int>(code);
}

BOOL WINAPI on_console_ctrl(DWORD type) {
    if (type != CTRL_C_EVENT && type != CTRL_BREAK_EVENT) return FALSE;
    interrupt_session();
    return TRUE;   // wsmac never dies before ssh: the guest command's own exit code comes back
}

} // namespace

Mode choose_mode(bool stdin_is_console, bool stdout_is_console) {
    return stdin_is_console && stdout_is_console ? Mode::Pty : Mode::Pipe;
}

StdHandles process_std_handles() {
    return {GetStdHandle(STD_INPUT_HANDLE), GetStdHandle(STD_OUTPUT_HANDLE), GetStdHandle(STD_ERROR_HANDLE)};
}

std::vector<std::wstring> session_argv(const wsm::runtime::GuestSsh& g, Mode mode, const std::string& remote_command) {
    std::vector<std::wstring> argv = {g.ssh_exe.wstring(), mode == Mode::Pty ? L"-tt" : L"-T"};
    for (auto& o : wsm::runtime::guest_ssh_options(g)) argv.push_back(std::move(o));
    // "--" ends ssh's options, so neither the destination nor the command is read as one.
    argv.insert(argv.end(), {L"--", kDestination, widen(remote_command)});
    return argv;
}

void interrupt_session() {
    std::unique_lock<std::mutex> lock(g_mu);
    if (!g_active || g_active->mode == Mode::Pty) return;   // Pty: ssh.exe sends ^C through the tty
    const int press = ++g_active->presses;
    if (press >= 3) {
        TerminateProcess(g_active->ssh, 130);
        return;
    }
    const wsm::runtime::GuestSsh g = *g_active->g;
    const std::string id = g_active->run_id;
    lock.unlock();
    // ssh without a PTY leaves the guest command running when killed (G8): signal it by run id.
    side_call(g, stop_command(id, press == 1 ? 2 : 15));
}

int run_session(const wsm::runtime::GuestSsh& g, Mode mode, const std::string& remote_command,
                const std::string& run_id, StdHandles handles, const std::function<bool()>& guest_running) {
    // L-227: Git Bash starts programs with "ignore Ctrl+C" set, which would keep on_console_ctrl
    // from ever running. Ctrl+C is how a session's guest command is stopped, so take it back; the
    // flag is per process, so the parent's own choice is unchanged.
    SetConsoleCtrlHandler(nullptr, FALSE);
    static const bool handler_installed = SetConsoleCtrlHandler(on_console_ctrl, TRUE) != FALSE;
    (void)handler_installed;
    std::wstring line = wsm::runtime::windows_command_line(session_argv(g, mode, remote_command));
    for (void* h : {handles.in, handles.out, handles.err})
        SetHandleInformation(static_cast<HANDLE>(h), HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = static_cast<HANDLE>(handles.in);
    si.hStdOutput = static_cast<HANDLE>(handles.out);
    si.hStdError = static_cast<HANDLE>(handles.err);
    PROCESS_INFORMATION pi{};
    // The CLI never copies stdio itself, so binary pipes reach ssh unchanged.
    // Pipe mode: ssh.exe gets its own process group, so the console's Ctrl+C reaches only wsmac,
    // which signals the guest command and escalates (M2). Pty mode: ssh.exe sends ^C itself.
    if (!create_ssh_process(g, line, TRUE, si, pi, mode == Mode::Pipe ? CREATE_NEW_PROCESS_GROUP : 0)) {
        std::cerr << "wsmac: cannot start " << g.ssh_exe.string() << " (error " << GetLastError() << ")\n";
        return 255;
    }
    CloseHandle(pi.hThread);
    Active active{&g, mode, run_id, pi.hProcess};
    {
        std::lock_guard<std::mutex> l(g_mu);
        g_active = &active;
    }
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 255;
    GetExitCodeProcess(pi.hProcess, &code);
    {
        std::lock_guard<std::mutex> l(g_mu);
        g_active = nullptr;
    }
    CloseHandle(pi.hProcess);
    // 255 is ssh's own failure, or a guest command that really exited 255: a probe tells them apart.
    // Windows OpenSSH also gives 127 when the guest side died by a signal, as in a guest shutdown
    // (L-230); unreachable then means the session was cut, so it ends with 255 like a failed connect.
    // During a macOS shutdown sshd still takes new connections for a moment, so the probe passes:
    // wsmacd's view of the VM decides then. A session cut by a real guest shutdown ends with -1
    // (0xFFFFFFFF, shown as 127 by Git Bash); no remote exit status is above 255 (B-2 T2).
    if ((code == 255 || code == 127 || code > 255) &&(side_call(g, "true") != 0 || (guest_running && !guest_running()))) {
        std::cerr << "wsmac: cannot reach the macOS guest on 127.0.0.1:" << g.port << "\n";
        return 255;
    }
    return static_cast<int>(code);
}

} // namespace wsmac
