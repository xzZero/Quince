#include "wsm/keychain.hpp"

#include <algorithm>
#include <cctype>
#include <stdexcept>

namespace wsm::runtime {
namespace {

// Single-quoted for sh; the checks below leave no single quote problem except the quote itself.
std::string sh_quote(const std::string& s) {
    std::string out = "'";
    for (char c : s) out += c == '\'' ? std::string("'\\''") : std::string(1, c);
    return out + "'";
}

void check_password(const std::string& p, const char* what) {
    for (unsigned char c : p)
        if (c == '"' || c == '\\' || c < 0x20 || c == 0x7f)
            throw std::invalid_argument(std::string(what) + " holds a double quote, a backslash or a control character");
}

} // namespace

std::optional<KeychainItem> keychain_item_kind(const std::filesystem::path& file) {
    std::string ext = file.extension().string();
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (ext == ".p12" || ext == ".pfx") return KeychainItem::Identity;
    if (ext == ".mobileprovision" || ext == ".provisionprofile") return KeychainItem::Profile;
    return std::nullopt;
}

std::string base64_encode(const std::string& bytes) {
    static constexpr char kAlphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    size_t i = 0;
    for (; i + 2 < bytes.size(); i += 3) {
        const unsigned v = (static_cast<unsigned char>(bytes[i]) << 16) | (static_cast<unsigned char>(bytes[i + 1]) << 8) |
                           static_cast<unsigned char>(bytes[i + 2]);
        out += {kAlphabet[v >> 18], kAlphabet[(v >> 12) & 63], kAlphabet[(v >> 6) & 63], kAlphabet[v & 63]};
    }
    if (i + 1 == bytes.size()) {
        const unsigned v = static_cast<unsigned char>(bytes[i]) << 16;
        out += {kAlphabet[v >> 18], kAlphabet[(v >> 12) & 63], '=', '='};
    } else if (i + 2 == bytes.size()) {
        const unsigned v = (static_cast<unsigned char>(bytes[i]) << 16) | (static_cast<unsigned char>(bytes[i + 1]) << 8);
        out += {kAlphabet[v >> 18], kAlphabet[(v >> 12) & 63], kAlphabet[(v >> 6) & 63], '='};
    }
    return out;
}

std::string keychain_stdin(const std::string& script, KeychainItem kind, const std::string& file_bytes,
                           const std::string& file_password, const std::string& keychain_password) {
    if (file_bytes.size() > kKeychainFileMax) throw std::invalid_argument("the file is larger than 1 MiB");
    check_password(keychain_password, "the keychain password");
    std::string out = "WSMAC_KC_MODE=" + std::string(kind == KeychainItem::Identity ? "identity" : "profile") + "\n";
    out += "WSMAC_KC_PASSWORD=" + sh_quote(keychain_password) + "\n";
    if (kind == KeychainItem::Identity) {
        check_password(file_password, "the file's password");
        out += "WSMAC_P12_PASSWORD=" + sh_quote(file_password) + "\n";
    }
    // 76-column base64 lines; the alphabet holds no character that could end the heredoc.
    const std::string b64 = base64_encode(file_bytes);
    out += "wsmac_kc_file() {\ncat <<'WSMAC_KC_END'\n";
    for (size_t i = 0; i < b64.size(); i += 76) out += b64.substr(i, 76) + "\n";
    out += "WSMAC_KC_END\n}\n";
    return out + script;
}

std::string keychain_unlock_stdin(const std::string& script, const std::string& keychain_password) {
    check_password(keychain_password, "the keychain password");
    return "WSMAC_KC_MODE=unlock\nWSMAC_KC_PASSWORD=" + sh_quote(keychain_password) + "\n" + script;
}

} // namespace wsm::runtime
