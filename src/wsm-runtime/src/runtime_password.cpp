#include "wsm/vm_paths.hpp"
#include "wsm/child_processes.hpp"
#include "wsm/runtime_password.hpp"
#include "wsm/secret_file.hpp"
#include "wsm/guest_app_path.hpp"
#include "wsm/ssh_private_key.hpp"
#include "wsm/ssh_tools.hpp"
#include "wsm/ssh_port.hpp"
#include <windows.h>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <vector>

namespace wsm::runtime {
namespace {
std::string path_for(const std::string& root, const char* name) {
    return (active_vm(root).guest_dir() / name).string();
}

// macOS auto-login expects this obfuscated, padded representation in /etc/kcpassword.
std::string kc_password(const std::string& password) {
    static const unsigned char key[] = {0x7D,0x89,0x52,0x23,0xD2,0xBC,0xDD,0xEA,0xA3,0xB9,0x1F};
    std::string bytes = password; bytes.push_back('\0');
    while (bytes.size() % 12) bytes.push_back('\0');
    for (size_t i = 0; i < bytes.size(); ++i) bytes[i] ^= key[i % sizeof(key)];
    return bytes;
}

// The script and secret are delivered on stdin, not in a command line or the local HTTP API.
int run_guest_script(const std::string& root, const std::string& script) {
    // Not inheritable: ssh gets only these, through its handle list (review item 9).
    HANDLE read_pipe = nullptr, write_pipe = nullptr;
    if (!CreatePipe(&read_pipe, &write_pipe, nullptr, 0)) return -1;
    HANDLE nul = CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                             OPEN_EXISTING, 0, nullptr);
    if (nul == INVALID_HANDLE_VALUE) { CloseHandle(read_pipe); CloseHandle(write_pipe); return -1; }
    std::string key = ssh_private_key_path(root);
    if (key.empty()) { CloseHandle(read_pipe); CloseHandle(write_pipe); CloseHandle(nul); return -1; }
    std::string cmd = ssh_tool_command("ssh") + " -T -i \"" + key +
        "\" -p " + std::to_string(runtime_ssh_port(root)) + " -o IdentitiesOnly=yes -o BatchMode=yes" + ssh_trust_options(root) + ""
        " -o LogLevel=ERROR -o ConnectTimeout=8 wsm@127.0.0.1 /bin/sh -s";
    STARTUPINFOA si{}; si.cb = sizeof(si); si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE; si.hStdInput = read_pipe; si.hStdOutput = nul; si.hStdError = nul;
    PROCESS_INFORMATION pi{};
    std::vector<char> line(cmd.begin(), cmd.end()); line.push_back(0);
    BOOL started = wsm::runtime::create_owned_process_inheriting_a(line.data(), CREATE_NO_WINDOW, nullptr, si,
                                                                   {read_pipe, nul}, &pi);
    CloseHandle(read_pipe); CloseHandle(nul);
    if (!started) { CloseHandle(write_pipe); return -1; }
    DWORD written = 0;
    const bool sent = WriteFile(write_pipe, script.data(), static_cast<DWORD>(script.size()), &written, nullptr)
                      && written == script.size();
    CloseHandle(write_pipe);
    DWORD wait = WaitForSingleObject(pi.hProcess, 60000), code = 255;
    if (wait == WAIT_TIMEOUT) { TerminateProcess(pi.hProcess, 255); WaitForSingleObject(pi.hProcess, 2000); }
    else GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
    return sent ? static_cast<int>(code) : -1;
}
} // namespace

