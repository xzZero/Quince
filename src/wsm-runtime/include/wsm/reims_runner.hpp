#pragma once
// Runs one reims-ctl command with a timeout and an optional cancel (TD-04): a hung reims-ctl
// can no longer block setup or wsmacd forever.
#include "wsm/cancel_token.hpp"

#include <chrono>
#include <functional>
#include <string>
#include <string_view>

namespace wsm::runtime {

struct ReimsRun {
    int exit_code = -1;  // -1 unless the process ran to its end
    bool timed_out = false;
    bool cancelled = false;
    bool started = false;
    std::string output;  // stdout and stderr together
};

// Spawns "<exe> <args>" in root with stdin NUL, as a child owned by wsmacd's job, and with
// XDG_DATA_HOME/XDG_CACHE_HOME under root. On timeout or cancel the process is terminated.
// on_output, if set, gets the output so far after each chunk (from a reader thread).
ReimsRun run_reims(const std::string& exe, const std::string& root, const std::string& args,
                   std::chrono::milliseconds timeout, const CancelToken* cancel = nullptr,
                   const std::function<void(const std::string& output_so_far)>& on_output = {});

// By the command's first word: create 6 h (includes the macOS download), start 10 min,
// stop 3 min, anything else 2 min.
std::chrono::milliseconds reims_timeout(std::string_view args);

} // namespace wsm::runtime
