#pragma once
#include <windows.h>
#include "wsm/vm_paths.hpp"
#include "wsm/paths.hpp"
#include "wsm/product.hpp"
#include <aclapi.h>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iterator>
#include <sstream>
#include <string>
#include <vector>

namespace wsm::runtime {
// Restrict a file or directory to the current account, including inherited permissions.
inline bool restrict_to_current_account(const std::filesystem::path& path, bool directory = false) {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return false;
    DWORD size = 0;
    GetTokenInformation(token, TokenUser, nullptr, 0, &size);
    std::vector<unsigned char> bytes(size);
    bool ok = size && GetTokenInformation(token, TokenUser, bytes.data(), size, &size);
    CloseHandle(token);
    if (!ok) return false;
    auto* sid = reinterpret_cast<TOKEN_USER*>(bytes.data())->User.Sid;
    EXPLICIT_ACCESSW entry{};
    entry.grfAccessPermissions = FILE_ALL_ACCESS;
    entry.grfAccessMode = SET_ACCESS;
    entry.grfInheritance = directory ? SUB_CONTAINERS_AND_OBJECTS_INHERIT : NO_INHERITANCE;
    entry.Trustee.TrusteeForm = TRUSTEE_IS_SID;
    entry.Trustee.TrusteeType = TRUSTEE_IS_USER;
    entry.Trustee.ptstrName = reinterpret_cast<LPWSTR>(sid);
    PACL acl = nullptr;
    if (SetEntriesInAclW(1, &entry, nullptr, &acl) != ERROR_SUCCESS) return false;
    std::wstring name = path.wstring();
    DWORD rc = SetNamedSecurityInfoW(name.data(), SE_FILE_OBJECT,
        DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION, nullptr, nullptr, acl, nullptr);
    LocalFree(acl);
    if (rc != ERROR_SUCCESS) return false;
    PACL actual = nullptr; PSECURITY_DESCRIPTOR descriptor = nullptr;
    rc = GetNamedSecurityInfoW(name.data(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION,
                               nullptr, nullptr, &actual, nullptr, &descriptor);
    if (rc != ERROR_SUCCESS) return false;
    ACL_SIZE_INFORMATION info{}; void* item = nullptr;
    SECURITY_DESCRIPTOR_CONTROL control{}; DWORD revision = 0;
    ok = actual && GetSecurityDescriptorControl(descriptor, &control, &revision) &&
         (control & SE_DACL_PROTECTED) && GetAclInformation(actual, &info, sizeof(info), AclSizeInformation) &&
         info.AceCount == 1 && GetAce(actual, 0, &item);
    if (ok) {
        auto* ace = static_cast<ACCESS_ALLOWED_ACE*>(item);
        ok = ace->Header.AceType == ACCESS_ALLOWED_ACE_TYPE && EqualSid(sid, &ace->SidStart) &&
             (ace->Mask & FILE_ALL_ACCESS) == FILE_ALL_ACCESS;
    }
    LocalFree(descriptor);
    return ok;
}

inline bool same_key_contents(const std::filesystem::path& a, const std::filesystem::path& b) {
    std::ifstream x(a, std::ios::binary), y(b, std::ios::binary);
    if (!x || !y) return false;
    return std::string(std::istreambuf_iterator<char>(x), {}) == std::string(std::istreambuf_iterator<char>(y), {});
}

// The guest key remains in its install. If that drive cannot enforce ACLs, use a
// protected per-install copy on the Windows profile drive, never one shared by installs, and one
// per instance (L-317: the ssh entries of several instances use their keys side by side).
inline std::string ssh_private_key_path_impl(const VmPaths& vm, bool force_profile_copy) {
    namespace fs = std::filesystem;
    const std::string root = vm.root.string();
    const fs::path key = vm.guest_dir() / "id_ed25519";
    std::error_code ec;
    if (!fs::is_regular_file(key, ec)) return {};
    if (!force_profile_copy && restrict_to_current_account(key)) return key.string();
    char local[MAX_PATH]{};
    const DWORD n = GetEnvironmentVariableA("LOCALAPPDATA", local, MAX_PATH);
    if (!n || n >= MAX_PATH) return {};
    // Stable FNV-1a identity, rather than the same filename for unrelated WSM roots.
    std::ostringstream id; id << std::hex << std::setw(16) << std::setfill('0') << wsm::core::root_id(root);
    if (!vm.is_default()) id << "-" << vm.name;   // the default instance keeps its P1 place
    const fs::path dir = fs::path(local) / wsm::product::kDataDirName / "ssh" / id.str();
    fs::create_directories(dir, ec);
    if (ec || !restrict_to_current_account(dir, true)) return {};
    const fs::path copy = dir / "id_ed25519";
    if (same_key_contents(key, copy) && restrict_to_current_account(copy)) return copy.string();
    const fs::path temp = dir / ("key-" + std::to_string(GetCurrentProcessId()) + "-" + std::to_string(GetCurrentThreadId()) + ".tmp");
    if (!CopyFileW(key.c_str(), temp.c_str(), TRUE)) return {};
    const bool safe = restrict_to_current_account(temp) &&
        MoveFileExW(temp.c_str(), copy.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
    if (!safe) { DeleteFileW(temp.c_str()); return {}; }
    return restrict_to_current_account(copy) ? copy.string() : std::string{};
}
inline std::string ssh_private_key_path_impl(const std::string& root, bool force_profile_copy) {
    return ssh_private_key_path_impl(active_vm(root), force_profile_copy);
}
inline std::string ssh_private_key_path(const VmPaths& vm) { return ssh_private_key_path_impl(vm, false); }
inline std::string ssh_private_key_path(const std::string& root) {
    return ssh_private_key_path_impl(root, false);
}
}