bool read_runtime_password(const std::string& root, std::string& password, std::string& error) {
    // An unfinished change leaves password.pending; the saved password stays readable meanwhile
    // (reconcile_runtime_password decides which of the two macOS accepts). The file is DPAPI-
    // protected for this Windows user (TD-10); a P0-era plaintext file is protected on first read.
    const std::string file = path_for(root, "password");
    bool legacy = false;
    const auto stored = wsm::core::read_secret_file(file, &legacy);
    if (!stored) {
        std::error_code ec;
        error = std::filesystem::exists(file, ec) ? "The saved runtime password can't be read on this Windows account."
                                                  : "The runtime password is not available on this PC.";
        return false;
    }
    password = *stored;
    while (!password.empty() && (password.back() == '\r' || password.back() == '\n')) password.pop_back();
    if (password.empty() || password.size() > 128) { error = "The saved runtime password is invalid."; return false; }
    if (legacy) wsm::core::write_secret_file(file, password);   // best effort; read again next time
    return true;
}

bool runtime_password_pending(const std::string& root) {
    std::error_code ec;
    return std::filesystem::exists(path_for(root, "password.pending"), ec);
}

namespace {
// Protected or legacy plaintext (a pending file written before TD-10).
bool read_file_trimmed(const std::string& path, std::string& value) {
    const auto stored = wsm::core::read_secret_file(path);
    if (!stored) return false;
    value = *stored;
    while (!value.empty() && (value.back() == '\r' || value.back() == '\n')) value.pop_back();
    return !value.empty() && value.size() <= 128;
}

// The macOS runtime may still be waking from an idle pause or finishing its boot: the first SSH
// connection can fail although the next one, seconds later, succeeds. Users got "not responding"
// with the runtime visibly running.
bool runtime_reachable(const std::string& root, int (*runner)(const std::string&, const std::string&)) {
    for (int attempt = 0; attempt < 3; ++attempt) {
        if (runner(root, "exit 0\n") == 0) return true;
        if (attempt < 2) Sleep(2000);
    }
    return false;
}
} // namespace

bool reconcile_runtime_password_with_runner(const std::string& root, std::string& error,
                                            int (*runner)(const std::string&, const std::string&)) {
    const std::string pending = path_for(root, "password.pending");
    if (!runtime_password_pending(root)) return true;
    std::string proposed;
    if (!read_file_trimmed(pending, proposed)) {
        std::error_code ec; std::filesystem::remove(pending, ec);   // empty/corrupt: nothing to keep
        return true;
    }
    // Exit 0: macOS accepts the pending password (the change went through); 1: it doesn't.
    const std::string script =
        "# wsm-reconcile\nset -u\npw=$(printf %s '" + guest_command_base64(proposed) + "' | /usr/bin/base64 -D)\n"
        "/usr/bin/dscl . -authonly wsm \"$pw\" >/dev/null 2>&1 && exit 0\nexit 1\n";
    const int rc = runner(root, script);
    std::error_code ec;
    if (rc == 0) {
        // Saved protected, also when the pending file was legacy plaintext.
        if (!wsm::core::write_secret_file(path_for(root, "password"), proposed)) {
            error = "WSMac couldn't save the runtime password. Check that the WSMac folder is writable."; return false;
        }
        std::filesystem::remove(pending, ec);
        return true;
    }
    if (rc == 1) { std::filesystem::remove(pending, ec); return true; }
    error = "The macOS runtime is not responding. Start it, then try again.";
    return false;
}

