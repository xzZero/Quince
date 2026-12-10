#pragma once
// Moving WSMac's runtime storage (the VM folders, installers and temp behind the three runtime
// junctions) to another folder: docs/superpowers/specs/2026-12-08-dynamic-resources-design.md 5.1.
//
// Every VM must be stopped. A journal (runtime\config\storage-move.json) makes each step
// resumable after a crash: copying -> copied -> switching -> switched. The old copy is kept
// until the user deletes it (cleanup_move), and only after macOS signed in from the new place.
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
    std::function<std::wstring(const std::filesystem::path&)> volume_fs;      // "NTFS", "ReFS", ...
    std::function<bool(const std::filesystem::path&)> fixed_drive;            // DRIVE_FIXED
    std::function<bool(const std::filesystem::path&, const std::filesystem::path&)> same_volume;
    // Tests only: called at each step ("file" after each copied file, "copied", "switching",
    // "link" after each junction); false stops the job there, as a crash would.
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
    "WSMac's storage move record is damaged, so macOS won't start and its storage can't change. Save a diagnostic report.";
// Why starts and changes wait: "" when nothing blocks them, kMoveUnfinished, or the damaged-journal text.
std::string move_block_reason(const std::filesystem::path& root);
// Called once macOS signed in over ssh: a switched move is then proven (cleanup allowed).
void mark_move_proven(const std::filesystem::path& root);
// The old and new storage while a journal exists; never served to macOS.
std::vector<std::filesystem::path> move_protected_paths(const std::filesystem::path& root);

// Bytes of the files a move would copy (vms and installers, no links, sockets or pid files).
uint64_t storage_used_bytes(const std::filesystem::path& root);

// "" when the picked folder can take the storage (as <picked>\WSMac-Runtime); else the reason,
// for the user. share_roots: every shared folder, including the default one.
std::string check_move_destination(const std::filesystem::path& root, const std::filesystem::path& picked,
                                   const std::vector<std::filesystem::path>& share_roots, const MoveEnv& env);

// Job bodies; each returns {"ok":true,...} or {"ok":false,"error":...}. control may be null.
nlohmann::json move_storage(const std::filesystem::path& root, const std::filesystem::path& picked,
                            const std::vector<std::filesystem::path>& share_roots, const MoveEnv& env,
                            JobControl* control);
nlohmann::json resume_move(const std::filesystem::path& root, const MoveEnv& env, JobControl* control);
nlohmann::json rollback_move(const std::filesystem::path& root);
nlohmann::json cleanup_move(const std::filesystem::path& root);

// Deletes path and everything under it without following a junction or symlink: a link is
// removed itself, never what it points to (L-13). Adds the bytes of deleted files to *bytes.
bool remove_tree_no_follow(const std::filesystem::path& path, uint64_t* bytes = nullptr);

} // namespace wsm::runtime
