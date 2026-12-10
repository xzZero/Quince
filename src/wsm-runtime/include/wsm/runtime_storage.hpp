#pragma once
#include <filesystem>
#include <string>

namespace wsm::runtime {
// Select storage before any VM or download exists. Existing data is never moved or deleted.
bool select_runtime_storage(const std::filesystem::path& root,
                            const std::filesystem::path& destination, std::string& error);
std::filesystem::path runtime_storage_path(const std::filesystem::path& root);
// p, or its nearest parent that exists (free space of a folder not made yet, L-118).
std::filesystem::path existing_ancestor(std::filesystem::path p);
// Makes the existing empty folder link a junction (mount point) to target.
bool make_junction(const std::filesystem::path& link, const std::filesystem::path& target);
}
