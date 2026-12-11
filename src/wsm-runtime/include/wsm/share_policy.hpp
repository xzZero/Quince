#pragma once
// What macOS sees of Linux, and how (TD-06; owner's policy of 2026-12-07, spec 9). By default one
// dedicated folder, ~/Quince-share, is shared read-write (default_share_folder); any other folder
// is shared only when the user adds it, $HOME itself only by explicit opt-in. Each share is a
// folder with a mode, and appears in macOS as ~/Windows/<name> (and /Volumes/<name>).
// The list lives in <root>/runtime/config/shares, one line per share:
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
    std::filesystem::path path;   // a folder
    DriveAccess access;
    std::string name = {};        // its name in macOS, kept in the config once chosen ("" = not yet)
};

// A share as macOS sees it: ~/Windows/<name>. Folders are named by their own name, made unique
// with "-2", "-3"...
struct Share {
    std::string name;             // UTF-8, one path segment
    std::filesystem::path root;   // canonical
    DriveAccess access;
};

// home_dir()/Quince-share (kShareName), whatever the data root.
std::filesystem::path default_share_folder(const std::filesystem::path& root);
// The saved list (entries whose folder exists but is no longer valid are dropped with a log line).
// Without one: the default folder (rw).
std::vector<ShareEntry> load_shares(const std::filesystem::path& root);
bool save_shares(const std::filesystem::path& root, const std::vector<ShareEntry>& entries, std::string& err);

// std::filesystem::canonical(p) when it is an existing directory, else nullopt.
std::optional<std::filesystem::path> canonical_share_root(const std::filesystem::path& p);
// On canonical_share_root(p): not "/", not under /proc, /sys, /dev or /run, and neither equal to
// nor inside a path of share_protected_paths (of the current data root). A share that contains a
// protected path is valid: the WebDAV server refuses the protected subpaths themselves.
bool valid_share_path(const std::filesystem::path& path);
// The canonical path is "/".
bool is_drive_root(const std::filesystem::path& path);
// $HOME itself, a dotfile subtree of $HOME (~/.config, ~/.local...) or any path outside $HOME:
// read-write there lets macOS change programs or settings, so Settings asks first.
bool share_needs_write_warning(const std::filesystem::path& path);
// The mode of a share the user just added: read-only, except the default folder.
DriveAccess default_share_access(const std::filesystem::path& path);
// Gives every entry without a valid, unique name one: the folder's name, with "-2", "-3"... when
// taken. Names are chosen over the whole list, present or not, and kept once saved, so a
// missing folder never hands its name to another share (P2 review L2).
void assign_share_names(std::vector<ShareEntry>& entries);
// The shares macOS sees: off entries, missing and no longer valid folders left out (re-validated
// on the canonical root on every call); names from the entries.
std::vector<Share> effective_shares(const std::vector<ShareEntry>& entries);
// "$HOME/Windows/<name>/<rest>" for a host path inside a share (by component, case-sensitive;
// with nested shares the deepest one wins); "" for a path outside every share.
std::string share_guest_path(const std::vector<Share>& shares, const std::filesystem::path& host_path);

// A path segment that is safe as a share name: not empty once trailing dots and spaces are
// dropped, and not a Win32 device name (macOS and Windows clients may see the same share).
bool safe_path_segment(std::string_view segment);

// Never served, whatever the shares (H5), all canonical (missing ones as weakly_canonical, so a
// folder not made yet stays protected): the data root and its runtime folders and storage
// target, the program dir, the UI dir, ~/.ssh, ~/.gnupg, $XDG_CONFIG_HOME/quince,
// $XDG_RUNTIME_DIR/quince, the folder of every daemon-owned 0600 secret (API, share and
// interop tokens, runtime password, guest ssh key), Git's global config (~/.gitconfig,
// ~/.config/git, $XDG_CONFIG_HOME/git), and the autostart and exec vectors: autostart,
// systemd/user and environment.d under ~/.config and $XDG_CONFIG_HOME, applications under
// ~/.local/share and $XDG_DATA_HOME, and the shell rc/profile files in $HOME.
std::vector<std::filesystem::path> share_protected_paths(const std::filesystem::path& root, const std::filesystem::path& bin_dir,
                                                         const std::filesystem::path& ui_dir);
// canonical equals or lies under an entry (by component, case-sensitive).
bool path_is_protected(const std::filesystem::path& canonical, const std::vector<std::filesystem::path>& protected_paths);

// The path as Linux resolves it: std::filesystem::weakly_canonical; nullopt on error.
std::optional<std::string> share_final_path(const std::filesystem::path& path);

// Entry: read or write the path itself. Tree: also everything below it (DELETE, MOVE, the
// destination a COPY or MOVE replaces). CopySource: Tree, and no symlink below it.
enum class ShareUse { Entry, Tree, CopySource };
// True when path resolves under share_root (a symlink may not leave the share) and under no
// protected path; for Tree and CopySource, no protected path may lie under it either.
bool share_path_allowed(const std::string& path, const std::filesystem::path& share_root, ShareUse use,
                        const std::vector<std::filesystem::path>& protected_paths);
// The same rules for a final path already known, e.g. from an open fd (handle_final_path).
// CopySource is treated as Tree.
bool share_final_allowed(const std::string& final_path, const std::filesystem::path& share_root, ShareUse use,
                         const std::vector<std::filesystem::path>& protected_paths);
// readlink("/proc/self/fd/<fd>"); nullopt on error.
std::optional<std::string> handle_final_path(int fd);

// "off" | "ro" | "rw"; parse_drive_access returns false for anything else.
const char* drive_access_name(DriveAccess a);
bool parse_drive_access(const std::string& name, DriveAccess& out);

} // namespace wsm::runtime
