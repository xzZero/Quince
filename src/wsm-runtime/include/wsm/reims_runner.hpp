#pragma once
// Runs one reims-ctl command with a timeout and an optional cancel (TD-04): a hung reims-ctl
// can no longer block setup or wsmacd forever.
#include "wsm/cancel_token.hpp"

#include <chrono>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace wsm::runtime {

struct ReimsRun {
    int exit_code = -1;  // -1 unless the process ran to its end
    bool timed_out = false;
    bool cancelled = false;
    bool started = false;
    bool group_left = false;   // after a timeout or cancel, reims-ctl's group still had processes after 10 min (WSMac L-120)
    std::string output;  // stdout and stderr together
};

// Spawns exe with split_reims_args(args) in root, stdin /dev/null, as a child owned by quinced
// (spawn_owned, its own process group), with XDG_DATA_HOME=<root>/runtime, XDG_CACHE_HOME=<root>/cache and LC_ALL=C
// in its environment only, and without WAYLAND_DISPLAY or DISPLAY. On timeout or cancel its group
// is killed (only reims-ctl itself for `start`: the QEMU it launched stays). on_output, if set, gets
// the output so far after each chunk (on the calling thread).
ReimsRun run_reims(const std::string& exe, const std::string& root, const std::string& args,
                   std::chrono::milliseconds timeout, const CancelToken* cancel = nullptr,
                   const std::function<void(const std::string& output_so_far)>& on_output = {},
                   const std::vector<std::string>& unset_env = {});   // also removed from the child's environment

// By the command's first word: create 6 h (includes the macOS download), start 10 min,
// stop 3 min, anything else 2 min.
std::chrono::milliseconds reims_timeout(std::string_view args);

// reims-ctl's argv from a command line: whitespace separates words, `"` toggles quoting, and
// everything inside quotes is literal (' included). reims_args.cpp never puts a `"` in a path.
std::vector<std::string> split_reims_args(std::string_view args);

} // namespace wsm::runtime
