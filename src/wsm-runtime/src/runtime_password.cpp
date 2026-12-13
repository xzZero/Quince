#include "wsm/vm_paths.hpp"
#include "wsm/runtime_password.hpp"
#include "wsm/secret_file.hpp"
#include "wsm/guest_app_path.hpp"
#include "wsm/guest_ssh.hpp"
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <thread>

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

// The script and secret are delivered on stdin, never in argv (visible in /proc).
int run_guest_script(const std::string& root, const std::string& script) {
    const GuestSsh g = guest_ssh_for_root(root);
    if (g.ssh_exe.empty() || g.key.empty()) return -1;
    return guest_exec(g, "/bin/sh -s", 60000, nullptr, &script);
}
} // namespace

bool read_runtime_password(const std::string& root, std::string& password, std::string& error) {
    // An unfinished change leaves password.pending; the saved password stays readable meanwhile
    // (reconcile_runtime_password decides which of the two macOS accepts).
    const std::string file = path_for(root, "password");
    const auto stored = wsm::core::read_secret_file(file, wsm::core::SecretPolicy::Tighten);
    if (!stored) {
        std::error_code ec;
        error = std::filesystem::exists(file, ec) ? "The saved runtime password can't be read by this account."
                                                  : "The runtime password is not available on this PC.";
        return false;
    }
    password = *stored;
    if (password.empty() || password.size() > 128) { error = "The saved runtime password is invalid."; return false; }
    return true;
}

std::filesystem::path sudo_password_marker(const std::string& root) { return path_for(root, "sudo-password-needed"); }

bool runtime_password_pending(const std::string& root) {
    std::error_code ec;
    return std::filesystem::exists(path_for(root, "password.pending"), ec);
}

namespace {
bool read_file_trimmed(const std::string& path, std::string& value) {
    const auto stored = wsm::core::read_secret_file(path, wsm::core::SecretPolicy::Tighten);
    if (!stored) return false;
    value = *stored;
    return !value.empty() && value.size() <= 128;
}

// The macOS runtime may still be waking from an idle pause or finishing its boot: the first SSH
// connection can fail although the next one, seconds later, succeeds. Users got "not responding"
// with the runtime visibly running.
bool runtime_reachable(const std::string& root, int (*runner)(const std::string&, const std::string&)) {
    for (int attempt = 0; attempt < 3; ++attempt) {
        if (runner(root, "exit 0\n") == 0) return true;
        if (attempt < 2) std::this_thread::sleep_for(std::chrono::seconds(2));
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
    // (the "shown password doesn't work" reports) can be replaced, unless [user] passwordlessSudo
    // is off: then sudo needs that very password, and the script exits 12 (L-812).
    std::string old, ignored;
    if (!read_runtime_password(root, old, ignored)) old.clear();
    const std::string pending = path_for(root, "password.pending");
    // Exclusive creation prevents two manager windows from changing the account concurrently.
    // The 0600 pending file holds the password (TD-10); EEXIST (a stale file too, as in WSMac) is the lock.
    if (!wsm::core::create_secret_file_exclusive(pending, password)) {
        error = errno == EEXIST ? "Another password change is in progress. Try again in a moment."
                                : "Could not save the pending password.";
        return false;
    }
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
        "QUINCE_SUDO_PW=$new\n"   // passwordlessSudo off: a later sudo here asks quince-askpass, now with the new one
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
            error = rc == 12 && guest_sudo_needs_password(root)
                ? "macOS no longer accepts Quince's saved password, and Passwordless sudo is off, so Quince can't change it. "
                  "Change the macOS password back to the saved one, or turn passwordless sudo back on (see L-812 in docs/limitations.md)."
                : rc == 12 ? "The runtime account can't make changes right now. Restart the runtime and try again."
                             : "The password could not be changed. Start the runtime and try again.";
        } else {
            error = "The connection to the runtime was interrupted. WSMac will check which password macOS accepted the next time you open or change it.";
        }
        return false;
    }
    if (std::rename(pending.c_str(), path_for(root, "password").c_str()) != 0) {
        error = "macOS accepted the new password, but WSMac could not save it. It will be saved the next time you open Settings.";
        return false;
    }
    // Durable once the folder is synced: a crash must not bring back the old password.
    wsm::core::secret_detail::fsync_dir(std::filesystem::path(path_for(root, "password")).parent_path());
    return true;
}

bool change_runtime_password(const std::string& root, const std::string& password, std::string& error) {
    return change_runtime_password_with_runner(root, password, error, run_guest_script);
}

bool reconcile_runtime_password(const std::string& root, std::string& error) {
    return reconcile_runtime_password_with_runner(root, error, run_guest_script);
}
} // namespace wsm::runtime
