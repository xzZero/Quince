#pragma once
// Moving Quince's runtime storage (the VM folders, installers and temp behind the three storage
// symlinks) to another folder: docs/superpowers/specs/2026-12-08-dynamic-resources-design.md 5.1,
// P3 D1 on Linux.
//
// Every VM must be stopped. The move always copies (SHA-256 checked when written and again from
// the disk), then switches each symlink atomically (<link>.quince-new, rename); the original is
// never changed. A journal (runtime/config/storage-move.json) makes each step resumable after a
// crash: copying -> copied -> switching -> switched (-> proven). The old copy is kept until the
// user deletes it (cleanup_move), and only after macOS signed in from the new place.
#include "wsm/job_runner.hpp"

#include <nlohmann/json.hpp>

#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace wsm::runtime {

// The calls a move makes about drives; tests replace them.
struct MoveEnv {
    std::function<uint64_t(const std::filesystem::path&)> free_bytes;          // of the path's drive
    std::function<std::string(const std::filesystem::path&)> volume_fs;       // "ext4", "xfs", "btrfs", "vfat", ... (statfs)
    std::function<bool(const std::filesystem::path&)> fixed_drive;            // not USB, /sys/block/<dev>/removable 0
    std::function<bool(const std::filesystem::path&, const std::filesystem::path&)> same_volume;   // st_dev
    // Tests only: called at each step ("file" after each copied file, "copied", "switching",
    // "link-dir" when a link's new symlink is made, "link-exchanged" after a plain folder was
    // exchanged for its link and before it is kept, "link" after each switched link); false
    // stops the job there, as a crash would.
    std::function<bool(const std::string&)> keep_going;
};
MoveEnv real_move_env();

std::filesystem::path move_journal_path(const std::filesystem::path& root);
// nullopt when no move is in progress (or its journal does not parse).
std::optional<nlohmann::json> read_move_journal(const std::filesystem::path& root);
// A journal in copying, copied or switching: no VM may start and setup may not begin.
bool move_blocks_start(const std::filesystem::path& root);
inline const char* kMoveUnfinished = "A storage move is unfinished. Open Settings > Storage.";
inline const char* kMoveJournalDamaged =
    "Quince's storage move record is damaged, so macOS won't start and its storage can't change. Save a diagnostic report.";
// Why starts and changes wait: "" when nothing blocks them, kMoveUnfinished, or the damaged-journal text.
std::string move_block_reason(const std::filesystem::path& root);
// flock on runtime/config/storage-move.lock (C1). A VM start holds it shared from its
// move_block_reason check to the spawn; a move holds it exclusive from its running check to its
// first journal write. So no VM starts unseen while a move begins.
class MoveLock {
public:
    MoveLock(const std::filesystem::path& root, bool exclusive);
    ~MoveLock();
    MoveLock(const MoveLock&) = delete;
    MoveLock& operator=(const MoveLock&) = delete;
    bool ok() const { return fd_ >= 0; }

private:
    int fd_ = -1;
};
// Called once macOS signed in over ssh: a switched move is then proven (cleanup allowed), but only
// when the running VM's QEMU has a disk under the new location open (/proc/<pid>/fd).
void mark_move_proven(const std::filesystem::path& root);
// The old and new storage while a journal exists; never served to macOS.
std::vector<std::filesystem::path> move_protected_paths(const std::filesystem::path& root);

// Bytes of the files a move would copy (vms and installers, no links, sockets or pid files).
uint64_t storage_used_bytes(const std::filesystem::path& root);

// "" when the picked folder can take the storage (as <picked>/Quince-Runtime); else the reason,
// for the user. share_roots: every shared folder, including the default one. Refused: system
// folders, protected paths (share_protected_paths), the data root and the current storage, a
// symlink, a folder of another user, a filesystem other than ext4, XFS or Btrfs (named in the
// reason), a removable drive, a non-empty Quince-Runtime, and less free space than used + 10 %.
std::string check_move_destination(const std::filesystem::path& root, const std::filesystem::path& picked,
                                   const std::vector<std::filesystem::path>& share_roots, const MoveEnv& env);

// Job bodies; each returns {"ok":true,...} or {"ok":false,"error":...}. control may be null.
nlohmann::json move_storage(const std::filesystem::path& root, const std::filesystem::path& picked,
                            const std::vector<std::filesystem::path>& share_roots, const MoveEnv& env,
                            JobControl* control);
nlohmann::json resume_move(const std::filesystem::path& root, const MoveEnv& env, JobControl* control);
// Before the switch, and during it (switched links go back atomically); never once switched.
nlohmann::json rollback_move(const std::filesystem::path& root);
nlohmann::json cleanup_move(const std::filesystem::path& root);

// Deletes path and everything under it without following a symlink: a link is
// removed itself, never what it points to (L-13). Adds the bytes of deleted files to *bytes.
bool remove_tree_no_follow(const std::filesystem::path& path, uint64_t* bytes = nullptr);

} // namespace wsm::runtime
