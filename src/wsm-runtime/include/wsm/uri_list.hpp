#pragma once
#include <string>
#include <string_view>
#include <vector>

namespace wsm::runtime {

// text/uri-list from the compositor (untrusted): only file:// URIs with an empty host or "localhost",
// percent-decoded (a decoded NUL, a bad escape, "?" or "#" drops the item), comments and blank lines
// skipped, at most 64 items, text over 64 KiB gives {}. ".." is kept: open_dropped_files refuses it.
std::vector<std::string> parse_uri_list(std::string_view text);

} // namespace wsm::runtime
