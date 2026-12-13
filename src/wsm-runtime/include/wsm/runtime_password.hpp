#pragma once
#include <cctype>
#include <filesystem>
#include <sstream>
#include <string>

namespace wsm::runtime {
bool read_runtime_password(const std::string& root, std::string& password, std::string& error);
bool change_runtime_password(const std::string& root, const std::string& password, std::string& error);
// True while an interrupted change left password.pending behind.
bool runtime_password_pending(const std::string& root);
// Present while macOS may lack wsm's NOPASSWD sudoers file: [user] passwordlessSudo was off at the last
// guest setup. Quince's commands then send the stored password (guest_sudo_needs_password).
std::filesystem::path sudo_password_marker(const std::string& root);
// Asks macOS which password it accepts and keeps that one (needs the runtime awake).
bool reconcile_runtime_password(const std::string& root, std::string& error);
// /etc/kcpassword as `od -An -v -tx1` prints it, back to the automatic-login password; "" when
// the text is no such file or the password is not 1 to 128 printable characters (L-320).
inline std::string kc_password_from_od(const std::string& od_text) {
    static const unsigned char key[] = {0x7D, 0x89, 0x52, 0x23, 0xD2, 0xBC, 0xDD, 0xEA, 0xA3, 0xB9, 0x1F};
    std::string bytes;
    std::istringstream in(od_text);
    for (std::string word; in >> word;) {
        if (word.size() != 2 || !std::isxdigit(static_cast<unsigned char>(word[0])) ||
            !std::isxdigit(static_cast<unsigned char>(word[1]))) return {};
        bytes.push_back(static_cast<char>(std::stoi(word, nullptr, 16)));
    }
    if (bytes.empty() || bytes.size() % 12) return {};
    std::string pw;
    for (size_t i = 0; i < bytes.size(); ++i) {
        const char c = static_cast<char>(static_cast<unsigned char>(bytes[i]) ^ key[i % sizeof(key)]);
        if (c == '\0') break;
        pw.push_back(c);
    }
    if (pw.empty() || pw.size() > 128) return {};
    for (unsigned char c : pw) if (c < 32 || c > 126) return {};
    return pw;
}
}