bool change_runtime_password_with_runner(const std::string& root, const std::string& password, std::string& error,
                                         int (*runner)(const std::string&, const std::string&)) {
    if (password.size() < 8 || password.size() > 128) { error = "Use 8 to 128 characters."; return false; }
    for (unsigned char c : password) if (c < 32 || c > 126) {
        error = "Use standard printable characters without line breaks."; return false;
    }
    // Do not create a pending transaction until an SSH session is actually reachable.
    if (!runtime_reachable(root, runner)) { error = "The macOS runtime is not responding. Start it, then try again."; return false; }
    // Finish an earlier interrupted change first, instead of refusing every change forever.
    if (!reconcile_runtime_password_with_runner(root, error, runner)) return false;
    // The saved password is only needed to keep the login keychain in step. The account itself
    // is reset with WSM's passwordless sudo, so a saved password that no longer matches macOS
    // (the "shown password doesn't work" reports) can always be replaced.
    std::string old, ignored;
    if (!read_runtime_password(root, old, ignored)) old.clear();
    const std::string pending = path_for(root, "password.pending");
    // Exclusive creation prevents two manager windows from changing the account concurrently.
    HANDLE file = CreateFileA(pending.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) { error = "Another password change is in progress. Try again in a moment."; return false; }
    // The pending file holds the DPAPI-protected password (TD-10); CREATE_NEW above is the lock.
    const auto protected_pw = wsm::core::protect_secret(password);
    DWORD written = 0;
    const bool saved = protected_pw &&
                       WriteFile(file, protected_pw->data(), static_cast<DWORD>(protected_pw->size()), &written, nullptr) &&
                       written == protected_pw->size() && FlushFileBuffers(file);
    CloseHandle(file);
    if (!saved) { DeleteFileA(pending.c_str()); error = "Could not save the pending password."; return false; }
    const std::string script =
        "set -u\nold=$(printf %s '" + guest_command_base64(old) + "' | /usr/bin/base64 -D)\n"
        "new=$(printf %s '" + guest_command_base64(password) + "' | /usr/bin/base64 -D)\n"
        "sudo -n /usr/bin/true >/dev/null 2>&1 || exit 12\n"
        "old_ok=0; [ -n \"$old\" ] && /usr/bin/dscl . -authonly wsm \"$old\" >/dev/null 2>&1 && old_ok=1\n"
        "tmp=$(/usr/bin/mktemp /tmp/wsm-password.XXXXXX) || exit 13\n"
        "dest=/private/etc/.wsm-kcpassword-$$\n"
        "trap 'rm -f \"$tmp\"; sudo -n rm -f \"$dest\"' EXIT\n"
        "printf %s '" + guest_command_base64(kc_password(password)) + "' | /usr/bin/base64 -D > \"$tmp\" || exit 13\n"
        "sudo -n /bin/cp \"$tmp\" \"$dest\" && sudo -n /bin/chmod 600 \"$dest\" && "
        "sudo -n /usr/sbin/chown root:wheel \"$dest\" || exit 13\n"
        "sudo -n /usr/bin/dscl . -passwd /Users/wsm \"$new\" || exit 15\n"
        "if ! sudo -n /bin/mv -f \"$dest\" /private/etc/kcpassword; then\n"
        "  [ \"$old_ok\" = 1 ] && sudo -n /usr/bin/dscl . -passwd /Users/wsm \"$old\" && exit 14\n"
        "  exit 15\nfi\n"
        // Keep the login keychain unlockable with the new password (no prompt for the old one).
        "if [ \"$old_ok\" = 1 ]; then /usr/bin/security set-keychain-password -o \"$old\" -p \"$new\" "
        "\"$HOME/Library/Keychains/login.keychain-db\" >/dev/null 2>&1 || true; fi\n"
        "exit 0\n";
    const int rc = runner(root, script);
    if (rc != 0) {
        if (rc >= 11 && rc <= 14) {
            std::error_code ec; std::filesystem::remove(pending, ec);
            error = rc == 12 ? "The runtime account can't make changes right now. Restart the runtime and try again."
                             : "The password could not be changed. Start the runtime and try again.";
        } else {
            error = "The connection to the runtime was interrupted. WSMac will check which password macOS accepted the next time you open or change it.";
        }
        return false;
    }
    if (!MoveFileExA(pending.c_str(), path_for(root, "password").c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        error = "macOS accepted the new password, but WSMac could not save it. It will be saved the next time you open Settings.";
        return false;
    }
    return true;
}

bool change_runtime_password(const std::string& root, const std::string& password, std::string& error) {
    return change_runtime_password_with_runner(root, password, error, run_guest_script);
}

bool reconcile_runtime_password(const std::string& root, std::string& error) {
    return reconcile_runtime_password_with_runner(root, error, run_guest_script);
}
} // namespace wsm::runtime
