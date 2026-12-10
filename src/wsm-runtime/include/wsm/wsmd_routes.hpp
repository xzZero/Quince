#pragma once
// wsmacd's API routes on the ApiRouter. WsmdContext holds what the handlers used as locals of
// wsmd's main; it must outlive the router.
#include "wsm/api_router.hpp"
#include "wsm/app_installer.hpp"
#include "wsm/app_registry.hpp"
#include "wsm/compositor.hpp"
#include "wsm/job_runner.hpp"
#include "wsm/provisioner.hpp"
#include "wsm/runtime_host.hpp"
#include "wsm/services.hpp"
#include "wsm/updater.hpp"
#include "wsm/webdav_server.hpp"
#include "wsm/window_streamer.hpp"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

namespace wsm::runtime {

struct WsmdContext {
    const std::string& root;
    const std::string& ui_dir;
    Provisioner& provisioner;
    RuntimeHost& runtime;
    wsm::compositor::RootlessCompositor& compositor;
    wsm::services::ClipboardBridge& clipboard;
    AppRegistry& apps;
    std::mutex& apps_mu;  // lock order: the router's exclusive slot, then apps_mu
    WindowStreamer& streamer;
    AppInstaller& installer;
    Updater& updater;
    WebDavServer& share;
    const std::string& share_off_file;
    const std::string& auto_start_file;
    std::atomic<uint64_t>& foreground_requests;
    std::atomic<int64_t>& cli_keepalive_ms;   // steady-clock ms of the last POST /api/vm/keepalive; 0 = none
    const std::string& interop_token;   // the guest's token for /api/interop/exec only (P2 D1)
    JobRunner& jobs;  // long operations (TD-04)
    std::function<bool(bool)> configure_startup;
    std::function<std::string()> ui_scale_setting;
    std::function<void()> apply_ui_scale;
    std::function<std::vector<uint16_t>()> forwarded_ports;   // P2 E2
    std::function<std::string()> pick_folder;   // /api/setup/storage's picker; empty = the Windows folder dialog (tests set it)
    // A guest command over a new ssh connection (exit code, output); empty = the streamer's
    // guest_exec while the guest is connected, else -1. Tests set it.
    std::function<int(const std::string&, std::string*)> guest_command;
    // Opens a file for the user (Open .wsmacconfig); empty = the Windows default handler. Tests set it.
    std::function<bool(const std::filesystem::path&)> open_file;
};

void register_wsmd_routes(wsm::http::ApiRouter& router, WsmdContext& ctx);

} // namespace wsm::runtime
