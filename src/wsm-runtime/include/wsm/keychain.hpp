#pragma once
// P4 K1: signing identities and provisioning profiles into the guest's login keychain, and a
// keychain unlock for codesign over ssh (wsmac-keychain.sh); built on Linux unchanged (P2 X1).
// Decision D-9: no password is ever in an argv; both travel on the stdin of "/bin/sh -s" and from
// there on the stdin of "security -i".
#include <filesystem>
#include <optional>
#include <string>

namespace wsm::runtime {

enum class KeychainItem { Identity, Profile };

// .p12/.pfx: Identity; .mobileprovision/.provisionprofile: Profile (any case); else nullopt.
std::optional<KeychainItem> keychain_item_kind(const std::filesystem::path& file);

inline constexpr size_t kKeychainFileMax = 1024 * 1024;

// The stdin for "/bin/sh -s": WSMAC_KC_MODE, the passwords, the file as base64 in a heredoc
// function (wsmac_kc_file), then the script. Throws std::invalid_argument for a password with a
// double quote, a backslash or a control character (they would break security -i's quoting), or a
// file over kKeychainFileMax. The profile mode carries no p12 password.
std::string keychain_stdin(const std::string& script, KeychainItem kind, const std::string& file_bytes,
                           const std::string& file_password, const std::string& keychain_password);
std::string keychain_unlock_stdin(const std::string& script, const std::string& keychain_password);

std::string base64_encode(const std::string& bytes);

} // namespace wsm::runtime
