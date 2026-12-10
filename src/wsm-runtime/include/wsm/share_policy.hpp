#pragma once
// What macOS sees of Windows, and how (TD-06; owner's policy of 2026-12-07). By default one
// dedicated folder is shared read-write (default_share_folder) and no whole drive: C: or any
// other drive root is shared only when the user adds it. Each share is a folder or a drive
// root with a mode, and appears in macOS as ~/Windows/<name> (and /Volumes/<name>).
// The list lives in <root>\runtime\config\shares, one line per share:
// "off|ro|rw<TAB><path><TAB><name>" (UTF-8; files without the name field still load).
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace wsm::runtime {

enum class DriveAccess { Off, ReadOnly, ReadWrite };

// A share as the user chose it.
struct ShareEntry {
    std::filesystem::path path;   // a folder or a drive root ("C:\")
    DriveAccess access;
    std::string name = {};        // its name in macOS, kept in the config once chosen ("" = not yet)
};

// A share as macOS sees it: ~/Windows/<name>. Drive roots are named by their letter ("C"),
// folders by their own name, made unique with "-2", "-3"...
struct Share {
    std::string name;             // UTF-8, one path segment
    std::filesystem::path root;
    DriveAccess access;
};

// H:\WSMac-share when H: is a local drive, otherwise WSMac-share at the root of the data
// root's drive.
std::filesystem::path default_share_folder(const std::filesystem::path& root);
// The saved list. Without one: the default folder (rw) plus the drives the user explicitly
// chose in the old per-drive settings (runtime\config\shared-drives; "off" ones dropped).
std::vector<ShareEntry> load_shares(const std::filesystem::path& root);
bool save_shares(const std::filesystem::path& root, const std::vector<ShareEntry>& entries, std::string& err);

// An absolute local path with a drive letter (no UNC, no relative path).
bool valid_share_path(const std::filesystem::path& path);
bool is_drive_root(const std::filesystem::path& path);
// A whole drive, a folder on the Windows drive, or one in the user folder: read-write there
// lets macOS change programs or settings, so Settings asks first.
bool share_needs_write_warning(const std::filesystem::path& path);
// The mode of a share the user just added: read-only where share_needs_write_warning, else read-write.
DriveAccess default_share_access(const std::filesystem::path& path);
// Gives every entry without a valid, unique name one: the drive letter or the folder's name,
// with "-2", "-3"... when taken. Names are chosen over the whole list, present or not, and kept
// once saved, so unplugging a drive never hands its name to another share (P2 review L2).
void assign_share_names(std::vector<ShareEntry>& entries);
// The shares macOS sees: off entries and missing folders left out; names from the entries
// (assign_share_names for any still unnamed).
std::vector<Share> effective_shares(const std::vector<ShareEntry>& entries);
// "$HOME/Windows/<name>/<rest>" for a Windows path inside a share (compared without case;
// with nested shares the deepest one wins); "" for a path outside every share.
std::string share_guest_path(const std::vector<Share>& shares, const std::filesystem::path& windows_path);

// A path segment from the guest that Win32 keeps as it is: not empty once trailing dots and
// spaces are dropped ("...", ". ."), and not a device name (CON, PRN, AUX, NUL, COM1-9,
// LPT1-9, with or without an extension).
bool safe_path_segment(std::string_view segment);

// Fixed and removable drives on this PC, A..Z.
std::vector<char> present_drive_letters();

// Never served, whatever the shares (H5): the WSMac root, the runtime folders and their
// storage target, the install's bin and ui folders, %USERPROFILE%\.wsmacconfig,
// %LOCALAPPDATA%\WSMac and both Startup folders.
std::vector<std::filesystem::path> share_protected_paths(const std::filesystem::path& root, const std::filesystem::path& bin_dir,
                                                         const std::filesystem::path& ui_dir);

// The path as Windows resolves it ("C:\Users\x", no "\\?\"): the deepest existing ancestor
// through junctions, symlinks and 8.3 names (GetFinalPathNameByHandleW), plus the names that
// do not exist yet without trailing dots and spaces. nullopt for UNC paths, volumes without a
// drive letter, and any error other than "not found".
std::optional<std::wstring> share_final_path(const std::filesystem::path& path);

// Entry: read or write the path itself. Tree: also everything below it (DELETE, MOVE, the
// destination a COPY or MOVE replaces). CopySource: Tree, and no reparse point below it,
// because a recursive copy follows them.
enum class ShareUse { Entry, Tree, CopySource };
// True when path resolves under share_root (a junction or symlink may not leave the share)
// and under no protected path; for Tree and CopySource, no protected path may lie under it
// either. Names are compared case-insensitively on final paths.
bool share_path_allowed(const std::filesystem::path& path, const std::filesystem::path& share_root, ShareUse use,
                        const std::vector<std::filesystem::path>& protected_paths);
// The same rules for a final path already known, e.g. from an open handle (handle_final_path):
// the WebDAV server checks the handle it then reads or writes through, so a junction swapped
// in after a path check cannot redirect the I/O (review item 1). CopySource is treated as Tree.
bool share_final_allowed(const std::wstring& final_path, const std::filesystem::path& share_root, ShareUse use,
                         const std::vector<std::filesystem::path>& protected_paths);
// Where an open handle's file or folder is ("C:\x", no "\\?\"); nullopt for UNC or on error.
std::optional<std::wstring> handle_final_path(void* handle);

// "off" | "ro" | "rw"; parse_drive_access returns false for anything else.
const char* drive_access_name(DriveAccess a);
bool parse_drive_access(const std::string& name, DriveAccess& out);

} // namespace wsm::runtime
