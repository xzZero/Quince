#pragma once
// wsmacd's API routes on the ApiRouter. WsmdContext holds what the handlers used as locals of
// wsmd's main; it must outlive the router.
#include "wsm/api_router.hpp"
#include "wsm/app_installer.hpp"
#include "wsm/app_registry.hpp"
#include "wsm/compositor.hpp"
#include "wsm/input_map.hpp"
#include "wsm/job_runner.hpp"
#include "wsm/port_rules.hpp"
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

struct UsbDevice;   // usb_passthrough.hpp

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
    // A guest script fed to "/bin/sh -s" (stdin text, timeout ms, one call per output line); exit
    // code, -1 when the guest is not connected. Empty = run_guest_script over the guest's ssh
    // while the guest is connected. Tests set it.
    std::function<int(const std::string&, DWORD, const std::function<void(const std::string&)>&)> guest_script;
    // P5 Q1: POST /api/quit takes the tray's Quit path (guest shutdown, then exit). Empty = 501.
    std::function<void()> request_quit;
    // P4 V1: qemu-img with these arguments (exit code, output); empty = the bundled qemu-img. Tests set it.
    std::function<int(const std::string&, std::string&)> qemu_img;
    // P4 E3: "git credential <verb>" with this stdin (exit code, stdout); -2 = Git for Windows is
    // not installed. Empty = Git for Windows' git.exe (git_credential.hpp). Tests set it.
    std::function<int(const char*, const std::string&, std::string&)> git_credential;
    // KB-1: gives a saved [keyboard] to the key path and the system-key hook at once. Empty = nothing applied (tests).
    std::function<void(const KeyboardMap&)> apply_keyboard;
    // B-6: gives a saved [input] scrollDirection (true = natural) to the wheel path at once. Empty = nothing applied (tests).
    std::function<void(bool)> apply_scroll;
    // B-5: one HMP command on the running QEMU (manual port rules). Empty = runtime_hmp(runtime). Tests set it.
    Hmp hmp;
    // B-5: whether a rule's host port is free on Windows. Empty = port_rule_free. Tests set it.
    PortProbe port_probe;
    // The USB devices the filter offers (false = USB unavailable). Empty = enumerate_usb(root). Tests set it.
    std::function<bool(std::vector<UsbDevice>&)> usb_devices;
};

void register_wsmd_routes(wsm::http::ApiRouter& router, WsmdContext& ctx);

} // namespace wsm::runtime
