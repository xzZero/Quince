#pragma once
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>

namespace wsm::runtime {
// Select storage before any VM or download exists. Existing data is never moved or deleted.
// free_bytes: of the destination's drive (MoveEnv::free_bytes); empty: std::filesystem::space. Tests inject it.
bool select_runtime_storage(const std::filesystem::path& root,
                            const std::filesystem::path& destination, std::string& error,
                            const std::function<uint64_t(const std::filesystem::path&)>& free_bytes = {});
std::filesystem::path runtime_storage_path(const std::filesystem::path& root);
// p, or its nearest parent that exists (free space of a folder not made yet, L-118).
std::filesystem::path existing_ancestor(std::filesystem::path p);
// Makes link (an existing empty folder or nothing) a symlink to target.
bool make_storage_link(const std::filesystem::path& link, const std::filesystem::path& target);
}
