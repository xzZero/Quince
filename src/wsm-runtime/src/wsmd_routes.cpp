// wsmacd's API routes, moved from wsmd.cpp's request loop onto the ApiRouter (P1 Task A5).
// Bodies are JSON objects (schema: docs/superpowers/plans/2026-12-06-P1-security.md).
#include "wsm/wsmd_routes.hpp"
#include "wsm/macos_profile.hpp"
#include "wsm/instance_archive.hpp"
#include "wsm/instance_snapshot.hpp"
#include "wsm/keychain.hpp"
#include "wsm/runtime_password.hpp"
#include "wsm/gpu_choice.hpp"
#include "wsm/vm_toml.hpp"
#include "wsm/reims_args.hpp"
#include "wsm/reims_runner.hpp"
#include "wsm/vm_paths.hpp"

#include "wsm/app_installer.hpp"
#include "wsm/app_registry.hpp"
#include "wsm/devtools.hpp"
#include "wsm/diagnostic_output.hpp"
#include "wsm/file_access.hpp"
#include "wsm/host_probe.hpp"
#include "wsm/git_credential.hpp"
#include "wsm/guest_setup.hpp"
#include "wsm/guest_ssh.hpp"
#include "wsm/http_message.hpp"
#include "wsm/interop.hpp"
#include "wsm/log_file.hpp"
#include "wsm/paths.hpp"
#include "wsm/product.hpp"
#include "wsm/qmp_unix.hpp"
#include "wsm/runtime_storage.hpp"
#include "wsm/shell_integration.hpp"
#include "wsm/ssh_port.hpp"
#include "wsm/usb_passthrough.hpp"
#include "wsm/version.hpp"
#include "wsm/share_policy.hpp"
#include "wsm/vm_guest_detect.hpp"
#include "wsm/wsmac_config.hpp"
#include "wsm/resource_change.hpp"
#include "wsm/storage_move.hpp"

#include <winsock2.h>
#include <windows.h>
#include <winioctl.h>
#include <intrin.h>
#include <commdlg.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>
#pragma comment(lib, "shlwapi.lib")
#include <shobjidl.h>

#include <algorithm>
#include <chrono>
#include <cctype>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <mutex>
#include <iterator>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "comdlg32.lib")
// Every handler has the router's (request, body) signature; many use neither.
#pragma warning(disable : 4100)

namespace wsm::runtime {
namespace {

using wsm::http::Handler;
using wsm::http::HttpRequest;
using wsm::http::HttpResponse;
using json = nlohmann::json;
using namespace std::chrono_literals;

constexpr std::chrono::milliseconds kDefault = 10s;
constexpr std::chrono::milliseconds kUsb = 25s;

HttpResponse http_response(int code, const std::string& /*reason*/, const std::string& body,
                           const std::string& content_type = "application/json") {
    return HttpResponse{code, body, content_type, {}};
}

std::string read_file_text(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return {};
    std::ostringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

std::string pick_macos_file_dialog() {
    std::string out;
    // Run GetOpenFileNameW on a dedicated STA thread so it never deadlocks wsmd's MTA thread
    std::thread sta_dlg([&]() {
        HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        wchar_t file_buf[MAX_PATH * 4] = {};
        HWND owner = FindWindowW(wsm::product::kManagerWindowClass, nullptr);
        if (owner) SetForegroundWindow(owner);
        OPENFILENAMEW ofn{};
        ofn.lStructSize = sizeof(ofn);
        ofn.hwndOwner = owner;
        ofn.lpstrFilter = L"macOS Apps & Installers (*.dmg;*.pkg;*.zip;*.gz;*.tgz;*.mpkg)\0*.dmg;*.pkg;*.zip;*.gz;*.tgz;*.mpkg\0All Files (*.*)\0*.*\0";
        ofn.lpstrFile = file_buf;
        ofn.nMaxFile = MAX_PATH * 4;
        ofn.lpstrTitle = L"Select a macOS Application (.dmg, .pkg, .zip)";
        ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
        if (GetOpenFileNameW(&ofn)) {
            int len = WideCharToMultiByte(CP_UTF8, 0, file_buf, -1, nullptr, 0, nullptr, nullptr);
            if (len > 1) {
                out.resize(static_cast<size_t>(len - 1));
                WideCharToMultiByte(CP_UTF8, 0, file_buf, -1, out.data(), len, nullptr, nullptr);
            }
        }
        if (SUCCEEDED(hr)) CoUninitialize();
    });
    sta_dlg.join();
    return out;
}

std::string pick_storage_folder() {
    std::string result;
    std::thread dialog([&] {
        const HRESULT initialized = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        IFileOpenDialog* picker = nullptr;
        if (SUCCEEDED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&picker)))) {
            picker->SetOptions(FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST | FOS_NOCHANGEDIR);
            picker->SetTitle(L"Choose a drive or folder for the macOS runtime");
            if (SUCCEEDED(picker->Show(FindWindowW(wsm::product::kManagerWindowClass, nullptr)))) {
                IShellItem* item = nullptr;
                if (SUCCEEDED(picker->GetResult(&item))) {
                    PWSTR path = nullptr;
                    if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) {
                        const int count = WideCharToMultiByte(CP_UTF8, 0, path, -1, nullptr, 0, nullptr, nullptr);
                        std::vector<char> utf8(count);
                        WideCharToMultiByte(CP_UTF8, 0, path, -1, utf8.data(), count, nullptr, nullptr);
                        result = utf8.data(); CoTaskMemFree(path);
                    }
                    item->Release();
                }
            }
            picker->Release();
        }
        if (SUCCEEDED(initialized)) CoUninitialize();
    });
    dialog.join(); return result;
}

// The app's icon as PNG: the PNG payload stored inside the .ico written at import time.
std::string icon_png_cached(const std::string& root, const wsm::runtime::AppBundleInfo& info) {
    const std::string ico = wsm::runtime::app_icon_file(root, info.id, ".ico");
    if (ico.empty()) return {};
    if (!std::filesystem::exists(ico) && !info.icon_path.empty())
        wsm::runtime::convert_icns_to_ico(info.icon_path, ico);
    std::ifstream f(ico, std::ios::binary);
    if (!f) return {};
    std::string d((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    auto p = d.find("\x89PNG");
    return p == std::string::npos ? std::string{} : d.substr(p);
}

// Collects logs to the actual Desktop (which can be redirected to OneDrive), with fallbacks.
bool export_diagnostics(const std::string& root, std::string& out_path) {
    namespace fs = std::filesystem;
    char user[256] = {}; DWORD n = sizeof(user); GetUserNameA(user, &n);
    char prof[MAX_PATH] = {}; GetEnvironmentVariableA("USERPROFILE", prof, MAX_PATH);
    auto redact = [&](std::string s) {
        for (const std::string& needle : {std::string(prof), std::string(user)}) {
            if (needle.size() < 2) continue;
            for (size_t p; (p = s.find(needle)) != std::string::npos;) s.replace(p, needle.size(), "<redacted>");
        }
        return s;
    };
    auto tail = [](const fs::path& p, size_t max) {
        std::ifstream f(p, std::ios::binary);
        if (!f) return std::string("(missing)\n");
        std::string d((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        return d.size() > max ? d.substr(d.size() - max) : d;
    };
    std::ostringstream r;
    r << "WSMac diagnostic report\n\n";
    r << "Daemon build: " << wsm::kWsmVersion << " / desktop-recovery / paced-input / system-apps (" << __DATE__ << " " << __TIME__ << ")\n";
    MEMORYSTATUSEX ms{}; ms.dwLength = sizeof(ms); GlobalMemoryStatusEx(&ms);
    r << "Host RAM: " << (ms.ullTotalPhys >> 20) << " MiB total, " << (ms.ullAvailPhys >> 20) << " MiB free\n";
    r << "Host commit: " << (ms.ullAvailPageFile >> 20) << " MiB available, " << (ms.ullTotalPageFile >> 20) << " MiB limit\n";
    {
        // CPU vendor/model: AMD hosts and older Intel CPUs boot macOS differently (issue #138
        // had no way to tell which one it was).
        int regs[4]{}; char vendor[13]{}; char brand[49]{};
        __cpuid(regs, 0);
        std::memcpy(vendor, &regs[1], 4); std::memcpy(vendor + 4, &regs[3], 4); std::memcpy(vendor + 8, &regs[2], 4);
        __cpuid(regs, 0x80000000);
        if (static_cast<unsigned>(regs[0]) >= 0x80000004u)
            for (int i = 0; i < 3; ++i) { __cpuid(regs, 0x80000002 + i); std::memcpy(brand + i * 16, regs, 16); }
        SYSTEM_INFO si{}; GetNativeSystemInfo(&si);
        r << "Host CPU: " << vendor << " / " << brand << " / " << si.dwNumberOfProcessors << " logical processors\n";
        const std::string outer_vm = wsm::runtime::windows_vm_product();
        r << "Windows in a virtual machine: " << (outer_vm.empty() ? "no" : outer_vm) << "\n";
        std::error_code qec;
        const fs::path qexe = fs::path(root) / "runtime" / "reims-ctl" / "qemu" / "current" / "bin" / "qemu-system-x86_64.exe";
        const auto qsize = fs::file_size(qexe, qec);
        r << "QEMU: " << (qec ? std::string("(missing)") : std::to_string(qsize) + " bytes") << "\n";
    }
    const auto active = wsm::runtime::active_vm(root);
    fs::path vmdir = active.vm_dir();
    r << "\n== vm.toml ==\n" << tail(vmdir / "vm.toml", 8192);
    r << "\n== runtime log (tail) ==\n" << tail(vmdir / "logs" / "qemu.log", 64 * 1024);
    r << "\n== setup log (tail) ==\n" << tail(fs::path(root) / "logs" / "provision.log", 64 * 1024);
    r << "\n== daemon runtime log (tail) ==\n" << tail(fs::path(root) / "logs" / (active.name + "-qemu.log"), 32 * 1024);
    r << "\n== serial (tail) ==\n" << tail(fs::path(root) / "logs" / (active.name + "-serial.log"), 16 * 1024);
    r << "\n== apps.json ==\n" << tail(active.config_dir() / "apps.json", 32 * 1024);
    char stamp[32]; SYSTEMTIME st; GetLocalTime(&st);
    snprintf(stamp, sizeof(stamp), "%04d%02d%02d-%02d%02d%02d-%03d", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
    std::vector<fs::path> locations;
    PWSTR desktop = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Desktop, 0, nullptr, &desktop)) && desktop) locations.emplace_back(desktop);
    CoTaskMemFree(desktop);
    std::error_code ec;
    const fs::path logs = fs::path(root) / "logs";
    fs::create_directories(logs, ec);
    locations.push_back(logs);
    wchar_t temp[MAX_PATH]{};
    DWORD temp_len = GetTempPathW(MAX_PATH, temp);
    if (temp_len > 0 && temp_len < MAX_PATH) locations.emplace_back(temp);
    const bool saved = wsm::runtime::write_diagnostic_report(locations, std::string("WSMac-diagnostics-") + stamp + ".txt", redact(r.str()), out_path);
    if (saved) {
        for (const char* screen : {"installer-error-screen", "last-installer-screen", "last-account-screen", "last-signin-screen",
                                   "terminal-not-seen", "last-recovery-screen"}) {
            std::vector<uint8_t> bmp;
            if (!wsm::core::ppm_file_to_bmp_bytes((logs / (std::string(screen) + ".ppm")).string(), bmp)) continue;
            fs::path image(out_path); image.replace_extension(std::string(".") + screen + ".bmp");
            std::ofstream output(image, std::ios::binary);
            output.write(reinterpret_cast<const char*>(bmp.data()), static_cast<std::streamsize>(bmp.size()));
            if (output) std::ofstream(out_path, std::ios::app) << "\nSaved setup failure image: " << image.filename().string() << "\n";
        }
    }
    return saved;
}

std::string json_escape_str(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 16);
    for (unsigned char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': break;
            case '\t': out += "\\t"; break;
            default:
                if (c >= 0x20) out.push_back(static_cast<char>(c));
                break;
        }
    }
    return out;
}

// What kind of drive holds the runtime. macOS reads its disk constantly; on a spinning or USB
// disk everything (boot, app launch, even drawing) waits on it, so WSM says so.
struct StorageInfo { std::string bus; bool spinning = false; bool removable = false; };
StorageInfo probe_storage(const std::string& path) {
    StorageInfo out;
    if (path.size() < 2 || path[1] != ':') return out;
    std::string dev = std::string("\\\\.\\") + path.substr(0, 2);
    HANDLE h = CreateFileA(dev.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return out;
    DWORD got = 0;
    STORAGE_PROPERTY_QUERY q{};
    q.PropertyId = StorageDeviceProperty; q.QueryType = PropertyStandardQuery;
    std::vector<uint8_t> buf(1024);
    if (DeviceIoControl(h, IOCTL_STORAGE_QUERY_PROPERTY, &q, sizeof(q), buf.data(), static_cast<DWORD>(buf.size()), &got, nullptr)) {
        auto* d = reinterpret_cast<STORAGE_DEVICE_DESCRIPTOR*>(buf.data());
        out.removable = d->RemovableMedia != 0;
        switch (d->BusType) {
            case BusTypeUsb: out.bus = "usb"; break;
            case BusTypeNvme: out.bus = "nvme"; break;
            case BusTypeSata: case BusTypeAta: out.bus = "sata"; break;
            default: out.bus = "other"; break;
        }
    }
    q.PropertyId = StorageDeviceSeekPenaltyProperty;
    DEVICE_SEEK_PENALTY_DESCRIPTOR sp{};
    if (DeviceIoControl(h, IOCTL_STORAGE_QUERY_PROPERTY, &q, sizeof(q), &sp, sizeof(sp), &got, nullptr))
        out.spinning = sp.IncursSeekPenalty != 0;
    CloseHandle(h);
    return out;
}

// Registry lookup under apps_mu (the installer thread writes the registry too).
bool find_app(WsmdContext& ctx, const std::string& id, AppBundleInfo& info) {
    std::lock_guard<std::mutex> lock(ctx.apps_mu);
    return ctx.apps.find(id, info);
}

// L-319: the library is the selected instance's app list; call after every select.
void follow_instance_apps(WsmdContext& ctx) {
    std::lock_guard<std::mutex> lock(ctx.apps_mu);
    ctx.apps = AppRegistry(instance_apps_file(ctx.runtime.current()));
    ctx.apps.load();
}

// {"qcode":"[a-z0-9_]{1,32}"}; nullopt when the pattern does not match.
std::optional<std::string> qcode_field(const json& j) {
    std::string q = j.at("qcode").get<std::string>();
    if (q.empty() || q.size() > 32) return std::nullopt;
    for (char c : q)
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_')) return std::nullopt;
    return q;
}

// The shares as the API shows them (TD-06, owner's policy of 2026-12-07):
// {"ok":true,"shares":[{"path","mode","name","drive"}],"default":<path>,"drives":["C",...]}.
// "name" is the share's folder in macOS (~/Windows/<name>), "" when it isn't served now.
HttpResponse shares_reply(const WsmdContext& ctx) {
    const std::filesystem::path root(ctx.root);
    const auto entries = load_shares(root);
    const auto served = effective_shares(entries);
    const auto u8 = [](const std::filesystem::path& p) {
        const auto s = p.u8string();
        return std::string(reinterpret_cast<const char*>(s.data()), s.size());
    };
    json list = json::array();
    for (const auto& e : entries) {
        std::string name;
        for (const auto& s : served)
            if (s.root == e.path.lexically_normal() || s.root / "" == e.path.lexically_normal()) name = s.name;
        list.push_back({{"path", u8(e.path)}, {"mode", drive_access_name(e.access)}, {"name", name}, {"drive", is_drive_root(e.path)}, {"warn_write", share_needs_write_warning(e.path)}});
    }
    json drives = json::array();
    for (char letter : present_drive_letters()) drives.push_back(std::string(1, letter));
    return wsm::http::json_response(200, {{"ok", true}, {"shares", list}, {"default", u8(default_share_folder(root))}, {"drives", drives}});
}

// Long operations run as jobs (TD-04): the request answers 202 {"ok":true,"job":<id>} at once,
// and the job's result is the JSON body the route used to return. A job of the same kind that
// is still running is joined instead of started twice.

using JobKind = std::function<std::string(const json&)>;

JobKind fixed_kind(const char* kind) {
    return [kind](const json&) { return std::string(kind); };
}

std::string app_launch_kind(const json& j) { return "app-launch:" + j.at("id").get<std::string>(); }

HttpResponse busy_response() { return wsm::http::json_response(409, {{"ok", false}, {"error", "Busy, try again."}}); }

// serial: the job changes VM, disk or setup state. It never runs beside setup or a serial
// job of another kind (L-106); both checks run inside exclusive routes, so they cannot race.
Handler as_job(WsmdContext& ctx, JobKind kind, Handler work, bool serial = false) {
    return [&ctx, kind = std::move(kind), work = std::move(work), serial](const HttpRequest& req, const json& j) {
        if (serial && ctx.provisioner.busy()) return busy_response();
        const uint64_t id = ctx.jobs.start(kind(j), [work, req, j] {
            const HttpResponse r = work(req, j);
            json body = json::parse(r.body, nullptr, false);
            return body.is_discarded() ? json{{"ok", false}, {"error", "Internal error."}} : body;
        }, serial);
        if (id == 0) return busy_response();
        return wsm::http::json_response(202, {{"ok", true}, {"job", id}});
    };
}

Handler serial_job(WsmdContext& ctx, JobKind kind, Handler work) { return as_job(ctx, std::move(kind), std::move(work), true); }

// Security review DL1: setup stops and starts QEMU itself, past the maintenance marker, so no
// instance job runs while it does (its marker can name another instance than vm: setup's own).
bool setup_busy(WsmdContext& ctx, const VmPaths& vm) {
    std::error_code ec;
    return ctx.provisioner.busy() || std::filesystem::exists(vm.setup_running(), ec);
}

// Security review L3: while a snapshot, restore, clone or export job works on an instance's disk
// (or unregister deletes it), its maintenance marker makes RuntimeHost::ensure_running refuse to
// start it. RuntimeHost writes it under its start lock (DL2). wsmacd removes markers left by a
// crash at its next start.
struct MaintenanceMark {
    wsm::runtime::RuntimeHost& runtime;
    VmPaths vm;
    MaintenanceMark(wsm::runtime::RuntimeHost& rt, const VmPaths& v) : runtime(rt), vm(v) { runtime.set_maintenance(vm, true); }
    ~MaintenanceMark() { runtime.set_maintenance(vm, false); }
    bool ok() const { std::error_code ec; return std::filesystem::exists(vm.maintenance_running(), ec); }
};

// Marks vm and checks again, now under the mark, that it is not running and setup is not running
// (the request's own checks were before the job). An error JSON, or nullopt to go on.
std::optional<json> start_instance_job(WsmdContext& ctx, const VmPaths& vm, const MaintenanceMark& mark) {
    if (!mark.ok()) return json{{"ok", false}, {"error", "WSMac couldn't mark " + vm.name + " as busy."}};
    if (setup_busy(ctx, vm)) return json{{"ok", false}, {"error", "macOS is still being set up."}};
    if (wsm::runtime::running_instance(ctx.root) == vm.name) return json{{"ok", false}, {"error", "Stop " + vm.name + " first."}};
    return std::nullopt;
}

} // namespace

void register_wsmd_routes(wsm::http::ApiRouter& r, WsmdContext& ctx) {
    const Handler index_page = [&ctx](const HttpRequest& req, const json& j) {
        HttpResponse resp;
        std::string html = read_file_text(ctx.ui_dir + "\\index.html");
        resp = html.empty() ? http_response(404, "Not Found", "UI not found", "text/plain")
                            : http_response(200, "OK", html, "text/html; charset=utf-8");
        return resp;
    };
    r.add({"GET", "/", index_page, kDefault, false, true});
    r.add({"GET", "/index.html", index_page, kDefault, false, true});

    const Handler setup_page = [&ctx](const HttpRequest& req, const json& j) {
        HttpResponse resp;
        std::string html = read_file_text(ctx.ui_dir + "\\setup.html");
        resp = html.empty() ? http_response(404, "Not Found", "Setup not found", "text/plain")
                            : http_response(200, "OK", html, "text/html; charset=utf-8");
        return resp;
    };
    r.add({"GET", "/setup", setup_page, kDefault, false, true});
    r.add({"GET", "/setup.html", setup_page, kDefault, false, true});

    const Handler usb = [&ctx](const HttpRequest& req, const json& j) {
        HttpResponse resp;
        const std::string& method = req.method;
        const std::string& path = req.path;
        // These QMP devices last only for the current QEMU process.
        static std::string usb_vm_pid;
        static std::set<std::string> attached_usb;
        std::string pid = read_file_text(ctx.runtime.vm_dir() + "\\qemu.pid");
        if (pid != usb_vm_pid) { attached_usb.clear(); usb_vm_pid = pid; }
        std::vector<wsm::runtime::UsbDevice> devices;
        if (!(ctx.usb_devices ? ctx.usb_devices(devices) : wsm::runtime::enumerate_usb(ctx.root, devices))) {
            resp = http_response(503, "Service Unavailable", "{\"ok\":false,\"error\":\"USB support is unavailable in this runtime.\"}");
        } else if (method == "GET") {
            json list = json::array();
            for (const auto& d : devices)
                list.push_back({{"bus", d.bus}, {"address", d.address}, {"product", d.product}, {"vendor", d.vendor},
                                {"kind", d.kind}, {"port", d.port},
                                {"attached", attached_usb.count(wsm::runtime::usb_device_id(d)) > 0}});
            resp = http_response(200, "OK", json{{"ok", true}, {"devices", list}}.dump());
        } else {
            // Body: {"bus","address","product"[,"vendor"]}; a wrong type is a 400 from the router.
            const long long bus_in = j.at("bus").get<long long>(), address_in = j.at("address").get<long long>(),
                            product_in = j.at("product").get<long long>(), vendor_in = j.value("vendor", 0x05acLL);
            const bool valid = bus_in >= 0 && bus_in <= 255 && address_in >= 0 && address_in <= 255 &&
                               product_in >= 0 && product_in <= 65535 && vendor_in >= 0 && vendor_in <= 65535;
            const unsigned bus = valid ? static_cast<unsigned>(bus_in) : 0, address = valid ? static_cast<unsigned>(address_in) : 0,
                           product = valid ? static_cast<unsigned>(product_in) : 0, vendor = valid ? static_cast<unsigned>(vendor_in) : 0;
            // Only a device the filter lists can be attached (usb_device_kind: never the host's
            // network adapters, hubs, input devices or disks). Its port keys the id, so a device
            // that re-enumerated (new address, same port) is still found attached.
            unsigned found = 0;
            wsm::runtime::UsbDevice target{bus, address, product, vendor, {}, {}};
            for (const auto& d : devices)
                if (d.bus == bus && d.address == address && d.product == product && d.vendor == vendor) { ++found; target = d; }
            const std::string id = wsm::runtime::usb_device_id(target);
            const std::string qid = wsm::runtime::usb_qom_id(target);
            bool attach = path == "/api/usb/attach";
            if (!valid || (found != 1 && attach) || pid.empty() ||
                std::filesystem::exists(ctx.root + "\\runtime\\config\\setup-running") ||
                (attach && attached_usb.count(id)) || (!attach && !attached_usb.count(id))) {
                resp = http_response(400, "Bad Request", "{\"ok\":false,\"error\":\"Device unavailable. Refresh the list and start macOS.\"}");
            } else {
                const std::string command = attach ? wsm::runtime::usb_host_add_command(target) :
                    "{\"execute\":\"device_del\",\"arguments\":{\"id\":\"" + qid + "\"}}";
                std::string result;
                wsm::core::QmpUnixClient qmp(ctx.runtime.qmp_socket());
                // No retry by vendor and product only (security review FI2): QEMU would then take
                // any device of that model, on any port, for as long as it runs.
                bool ok = qmp.execute(command, result, 10000) && result.find("\"return\"") != std::string::npos;
                if (!ok) std::cerr << "[wsmd] USB " << (attach ? "attach" : "detach") << " failed: " << result << "\n";
                if (ok) { if (attach) attached_usb.insert(id); else attached_usb.erase(id); }
                resp = http_response(ok ? 200 : 409, ok ? "OK" : "Conflict", ok ? "{\"ok\":true}" :
                    "{\"ok\":false,\"error\":\"Could not connect the device. It may need a compatible WinUSB driver or be in use by Windows.\"}");
            }
        }
        return resp;
    };
    r.add({"GET", "/api/usb/devices", usb, kDefault, true, false});
    r.add({"POST", "/api/usb/attach", usb, kUsb, true, false});
    r.add({"POST", "/api/usb/detach", usb, kUsb, true, false});

    r.add({"GET", "/api/setup/plan", [&ctx](const HttpRequest& req, const json& j) {
        HttpResponse resp;
        auto p = ctx.provisioner.plan();
        const auto storage_utf8 = wsm::runtime::runtime_storage_path(ctx.root).u8string();
        std::ostringstream o;
        o << "{\"reuse_installer\":" << (p.reuse_installer ? "true" : "false")
          << ",\"whpx_ready\":" << (p.whpx_ready ? "true" : "false")
          << ",\"whpx_problem\":\"" << json_escape_str(p.whpx_problem) << "\""
          << ",\"emulated\":" << (p.emulated ? "true" : "false")
          << ",\"macos_name\":\"" << json_escape_str(p.macos_name) << "\""
          << ",\"download_bytes\":" << p.download_bytes
          << ",\"disk_needed_bytes\":" << p.disk_needed_bytes
          << ",\"free_bytes\":" << p.free_bytes
          << ",\"drive\":\"" << json_escape_str(p.drive) << "\""
          << ",\"drive_kind\":\"" << p.drive_kind << "\""
          << ",\"fast_drive\":\"" << json_escape_str(p.fast_drive) << "\""
          << ",\"fast_drive_kind\":\"" << p.fast_drive_kind << "\""
          << ",\"fast_drive_free\":" << p.fast_drive_free
          << ",\"storage_path\":\"" << json_escape_str(std::string(reinterpret_cast<const char*>(storage_utf8.data()), storage_utf8.size())) << "\""
          << ",\"socket_path_ok\":" << (p.socket_path_ok ? "true" : "false")
          << ",\"socket_problem\":\"" << json_escape_str(p.socket_problem) << "\""
          << ",\"minutes\":" << p.minutes << "}";
        resp = http_response(200, "OK", o.str());
        return resp;
    }, kDefault, true, false});

    // Serial (TD-51): setup and VM jobs wait for the picker; a begin while it is open gets 409,
    // never a setup that the storage change then breaks.
    r.add({"POST", "/api/setup/storage", serial_job(ctx, fixed_kind("storage-dialog"), [&ctx](const HttpRequest& req, const json& j) {
        HttpResponse resp;
        std::string error;
        if (ctx.provisioner.busy() || ctx.runtime.status().pid || std::filesystem::exists(ctx.root + "\\runtime\\config\\setup-running")) {
            error = "Stop setup before changing its storage location.";
        } else {
            const auto selected = ctx.pick_folder ? ctx.pick_folder() : pick_storage_folder();
            if (selected.empty()) {
                resp = http_response(200, "OK", "{\"ok\":false,\"cancelled\":true}");
            } else if (wsm::runtime::select_runtime_storage(ctx.root, std::filesystem::u8path(selected) / "WSMac-Runtime", error)) {
                resp = http_response(200, "OK", "{\"ok\":true}");
            }
        }
        if (!error.empty()) resp = http_response(409, "Conflict", "{\"ok\":false,\"error\":\"" + json_escape_str(error) + "\"}");
        return resp;
    }), kDefault, true, false});

    r.add({"GET", "/api/setup/progress", [&ctx](const HttpRequest& req, const json& j) {
        HttpResponse resp;
        resp = http_response(200, "OK", ctx.provisioner.to_json());
        return resp;
    }, kDefault, false, false});

    r.add({"POST", "/api/setup/begin", [&ctx](const HttpRequest& req, const json& j) {
        HttpResponse resp;
        if (ctx.jobs.serial_busy()) return busy_response();   // never beside a VM job (L-106)
        if (const auto why = wsm::runtime::move_block_reason(std::filesystem::path(ctx.root)); !why.empty())
            return wsm::http::json_response(409, json{{"ok", false}, {"error", why}});
        if (ctx.runtime.reims_ctl_state() == "missing")   // TD-07: checked at wsmacd startup
            return http_response(503, "Service Unavailable", "{\"ok\":false,\"error\":\"WSMac's reims-ctl is missing or broken. Repair the WSMac installation.\"}");
        const auto bad = [](const std::string& why) {
            return http_response(400, "Bad Request", json{{"ok", false}, {"error", why}}.dump());
        };
        const auto it = j.find("license_accepted");
        wsm::runtime::SetupRequest sr;
        sr.license_accepted = it != j.end() && it->is_boolean() && it->get<bool>();
        // P3 H1: optional instance, macOS version and licence source; anything else is refused.
        const auto text = [&j](const char* key, std::string fallback) -> std::optional<std::string> {
            const auto f = j.find(key);
            if (f == j.end()) return fallback;
            if (!f->is_string()) return std::nullopt;
            return f->get<std::string>();
        };
        const auto instance = text("instance", wsm::runtime::default_instance(ctx.root));
        const auto macos = text("macos", "tahoe");
        const auto via = text("via", "setup wizard");
        if (!instance || !wsm::runtime::valid_instance_name(*instance)) return bad("Invalid instance name.");
        // P3 V2: "allow_unsupported" (wsmac --install --allow-unsupported) installs a known version
        // that is not supported yet, for its T2 run; an unknown one stays refused.
        const auto allow = j.find("allow_unsupported");
        if (allow != j.end() && !allow->is_boolean()) return bad("allow_unsupported must be true or false.");
        sr.allow_unsupported = allow != j.end() && allow->get<bool>();
        const auto* profile = macos ? wsm::runtime::macos_profile(*macos) : nullptr;
        if (!profile || (!profile->supported && !sr.allow_unsupported))
            return bad("Unknown or unsupported macOS version: " + macos.value_or("") + ".");
        if (!via || (*via != "setup wizard" && *via != "wsmac --install --accept-license")) return bad("Unknown licence source.");
        sr.instance = *instance; sr.macos = *macos; sr.accepted_via = *via;
        if (!sr.license_accepted) return bad("Apple's license must be accepted before macOS can be installed.");
        // One macOS at a time: setting up another instance while one runs touches nothing.
        if (const auto running = wsm::runtime::running_instance(ctx.root); running && *running != sr.instance)
            return http_response(409, "Conflict", json{{"ok", false}, {"error", wsm::runtime::one_vm_message(*running)}}.dump());
        const auto vm = *wsm::runtime::vm_paths(ctx.root, sr.instance);
        std::string err;
        if (!ctx.runtime.select(vm, err) || !ctx.provisioner.select(vm, err))
            return http_response(409, "Conflict", json{{"ok", false}, {"error", err}}.dump());
        follow_instance_apps(ctx);
        if (ctx.provisioner.begin(sr, err)) resp = http_response(200, "OK", "{\"ok\":true}");
        else resp = bad(err);
        return resp;
    }, kDefault, true, false});

    r.add({"POST", "/api/setup/repair", [&ctx](const HttpRequest& req, const json& j) {
        HttpResponse resp;
        if (ctx.jobs.serial_busy()) return busy_response();
        // Re-runs macOS's first-boot setup for WSM (account, key, auto-login, sudo) on an
        // installed runtime. Body: {"vm","ssh_port"}, both optional (default: the selected instance, 2322);
        // another VM is for testing the step on a copy. Progress: GET /api/setup/progress.
        const std::string vm_name = j.value("vm", ctx.runtime.current().name);
        const long long port_in = j.value("ssh_port", static_cast<long long>(wsm::product::kSshDefaultPort));
        if (port_in < 1 || port_in > 65535) return http_response(400, "Bad Request", "{\"ok\":false,\"error\":\"Bad SSH port.\"}");
        const int port = static_cast<int>(port_in);
        const bool safe = wsm::runtime::valid_instance_name(vm_name);   // also a test copy's name
        std::string err = safe ? "" : "Bad runtime name.";
        if (safe && ctx.provisioner.repair_first_boot(vm_name, port, err)) resp = http_response(200, "OK", "{\"ok\":true}");
        else resp = http_response(400, "Bad Request", "{\"ok\":false,\"error\":\"" + json_escape_str(err) + "\"}");
        return resp;
    }, kDefault, true, false});

    // Not exclusive: a cancel must get through while setup or a long request holds the slot.
    r.add({"POST", "/api/setup/cancel", [&ctx](const HttpRequest& req, const json& j) {
        std::string err;
        if (ctx.provisioner.cancel(err)) return http_response(200, "OK", "{\"ok\":true}");
        return wsm::http::json_response(409, {{"ok", false}, {"error", err}});
    }, kDefault, false, false, false, true});

    r.add({"GET", "/ui/*", [&ctx](const HttpRequest& req, const json& j) {
        HttpResponse resp;
        // Any file of the UI folder (styles, scripts, images), typed by extension. The decoded
        // name stays inside the UI folder, also after following links (TD-47).
        const auto decoded = wsm::http::url_decode(std::string_view(req.path).substr(4));
        if (!decoded || decoded->empty() || decoded->find("..") != std::string::npos ||
            decoded->find('\\') != std::string::npos || decoded->find(':') != std::string::npos || decoded->front() == '/')
            return http_response(404, "Not Found", "", "text/plain");
        const std::string& name = *decoded;
        std::error_code ec;
        const auto base = std::filesystem::canonical(ctx.ui_dir, ec);
        const auto file = ec ? std::filesystem::path() : std::filesystem::canonical(
            std::filesystem::path(ctx.ui_dir) / std::filesystem::path(std::u8string(name.begin(), name.end())), ec);
        const auto rel = file.lexically_relative(base);
        if (ec || rel.empty() || *rel.begin() == ".." || !std::filesystem::is_regular_file(file, ec))
            return http_response(404, "Not Found", "", "text/plain");
        std::ifstream f(file, std::ios::binary);
        std::string data((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        const size_t dot = name.rfind('.');
        const std::string ext = dot == std::string::npos ? std::string() : name.substr(dot);
        const char* ct = ext == ".css" ? "text/css; charset=utf-8"
                       : ext == ".js" ? "application/javascript; charset=utf-8"
                       : ext == ".png" ? "image/png"
                       : ext == ".svg" ? "image/svg+xml"
                       : ext == ".webp" ? "image/webp" : "application/octet-stream";
        resp = http_response(200, "OK", data, ct);
        return resp;
    }, kDefault, false, true});

    r.add({"GET", "/api/apps/icon", [&ctx](const HttpRequest& req, const json& j) {
        HttpResponse resp;
        const auto decoded_id = wsm::http::query_param(req.query, "id");
        if (!decoded_id) { resp = http_response(400, "Bad Request", "{\"ok\":false,\"error\":\"Invalid id.\"}"); }
        else {
        const std::string& id = *decoded_id;
        wsm::runtime::AppBundleInfo info;
        std::string png;
        bool known = false;
        if (!id.empty()) { std::lock_guard<std::mutex> lock(ctx.apps_mu); known = ctx.apps.find(id, info); }
        if (known) png = icon_png_cached(ctx.root, info);
        // Apps that ship with macOS have icons before they are added (#141).
        bool safe_id = !id.empty() && id.size() < 200;
        for (char c : id) safe_id &= std::isalnum(static_cast<unsigned char>(c)) || c == '.' || c == '-' || c == '_';
        if (png.empty() && safe_id) png = read_file_text(ctx.root + "\\runtime\\apps\\icons\\system\\" + id + ".png");
        resp = png.empty() ? http_response(404, "Not Found", "", "text/plain")
                           : http_response(200, "OK", png, "image/png");
        }
        return resp;
    }, kDefault, false, false});

    // The report saved last (UTF-8), for Show in folder (P6 U4): the client never sends a path.
    struct LastReport { std::mutex mu; std::string path; };
    const auto last_report = std::make_shared<LastReport>();
    r.add({"POST", "/api/diagnostics/export", as_job(ctx, fixed_kind("diagnostics"), [&ctx, last_report](const HttpRequest& req, const json& j) {
        HttpResponse resp;
        std::string out;
        bool ok = export_diagnostics(ctx.root, out);
        if (ok) { std::lock_guard<std::mutex> lk(last_report->mu); last_report->path = out; }
        resp = http_response(200, "OK", std::string("{\"ok\":") + (ok ? "true" : "false") +
                             ",\"path\":\"" + json_escape_str(out) + "\"}");
        return resp;
    }), kDefault, true, false});

    r.add({"POST", "/api/diagnostics/show", [last_report](const HttpRequest&, const json&) {
        std::string saved;
        { std::lock_guard<std::mutex> lk(last_report->mu); saved = last_report->path; }
        std::error_code ec;
        const auto file = std::filesystem::u8path(saved);
        if (saved.empty() || !std::filesystem::is_regular_file(file, ec))
            return wsm::http::json_response(404, {{"ok", false}, {"error", "Save a diagnostic report first."}});
        // Explorer opens the folder with the file selected; no command line reaches explorer.exe.
        const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        PIDLIST_ABSOLUTE item = ILCreateFromPathW(file.c_str());
        const bool shown = item && SUCCEEDED(SHOpenFolderAndSelectItems(item, 0, nullptr, 0));
        if (item) ILFree(item);
        if (SUCCEEDED(com)) CoUninitialize();
        if (!shown) return wsm::http::json_response(500, {{"ok", false}, {"error", "Windows could not open the folder."}});
        return wsm::http::json_response(200, {{"ok", true}});
    }, kDefault, true, false});

    r.add({"GET", "/api/health", [&ctx](const HttpRequest& req, const json& j) {
        HttpResponse resp;
        resp = http_response(200, "OK", std::string("{\"status\":\"ok\",\"version\":\"") + wsm::kWsmVersion + "\",\"service\":\"wsmd\",\"reims_ctl\":\"" + ctx.runtime.reims_ctl_state() + "\"}");
        return resp;
    }, kDefault, false, false, false, true});

    r.add({"GET", "/api/share", [&ctx](const HttpRequest& req, const json& j) {
        HttpResponse resp;
        resp = http_response(200, "OK", std::string("{\"enabled\":") + (ctx.share.enabled() ? "true" : "false") +
                             ",\"mac_path\":\"~/Windows\"}");
        return resp;
    }, kDefault, true, false});

    // Shared folders and drives (TD-06, owner's policy of 2026-12-07). POST replaces the list:
    // {"shares":[{"path":"H:\\WSMac-share","mode":"rw"},{"path":"C:\\","mode":"ro"}]}. Each path is
    // an existing local folder or drive root; a whole drive is only ever shared this way.
    r.add({"GET", "/api/shares", [&ctx](const HttpRequest& req, const json& j) { return shares_reply(ctx); }, kDefault, false, false});

    r.add({"POST", "/api/shares", [&ctx](const HttpRequest& req, const json& j) {
        const auto bad = [](const char* why) { return wsm::http::json_response(400, {{"ok", false}, {"error", why}}); };
        const auto list = j.find("shares");
        if (list == j.end() || !list->is_array() || list->size() > 32) return bad("Expected a list of shares.");
        std::vector<ShareEntry> entries;
        for (const auto& s : *list) {
            DriveAccess a = DriveAccess::Off;
            if (!s.is_object() || !s.contains("path") || !s["path"].is_string() || !s.contains("mode") || !s["mode"].is_string() ||
                !parse_drive_access(s["mode"].get<std::string>(), a))
                return bad("Invalid share.");
            const std::string text = s["path"].get<std::string>();
            const std::filesystem::path p(std::u8string(reinterpret_cast<const char8_t*>(text.data()), text.size()));
            std::error_code ec;
            if (!valid_share_path(p) || !std::filesystem::is_directory(p, ec)) return bad("Choose an existing folder or drive on this PC.");
            entries.push_back({p, a});
        }
        std::string err;
        if (!save_shares(std::filesystem::path(ctx.root), entries, err)) return wsm::http::json_response(500, {{"ok", false}, {"error", err}});
        ctx.streamer.set_share(ctx.share.guest_url(), ctx.share.enabled());   // remount: links and C2 table follow
        return shares_reply(ctx);
    }, kDefault, true, false});

    // Adds a folder the user picks: read-write, but read-only on the Windows drive, in the user
    // folder or as a whole drive until they change it (default_share_access).
    r.add({"POST", "/api/shares/add-folder", as_job(ctx, fixed_kind("share-folder-dialog"), [&ctx](const HttpRequest& req, const json& j) {
        const auto picked = pick_storage_folder();
        if (picked.empty()) return wsm::http::json_response(200, {{"ok", false}, {"cancelled", true}});
        const std::filesystem::path p(std::u8string(reinterpret_cast<const char8_t*>(picked.data()), picked.size()));
        const std::filesystem::path root(ctx.root);
        auto entries = load_shares(root);
        if (std::none_of(entries.begin(), entries.end(), [&](const ShareEntry& e) { return e.path == p; }))
            entries.push_back({p, default_share_access(p)});
        std::string err;
        if (!valid_share_path(p) || !save_shares(root, entries, err))
            return wsm::http::json_response(200, {{"ok", false}, {"error", err.empty() ? "Choose a folder on this PC." : err}});
        ctx.streamer.set_share(ctx.share.guest_url(), ctx.share.enabled());   // remount: links and C2 table follow
        return shares_reply(ctx);
    }), kDefault, true, false});

    r.add({"POST", "/api/share", [&ctx](const HttpRequest& req, const json& j) {
        HttpResponse resp;
        // Body {"enabled":bool}: the Windows drives in Mac apps.
        const bool on = j.at("enabled").get<bool>();
        std::error_code rec;
        if (on) std::filesystem::remove(ctx.share_off_file, rec);
        else std::ofstream(ctx.share_off_file) << "off\n";
        ctx.share.set_enabled(on);
        ctx.streamer.set_share(ctx.share.guest_url(), on);
        resp = http_response(200, "OK", std::string("{\"ok\":true,\"enabled\":") + (on ? "true" : "false") + "}");
        return resp;
    }, kDefault, true, false});

    r.add({"GET", "/api/system/storage", [&ctx](const HttpRequest& req, const json& j) {
        HttpResponse resp;
        // Follow links: the runtime's disk may live on another drive than WSM itself.
        std::string where = ctx.root;
        HANDLE fh = CreateFileA((ctx.runtime.vm_dir() + "\\disk.qcow2").c_str(), 0,
                                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
        if (fh != INVALID_HANDLE_VALUE) {
            char fin[MAX_PATH * 2] = {};
            DWORD fl = GetFinalPathNameByHandleA(fh, fin, sizeof(fin), FILE_NAME_NORMALIZED);
            if (fl > 6 && fl < sizeof(fin)) where = std::string(fin).substr(std::string(fin).rfind("\\\\?\\", 0) == 0 ? 4 : 0);
            CloseHandle(fh);
        }
        auto st = probe_storage(where);
        bool slow = st.spinning;   // a USB SSD is fine; a spinning disk is what hurts
        resp = http_response(200, "OK", "{\"drive\":\"" + json_escape_str(where.substr(0, 2)) + "\",\"bus\":\"" + st.bus +
                             "\",\"spinning\":" + (st.spinning ? "true" : "false") + ",\"slow\":" + (slow ? "true" : "false") + "}");
        return resp;
    }, kDefault, true, false});

    r.add({"GET", "/api/system", [&ctx](const HttpRequest& req, const json& j) {
        HttpResponse resp;
        auto rep = wsm::core::probe_host_system(ctx.root);
        resp = http_response(200, "OK", wsm::core::host_report_to_json(rep));
        return resp;
    }, kDefault, true, false});

    // P3 L1: instances are the VMs in WSMac's reims-ctl registry; the default one is named in
    // runtime\config\default-instance.
    r.add({"GET", "/api/instances", [&ctx](const HttpRequest& req, const json& j) {
        const auto failed = http_response(500, "Internal Server Error",
                                          json{{"ok", false}, {"error", "WSMac couldn't list the macOS instances."}}.dump());
        std::string out;
        if (!ctx.runtime.list_vms(out)) return failed;
        const auto at = out.find('[');   // reims-ctl may print notes before its JSON
        const json list = at == std::string::npos ? json() : json::parse(out.substr(at), nullptr, false);
        if (!list.is_array()) return failed;
        json items = json::array();
        for (const auto& v : list) {
            if (!v.is_object() || !v.contains("name") || !v["name"].is_string()) continue;
            const auto vm = wsm::runtime::vm_paths(ctx.root, v["name"].get<std::string>());
            if (!vm) continue;   // not a name WSMac gives
            const std::string macos = wsm::runtime::instance_macos(*vm);   // recorded by setup or import (H1, L-320)
            const std::string state = v.contains("state") && v["state"].is_string() ? v["state"].get<std::string>() : "broken";
            const auto* profile = wsm::runtime::macos_profile(macos);   // P6 U2: name and major version for the Manager
            items.push_back({{"name", vm->name}, {"state", state}, {"macos", macos},
                             {"macos_name", wsm::runtime::instance_macos_name(*vm)}, {"macos_version", profile ? profile->major : 0},
                             {"ready", std::filesystem::exists(vm->ready_marker())}});
        }
        return http_response(200, "OK", json{{"default", wsm::runtime::default_instance(ctx.root)}, {"instances", items}}.dump());
    }, kDefault, false, false});

    r.add({"POST", "/api/instances/default", [&ctx](const HttpRequest& req, const json& j) {
        if (ctx.jobs.serial_busy()) return busy_response();
        const auto f = j.find("name");
        if (f == j.end() || !f->is_string() || !wsm::runtime::valid_instance_name(f->get<std::string>()))
            return http_response(400, "Bad Request", json{{"ok", false}, {"error", "Invalid instance name."}}.dump());
        const std::string name = f->get<std::string>();
        std::string out;
        const auto at = ctx.runtime.list_vms(out) ? out.find('[') : std::string::npos;
        const json list = at == std::string::npos ? json() : json::parse(out.substr(at), nullptr, false);
        bool known = false;
        if (list.is_array())
            for (const auto& v : list) known = known || (v.is_object() && v.value("name", "") == name);
        if (!known) return http_response(404, "Not Found", json{{"ok", false}, {"error", "No instance named " + name + "."}}.dump());
        // The active instance changes with the default: only while no macOS runs.
        if (const auto running = wsm::runtime::running_instance(ctx.root))
            return http_response(409, "Conflict", json{{"ok", false}, {"error", wsm::runtime::one_vm_message(*running)}}.dump());
        const auto vm = *wsm::runtime::vm_paths(ctx.root, name);
        std::string err;
        if (!ctx.runtime.select(vm, err) || !ctx.provisioner.select(vm, err))
            return http_response(409, "Conflict", json{{"ok", false}, {"error", err}}.dump());
        const bool saved = wsm::runtime::set_default_instance(ctx.root, name, err);
        follow_instance_apps(ctx);   // selected either way; after the default file, for the move of the global list
        if (!saved) return http_response(500, "Internal Server Error", json{{"ok", false}, {"error", err}}.dump());
        return http_response(200, "OK", "{\"ok\":true}");
    }, kDefault, true, false});

    // P3 L2: unregister, export and import instances. Checks that can fail at once answer at once;
    // the long work runs as a serial job of kind "instance".
    struct Known { bool listed = false; size_t count = 0; };
    const auto known = [&ctx](const std::string& name) {
        Known k;
        std::string out;
        const auto at = ctx.runtime.list_vms(out) ? out.find('[') : std::string::npos;
        const json list = at == std::string::npos ? json() : json::parse(out.substr(at), nullptr, false);
        if (list.is_array())
            for (const auto& v : list) {
                if (!v.is_object()) continue;
                ++k.count;
                k.listed = k.listed || v.value("name", "") == name;
            }
        return k;
    };
    // M1: a storage move in progress (or a damaged record of one) holds every instance, disk,
    // resource and GPU change, as it holds starts.
    const auto move_wait = [&ctx]() -> std::optional<HttpResponse> {
        const auto why = wsm::runtime::move_block_reason(std::filesystem::path(ctx.root));
        if (why.empty()) return std::nullopt;
        return wsm::http::json_response(409, json{{"ok", false}, {"error", why}});
    };
    const auto fail_with = [](int status, const char* reason, const std::string& why) {
        return http_response(status, reason, json{{"ok", false}, {"error", why}}.dump());
    };
    const auto name_of = [](const json& j) -> std::optional<std::string> {
        const auto f = j.find("name");
        if (f == j.end() || !f->is_string() || !wsm::runtime::valid_instance_name(f->get<std::string>())) return std::nullopt;
        return f->get<std::string>();
    };
    const auto path_of = [](const json& j, const char* key) -> std::optional<std::filesystem::path> {
        const auto f = j.find(key);
        if (f == j.end() || !f->is_string() || f->get<std::string>().empty()) return std::nullopt;
        const std::filesystem::path p = std::filesystem::u8path(f->get<std::string>());
        if (!p.is_absolute()) return std::nullopt;
        return p;
    };
    // reims-ctl's registry: REIMS_CTL_CONFIG_DIR (wsmacd sets it for new installs), else its defaults.
    const auto registry_file = [] {
        char buf[MAX_PATH]{};
        DWORD n = GetEnvironmentVariableA("REIMS_CTL_CONFIG_DIR", buf, MAX_PATH);
        if (n > 0 && n < MAX_PATH) return std::filesystem::path(std::string(buf, n)) / "vms.toml";
        n = GetEnvironmentVariableA("XDG_CONFIG_HOME", buf, MAX_PATH);
        if (n > 0 && n < MAX_PATH && std::filesystem::path(std::string(buf, n)).is_absolute())
            return std::filesystem::path(std::string(buf, n)) / "reims-ctl" / "vms.toml";
        n = GetEnvironmentVariableA("USERPROFILE", buf, MAX_PATH);
        return std::filesystem::path(std::string(buf, n < MAX_PATH ? n : 0)) / ".config" / "reims-ctl" / "vms.toml";
    };
    // Appends the [[vm]] table, then reims-ctl must list it; otherwise the registry gets its old bytes back.
    const auto register_checked = [&ctx, known, registry_file](const std::string& name, const std::filesystem::path& dir) {
        const auto reg = registry_file();
        std::string before;
        { std::ifstream f(reg, std::ios::binary); before.assign(std::istreambuf_iterator<char>(f), {}); }
        std::string err;
        if (!wsm::runtime::register_vm(reg, name, dir, err)) return json{{"ok", false}, {"error", err}};
        if (!known(name).listed) {
            std::ofstream(reg, std::ios::binary | std::ios::trunc) << before;
            return json{{"ok", false}, {"error", "reims-ctl didn't accept the imported instance."}};
        }
        return json{{"ok", true}, {"hint", "Run \"wsmac --repair " + name + "\" to set up its macOS account for WSMac."}};
    };

    r.add({"POST", "/api/instances/unregister",
           [&ctx, known, fail_with, name_of, move_wait, job = serial_job(ctx, fixed_kind("instance"), [&ctx](const HttpRequest& req, const json& j) {
               const std::string name = j.at("name").get<std::string>();
               const auto vm = *wsm::runtime::vm_paths(ctx.root, name);
               const MaintenanceMark mark(ctx.runtime, vm);   // security review DI2
               if (auto refused = start_instance_job(ctx, vm, mark)) return wsm::http::json_response(200, *refused);
               std::string out;
               // reims-ctl deletes the VM folder (only one holding vm.toml); never our own recursive delete of it.
               // An instance registered in place keeps its folder: it is the user's (security review L4).
               if (ctx.runtime.reims_command(wsm::runtime::unregister_args(vm), &out) != 0)
                   return wsm::http::json_response(200, json{{"ok", false}, {"error", "reims-ctl couldn't delete " + name + "."}});
               std::error_code ec;
               std::filesystem::remove(wsm::runtime::in_place_mark(vm), ec);
               if (!vm.is_default()) std::filesystem::remove_all(vm.config_dir(), ec);   // WSMac's own per-instance folder
               if (wsm::runtime::default_instance(ctx.root) == name) {   // the last instance (checked before): back to setup
                   std::filesystem::remove(vm.ready_marker(), ec);
                   std::filesystem::remove(std::filesystem::path(ctx.root) / "runtime" / "config" / "default-instance", ec);
               }
               std::string err;
               if (ctx.runtime.current().name == name) {
                   const auto def = *wsm::runtime::vm_paths(ctx.root, wsm::runtime::default_instance(ctx.root));
                   ctx.runtime.select(def, err);
                   ctx.provisioner.select(def, err);
                   follow_instance_apps(ctx);
               }
               return wsm::http::json_response(200, json{{"ok", true}});
           })](const HttpRequest& req, const json& j) {
        if (ctx.jobs.serial_busy()) return busy_response();
        if (auto w = move_wait()) return *w;
        const auto name = name_of(j);
        if (!name) return fail_with(400, "Bad Request", "Invalid instance name.");
        const Known k = known(*name);
        if (!k.listed) return fail_with(404, "Not Found", "No instance named " + *name + ".");
        if (wsm::runtime::running_instance(ctx.root) == name) return fail_with(409, "Conflict", "Stop " + *name + " first.");
        if (setup_busy(ctx, *wsm::runtime::vm_paths(ctx.root, *name))) return fail_with(409, "Conflict", "macOS is still being set up.");
        const bool is_default = wsm::runtime::default_instance(ctx.root) == *name;
        if (is_default && k.count > 1) return fail_with(409, "Conflict", "Set another default first.");
        return job(req, j);
    }, kDefault, true, false});

    r.add({"POST", "/api/instances/export",
           [&ctx, known, fail_with, name_of, path_of, job = serial_job(ctx, fixed_kind("instance"), [&ctx](const HttpRequest& req, const json& j) {
               const auto vm = *wsm::runtime::vm_paths(ctx.root, j.at("name").get<std::string>());
               const MaintenanceMark mark(ctx.runtime, vm);   // security review DI2: the disk is read for hours
               if (auto refused = start_instance_job(ctx, vm, mark)) return wsm::http::json_response(200, *refused);
               const auto file = std::filesystem::u8path(j.at("file").get<std::string>());
               const std::string qemu_img = ctx.root + "\\runtime\\reims-ctl\\qemu\\current\\bin\\qemu-img.exe";
               const wsm::runtime::Compact compact = [&qemu_img, &ctx](const std::filesystem::path& src, const std::filesystem::path& dst, std::string& err) {
                   const auto run = wsm::runtime::run_reims(qemu_img, ctx.root, "convert -c -O qcow2 \"" + src.string() + "\" \"" + dst.string() + "\"",
                                                            std::chrono::hours(6));
                   if (run.started && !run.timed_out && run.exit_code == 0) return true;
                   err = "qemu-img couldn't compact the disk: " + run.output;
                   return false;
               };
               const std::string macos = wsm::runtime::instance_macos(vm);   // "unknown" travels as such (L-320)
               std::string err;
               if (!wsm::runtime::export_instance(vm, macos, file, compact, err)) return wsm::http::json_response(200, json{{"ok", false}, {"error", err}});
               return wsm::http::json_response(200, json{{"ok", true}, {"file", file.string()}});
           })](const HttpRequest& req, const json& j) {
        if (ctx.jobs.serial_busy()) return busy_response();
        const auto name = name_of(j);
        const auto file = path_of(j, "file");
        if (!name || !file) return fail_with(400, "Bad Request", "Give an instance name and the full path of a .tar file.");
        if (file->extension() != ".tar") return fail_with(400, "Bad Request", "The export file must end in .tar.");
        std::error_code ec;
        if (!std::filesystem::is_directory(file->parent_path(), ec)) return fail_with(400, "Bad Request", "The export folder doesn't exist.");
        if (std::filesystem::exists(*file, ec)) return fail_with(409, "Conflict", "The file already exists.");
        if (!known(*name).listed) return fail_with(404, "Not Found", "No instance named " + *name + ".");
        if (wsm::runtime::running_instance(ctx.root) == name) return fail_with(409, "Conflict", "Stop " + *name + " first.");
        if (setup_busy(ctx, *wsm::runtime::vm_paths(ctx.root, *name))) return fail_with(409, "Conflict", "macOS is still being set up.");
        return job(req, j);
    }, kDefault, true, false});

    // Import of a tar (into the instance's folder or "dir"), or in place: "dir" already holds the VM.
    const auto import_route = [&ctx, known, fail_with, name_of, path_of, register_checked, move_wait](bool in_place) {
        return [&ctx, known, fail_with, name_of, path_of, in_place, move_wait,
                job = serial_job(ctx, fixed_kind("instance"), [&ctx, in_place, path_of, register_checked](const HttpRequest& req, const json& j) {
                    const std::string name = j.at("name").get<std::string>();
                    const auto dir = path_of(j, "dir").value_or(wsm::runtime::vm_paths(ctx.root, name)->vm_dir());
                    std::string err;
                    const std::string qemu_img = ctx.root + "\\runtime\\reims-ctl\\qemu\\current\\bin\\qemu-img.exe";
                    const wsm::runtime::ImageInfo info = [&qemu_img, &ctx](const std::filesystem::path& image, std::string& out, std::string& e) {
                        const auto run = wsm::runtime::run_reims(qemu_img, ctx.root, "info --output=json \"" + image.string() + "\"",
                                                                 std::chrono::minutes(2));
                        if (run.started && !run.timed_out && run.exit_code == 0) { out = run.output; return true; }
                        e = "qemu-img couldn't check " + image.filename().string() + ": " + run.output;
                        return false;
                    };
                    const auto vm = *wsm::runtime::vm_paths(ctx.root, name);
                    // L-320: a new MAC and a free SSH port, as a new instance gets, never the source's.
                    if (!in_place && !wsm::runtime::import_instance(std::filesystem::u8path(j.at("file").get<std::string>()), name, dir, info,
                                                                    wsm::runtime::instance_ssh_port(ctx.root, vm), err))
                        return wsm::http::json_response(200, json{{"ok", false}, {"error", err}});
                    // L4: marked before it is registered, so its unregister can never delete the user's folder.
                    if (in_place && !wsm::runtime::mark_in_place(vm, err))
                        return wsm::http::json_response(200, json{{"ok", false}, {"error", err}});
                    // L-320: the export's macOS, as setup records it; none when the export doesn't name a known one.
                    std::error_code mec;
                    std::filesystem::remove(vm.config_dir() / "macos", mec);
                    if (const auto macos = wsm::runtime::exported_macos(dir); !macos.empty()) {
                        std::filesystem::create_directories(vm.config_dir(), mec);
                        std::ofstream(vm.config_dir() / "macos") << macos << "\n";
                    }
                    json result = register_checked(name, dir);
                    std::error_code ec;
                    if (in_place && !result.value("ok", false)) std::filesystem::remove(wsm::runtime::in_place_mark(vm), ec);
                    return wsm::http::json_response(200, result);
                })](const HttpRequest& req, const json& j) {
            if (ctx.jobs.serial_busy()) return busy_response();
            if (auto w = move_wait()) return *w;
            const auto name = name_of(j);
            if (!name) return fail_with(400, "Bad Request", "Invalid instance name.");
            if (known(*name).listed) return fail_with(409, "Conflict", "An instance named " + *name + " already exists.");
            if (in_place) {
                const auto dir = path_of(j, "dir");
                if (!dir) return fail_with(400, "Bad Request", "Give the full path of the instance's folder.");
                std::string toml;
                { std::ifstream f(*dir / "vm.toml", std::ios::binary); toml.assign(std::istreambuf_iterator<char>(f), {}); }
                if (toml.find("name = \"" + *name + "\"") == std::string::npos)
                    return fail_with(400, "Bad Request", "The folder's vm.toml must name the instance " + *name + ".");
            } else if (!path_of(j, "file")) {
                return fail_with(400, "Bad Request", "Give the full path of the .tar file.");
            }
            return job(req, j);
        };
    };
    r.add({"POST", "/api/instances/import", import_route(false), kDefault, true, false});
    r.add({"POST", "/api/instances/import-in-place", import_route(true), kDefault, true, false});

    // P4 V1 (decision D-4): offline snapshots of a stopped instance with the bundled qemu-img.
    // ctx.qemu_img, when set, stands in for it (tests).
    const auto qemu_img_tool = [&ctx]() -> RunTool {
        if (ctx.qemu_img) return ctx.qemu_img;
        return [&ctx](const std::string& args, std::string& out) {
            const auto run = wsm::runtime::run_reims(ctx.root + "\\runtime\\reims-ctl\\qemu\\current\\bin\\qemu-img.exe", ctx.root,
                                                     args, std::chrono::hours(2));
            out = run.output;
            return run.started && !run.timed_out ? run.exit_code : -1;
        };
    };
    r.add({"GET", "/api/instances/snapshots", [&ctx, known, fail_with, qemu_img_tool](const HttpRequest& req, const json& j) {
        const auto name = wsm::http::query_param(req.query, "name");
        if (!name || !wsm::runtime::valid_instance_name(*name)) return fail_with(400, "Bad Request", "Give an instance name.");
        if (!known(*name).listed) return fail_with(404, "Not Found", "No instance named " + *name + ".");
        if (wsm::runtime::running_instance(ctx.root) == name) return fail_with(409, "Conflict", "Stop " + *name + " first.");
        std::vector<std::string> list;
        std::string err;
        if (!snapshot_list(*wsm::runtime::vm_paths(ctx.root, *name), qemu_img_tool(), list, err))
            return wsm::http::json_response(500, json{{"ok", false}, {"error", err}});
        return wsm::http::json_response(200, json{{"ok", true}, {"snapshots", list}});
    }, 30s, true, false});
    r.add({"POST", "/api/instances/snapshot",
           [&ctx, known, fail_with, name_of, move_wait, job = serial_job(ctx, fixed_kind("instance"), [&ctx, qemu_img_tool](const HttpRequest& req, const json& j) {
               const auto vm = *wsm::runtime::vm_paths(ctx.root, j.at("name").get<std::string>());
               const std::string snap = j.at("snapshot").get<std::string>(), action = j.at("action").get<std::string>();
               const MaintenanceMark mark(ctx.runtime, vm);
               if (auto refused = start_instance_job(ctx, vm, mark)) return wsm::http::json_response(200, *refused);
               std::string err;
               const bool ok = action == "create"  ? snapshot_create(vm, snap, qemu_img_tool(), err)
                             : action == "restore" ? snapshot_restore(vm, snap, qemu_img_tool(), err)
                                                   : snapshot_delete(vm, snap, qemu_img_tool(), err);
               return wsm::http::json_response(200, ok ? json{{"ok", true}} : json{{"ok", false}, {"error", err}});
           })](const HttpRequest& req, const json& j) {
        if (auto wait = move_wait()) return *wait;
        const auto name = name_of(j);
        const auto snap = j.find("snapshot"), action = j.find("action");
        if (!name || snap == j.end() || !snap->is_string() || !wsm::runtime::valid_instance_name(snap->get<std::string>()))
            return fail_with(400, "Bad Request", "Give an instance name and a snapshot name (a-z, 0-9 and -).");
        if (action == j.end() || !action->is_string() ||
            (*action != "create" && *action != "restore" && *action != "delete"))
            return fail_with(400, "Bad Request", "The action is create, restore or delete.");
        if (!known(*name).listed) return fail_with(404, "Not Found", "No instance named " + *name + ".");
        if (wsm::runtime::running_instance(ctx.root) == name) return fail_with(409, "Conflict", "Stop " + *name + " first.");
        if (setup_busy(ctx, *wsm::runtime::vm_paths(ctx.root, *name))) return fail_with(409, "Conflict", "macOS is still being set up.");
        return job(req, j);
    }, kDefault, true, false});

    // P4 V2 (decision D-5): a full copy of a stopped instance, registered under a new name. It keeps
    // the source's guest key, password and pinned host key (no repair); the MAC and SSH port are new.
    r.add({"POST", "/api/instances/clone",
           [&ctx, known, fail_with, name_of, move_wait, job = serial_job(ctx, fixed_kind("instance"), [&ctx, qemu_img_tool, register_checked](const HttpRequest& req, const json& j) {
               const auto src = *wsm::runtime::vm_paths(ctx.root, j.at("name").get<std::string>());
               const auto dst = *wsm::runtime::vm_paths(ctx.root, j.at("new_name").get<std::string>());
               const MaintenanceMark mark(ctx.runtime, src);   // the source disk is read for hours
               if (auto refused = start_instance_job(ctx, src, mark)) return wsm::http::json_response(200, *refused);
               const auto tool = qemu_img_tool();
               const wsm::runtime::Compact copy_disk = [&tool](const std::filesystem::path& from, const std::filesystem::path& to, std::string& err) {
                   std::string out;
                   if (tool("convert -O qcow2 \"" + from.string() + "\" \"" + to.string() + "\"", out) == 0) return true;
                   err = "qemu-img couldn't copy the disk: " + out;
                   return false;
               };
               std::string err;
               if (!wsm::runtime::clone_instance(src, dst, copy_disk, wsm::runtime::instance_ssh_port(ctx.root, dst), err))
                   return wsm::http::json_response(200, json{{"ok", false}, {"error", err}});
               json result = register_checked(dst.name, dst.vm_dir());
               if (!result.value("ok", false)) {
                   std::error_code ec;
                   std::filesystem::remove_all(dst.vm_dir(), ec);
                   if (!dst.is_default()) std::filesystem::remove_all(dst.config_dir(), ec);
                   return wsm::http::json_response(200, result);
               }
               return wsm::http::json_response(200, json{{"ok", true}});   // no repair hint: the clone keeps its account
           })](const HttpRequest& req, const json& j) {
        if (auto wait = move_wait()) return *wait;
        const auto name = name_of(j);
        const auto to = j.find("new_name");
        if (!name || to == j.end() || !to->is_string() || !wsm::runtime::valid_instance_name(to->get<std::string>()))
            return fail_with(400, "Bad Request", "Give the instance to copy and a new name (a-z, 0-9 and -).");
        if (!known(*name).listed) return fail_with(404, "Not Found", "No instance named " + *name + ".");
        if (wsm::runtime::running_instance(ctx.root) == name) return fail_with(409, "Conflict", "Stop " + *name + " first.");
        if (setup_busy(ctx, *wsm::runtime::vm_paths(ctx.root, *name))) return fail_with(409, "Conflict", "macOS is still being set up.");
        const std::string new_name = to->get<std::string>();
        std::error_code ec;
        if (known(new_name).listed || std::filesystem::exists(wsm::runtime::vm_paths(ctx.root, new_name)->vm_dir(), ec))
            return fail_with(409, "Conflict", "An instance named " + new_name + " exists.");
        return job(req, j);
    }, kDefault, true, false});

    r.add({"GET", "/api/versions", [&ctx](const HttpRequest& req, const json& j) {
        json versions = json::array();
        for (const auto& p : wsm::runtime::macos_profiles()) {
            json v{{"slug", p.slug}, {"name", p.name}, {"supported", p.supported}};
            if (!p.supported) v["reason"] = "Not verified on a real VM yet.";
            versions.push_back(v);
        }
        // shortcut: reims-util's online installer list is not read yet ("online": false); add it once
        // B1 builds reims-util and V2 Step 1 records its output.
        return http_response(200, "OK", json{{"online", false}, {"versions", versions}}.dump());
    }, kDefault, false, false});

    r.add({"GET", "/api/vm/status", [&ctx](const HttpRequest& req, const json& j) {
        HttpResponse resp;
        auto rt = ctx.runtime.status();
        int vcpus = 0;
        uint64_t ram_mb = 0;
        ctx.runtime.resources(vcpus, ram_mb);   // as reims-ctl will start it (TD-39: one reader)
        std::ostringstream body;
        // Runtime state comes from the single runtime owner (reims-ctl); "ready" additionally
        // requires the in-guest helper to be connected.
        std::string state = wsm::runtime::rt_state_name(rt.state);
        if (rt.state == wsm::runtime::RtState::Running && !ctx.streamer.desktop_ready()) state = "waiting_for_guest";
        if (rt.state == wsm::runtime::RtState::Running && ctx.streamer.setup_active() && ctx.streamer.setup_needs_attention()) state = "setup_attention";
        // L-230: QEMU runs on while macOS shuts down, so a stop in progress is reported as one.
        if (ctx.jobs.running("vm-stop") || ctx.jobs.running("vm-terminate")) state = "stopping";
        body << "{\"state\":\"" << state << "\",\"working_set_mb\":" << rt.working_set_mb
             << ",\"vm_exists\":" << (std::filesystem::exists(ctx.runtime.current().vm_toml()) ? "true" : "false")
             << ",\"instance\":\"" << json_escape_str(rt.instance) << "\""
             << ",\"macos_name\":\"" << json_escape_str(wsm::runtime::instance_macos_name(ctx.runtime.current())) << "\""
             << ",\"pid\":" << rt.pid
             << ",\"ssh_port\":" << runtime_ssh_port(ctx.root, rt.instance)
             << ",\"qmp_reachable\":" << (rt.qmp_reachable ? "true" : "false")
             << ",\"guest_connected\":" << (ctx.streamer.watching() ? "true" : "false")
             << ",\"open_windows\":" << ctx.streamer.window_count()
             << ",\"vcpus\":" << vcpus
             << ",\"ram_mb\":" << ram_mb
             << ",\"compositor_gpu\":\"" << json_escape_str(ctx.compositor.gpu_adapter_name())
             << "\"}";
        resp = http_response(200, "OK", body.str());
        return resp;
    }, kDefault, false, false});

    r.add({"POST", "/api/vm/start", [&ctx, start = serial_job(ctx, fixed_kind("vm-start"), [&ctx](const HttpRequest& req, const json& j) {
        HttpResponse resp;
        ++ctx.foreground_requests;
        std::string start_err;
        uint64_t ms = 0;
        if (ctx.runtime.ensure_running(start_err, &ms)) {
            resp = http_response(200, "OK", "{\"ok\":true,\"state\":\"" + std::string(wsm::runtime::rt_state_name(ctx.runtime.status().state)) + "\",\"ms\":" + std::to_string(ms) + "}");
        } else {
            resp = http_response(500, "Internal Server Error",
                                 "{\"ok\":false,\"error\":\"" + json_escape_str(start_err) + "\"}");
        }
        return resp;
    })](const HttpRequest& req, const json& j) {
        // An unfinished storage move: macOS must not start on half-moved files.
        if (const auto why = wsm::runtime::move_block_reason(std::filesystem::path(ctx.root)); !why.empty())
            return wsm::http::json_response(409, json{{"ok", false}, {"error", why}});
        return start(req, j);
    }, kDefault, true, false});

    r.add({"POST", "/api/vm/sleep", serial_job(ctx, fixed_kind("vm-sleep"), [&ctx](const HttpRequest& req, const json& j) {
        HttpResponse resp;
        // Pause: no CPU use, apps open again in seconds.
        std::string e; bool ok = ctx.runtime.pause(e);
        resp = http_response(200, "OK", std::string("{\"ok\":") + (ok ? "true" : "false") + "}");
        return resp;
    }), kDefault, true, false});

    r.add({"POST", "/api/vm/stop", serial_job(ctx, fixed_kind("vm-stop"), [&ctx](const HttpRequest& req, const json& j) {
        HttpResponse resp;
        // A real OS shutdown first: macOS's normal "quit apps" shutdown waits forever on an
        // unsaved-document dialog nobody can see, and then the runtime gets powered off.
        if (ctx.streamer.watching()) ctx.streamer.quick("sudo shutdown -h now", nullptr, 5000);
        std::string e; bool ok = ctx.runtime.shutdown(e);
        resp = http_response(ok ? 200 : 500, ok ? "OK" : "Internal Server Error", ok ? "{\"ok\":true,\"state\":\"stopped\"}" : "{\"ok\":false,\"error\":\"" + json_escape_str(e) + "\"}");
        return resp;
    }), kDefault, true, false});

    r.add({"GET", "/api/forwards", [&ctx](const HttpRequest& req, const json& j) {
        return wsm::http::json_response(200, {{"ports", ctx.forwarded_ports()}});
    }, kDefault, false, false});

    r.add({"POST", "/api/vm/keepalive", [&ctx](const HttpRequest& req, const json& j) {
        // A wsmac session is running: hold off the idle pause. Does not resume a paused runtime.
        ctx.cli_keepalive_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
        return http_response(200, "", "{\"ok\":true}");
    }, kDefault, false, false});

    // The only route the guest may call (Host 10.0.2.2, guest token only): start an allowlisted
    // Windows app with plain flags and shared-drive paths. Never a shell, never a .cmd or .bat.
    // Without a guest token the route is left out: an empty token would make it an API-token route.
    if (!ctx.interop_token.empty()) {
    wsm::http::Route interop{"POST", "/api/interop/exec", [&ctx](const HttpRequest& req, const json& j) {
        const auto cfg = load_wsmac_config(wsmac_config_path());
        if (!cfg.interop_enabled) return wsm::http::json_response(403, {{"ok", false}, {"error", "Interop is turned off."}});
        const auto body = decode_interop_body(j);
        if (!body) return wsm::http::json_response(400, {{"ok", false}, {"error", "Invalid request body."}});
        std::vector<InteropRule> rules;
        for (auto& rule : default_interop_rules())
            if (std::find(cfg.interop_allow.begin(), cfg.interop_allow.end(), rule.name) != cfg.interop_allow.end())
                rules.push_back(std::move(rule));
        const auto plan = plan_interop(body->second, body->first, rules, ctx.share.enabled() ? ctx.share.shares() : std::vector<Share>{},
                                       [](const std::wstring& p) {
                                           const DWORD a = GetFileAttributesW(p.c_str());
                                           return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
                                       });
        if (const auto* err = std::get_if<std::string>(&plan))
            return wsm::http::json_response(400, {{"ok", false}, {"error", *err}});
        const auto& p = std::get<InteropPlan>(plan);
        // Never the guest's folder as the working folder (H4): the program's own folder.
        const std::wstring work_dir = std::filesystem::path(p.exe).parent_path().wstring();
        if (p.open_folder) {
            // No path string reaches explorer.exe's parser (H2): the shell opens the folder that is
            // held open, by the final path Windows resolved for that handle.
            auto folder = hold_folder(p.args.at(0));
            if (const auto* err = std::get_if<std::string>(&folder))
                return wsm::http::json_response(400, {{"ok", false}, {"error", *err}});
            const auto& f = std::get<HeldFolder>(folder);
            const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
            SHELLEXECUTEINFOW sei{};
            sei.cbSize = sizeof(sei);
            sei.fMask = SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
            sei.lpVerb = L"explore";
            sei.lpFile = f.path.c_str();
            sei.lpDirectory = work_dir.c_str();
            sei.nShow = SW_SHOWNORMAL;
            const BOOL shown = ShellExecuteExW(&sei);
            if (SUCCEEDED(com)) CoUninitialize();
            CloseHandle(f.handle);
            if (!shown) return wsm::http::json_response(500, {{"ok", false}, {"error", "Windows could not open the folder."}});
            return wsm::http::json_response(200, {{"ok", true}});
        }
        std::vector<std::wstring> argv = {p.exe};
        argv.insert(argv.end(), p.args.begin(), p.args.end());
        std::wstring line = windows_command_line(argv);
        STARTUPINFOW si{};
        si.cb = sizeof(si);
        PROCESS_INFORMATION pi{};
        // Held from the signature check until the process exists, so the file cannot be swapped (H1).
        HANDLE held = nullptr;
        if (p.microsoft_signed && !(held = lock_microsoft_signed(p.exe)))
            return wsm::http::json_response(500, {{"ok", false}, {"error", "The program is not signed by Microsoft."}});
        // shortcut: GUI tools only; add stdio proxying when a console Windows tool is allowlisted.
        // Not in the wsmacd job, so the app survives Quit.
        const BOOL started = CreateProcessW(p.exe.c_str(), line.data(), nullptr, nullptr, FALSE, DETACHED_PROCESS | CREATE_NEW_PROCESS_GROUP,
                                            nullptr, work_dir.c_str(), &si, &pi);
        if (held) CloseHandle(held);
        if (!started)
            return wsm::http::json_response(500, {{"ok", false}, {"error", "Windows could not start the program."}});
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        return wsm::http::json_response(200, {{"ok", true}, {"pid", pi.dwProcessId}});
    }, kDefault, false, false};
    interop.guest_reachable = true;   // H5: reachable from guest connections (peer_is_guest)
    interop.guest_token = ctx.interop_token;
    r.add(std::move(interop));

    // P4 E3: the guest's git-credential-wsmac asks the host's Git (and so Git Credential Manager)
    // for an https credential. Off unless [interop] gitCredentials=true; read per request, so
    // turning it off stops the next request. The credential is only in git's stdin and stdout and
    // in this exchange; the log gets op, host and exit code.
    // Security review L1: one git call at a time, so a guest cannot hold every connection or open
    // many Git Credential Manager windows; another request meanwhile gets 429 at once.
    auto git_cred_busy = std::make_shared<std::mutex>();
    wsm::http::Route git_cred{"POST", "/api/interop/git-credential", [&ctx, git_cred_busy](const HttpRequest& req, const json& j) {
        const auto cfg = load_wsmac_config(wsmac_config_path());
        if (!cfg.interop_enabled || !cfg.interop_git_credentials)
            return wsm::http::json_response(403, {{"ok", false},
                {"error", "Git credential sharing is off. Set [interop] gitCredentials=true in .wsmacconfig."}});
        const std::string op = j.contains("op") && j["op"].is_string() ? j["op"].get<std::string>() : std::string();
        const auto text = j.contains("input") ? decode_interop_base64(j["input"]) : std::nullopt;
        if (!wsm::runtime::git_credential_verb(op) || !text)
            return wsm::http::json_response(400, {{"ok", false}, {"error", "Invalid request body."}});
        const auto input = wsm::runtime::git_credential_input(op, *text);
        if (input.index() == 1) return wsm::http::json_response(400, {{"ok", false}, {"error", std::get<1>(input)}});
        const std::string& clean = std::get<0>(input);
        // Security review M1: only hosts the user listed, for get, store and erase alike (a listed
        // host's rotated or revoked token reaches the host's store; no other host's is read or changed).
        const std::string cred_host = wsm::runtime::git_credential_host(clean);
        if (!wsm::runtime::git_credential_host_allowed(cred_host, cfg.interop_git_credential_hosts)) {
            wsm::runtime::append_log(ctx.root + "\\logs\\runtime.log",
                                     "git credential " + op + " " + cred_host + " refused: not in gitCredentialHosts\n");
            return wsm::http::json_response(403, {{"ok", false},
                {"error", cred_host + " is not in [interop] gitCredentialHosts in .wsmacconfig."}});
        }
        std::unique_lock<std::mutex> one_at_a_time(*git_cred_busy, std::try_to_lock);
        if (!one_at_a_time.owns_lock())
            return wsm::http::json_response(429, {{"ok", false}, {"error", "Another Git credential request is running. Try again."}});
        std::string output;
        const int rc = ctx.git_credential
            ? ctx.git_credential(wsm::runtime::git_credential_verb(op), clean, output)
            : [&] {
                  const auto git = wsm::runtime::git_for_windows_exe();
                  // 120 s: Git Credential Manager may wait for the user in its own window.
                  return git.empty() ? -2 : wsm::runtime::run_git_credential(git, wsm::runtime::git_credential_verb(op), clean, output, 120000,
                                                                                   std::filesystem::path(ctx.root) / "cache" / "tmp");
              }();
        wsm::runtime::append_log(ctx.root + "\\logs\\runtime.log", "git credential " + op + " " + cred_host + " -> " +
                                 std::to_string(rc) + "\n");
        if (rc == -2) return wsm::http::json_response(404, {{"ok", false}, {"error", "Git for Windows is not installed."}});
        if (rc != 0)
            return wsm::http::json_response(502, {{"ok", false}, {"error", "Git for Windows gave no credential (exit " + std::to_string(rc) + ")."}});
        return wsm::http::json_response(200, {{"ok", true}, {"output", wsm::runtime::base64_encode(wsm::runtime::git_credential_output(output))}});
    }, std::chrono::milliseconds(130000), false, false};
    git_cred.guest_reachable = true;
    git_cred.guest_token = ctx.interop_token;
    r.add(std::move(git_cred));
    }

    // Hard stop for `wsmac --terminate` (like wsl --terminate): no guest shutdown first. Its own
    // kind; the serial lane answers 409 while another power operation runs (L-106).
    r.add({"POST", "/api/vm/terminate", serial_job(ctx, fixed_kind("vm-terminate"), [&ctx](const HttpRequest& req, const json& j) {
        std::string e; bool ok = ctx.runtime.shutdown(e);
        return http_response(ok ? 200 : 500, "", ok ? "{\"ok\":true,\"state\":\"stopped\"}" : "{\"ok\":false,\"error\":\"" + json_escape_str(e) + "\"}");
    }), kDefault, true, false});

    // Clipboard sharing with Mac apps (TD-35): on unless runtime\config\clipboard-off exists.
    const auto clipboard_off = std::filesystem::path(ctx.root) / "runtime" / "config" / "clipboard-off";
    r.add({"GET", "/api/settings/clipboard", [&ctx, clipboard_off](const HttpRequest& req, const json& j) {
        return wsm::http::json_response(200, {{"enabled", !std::filesystem::exists(clipboard_off)}});
    }, kDefault, false, false});

    r.add({"POST", "/api/settings/clipboard", [&ctx, clipboard_off](const HttpRequest& req, const json& j) {
        const bool enabled = j.at("enabled").get<bool>();
        std::error_code ec;
        if (enabled) std::filesystem::remove(clipboard_off, ec);
        else {
            std::filesystem::create_directories(clipboard_off.parent_path(), ec);
            std::ofstream(clipboard_off) << "off\n";
        }
        const bool ok = std::filesystem::exists(clipboard_off) != enabled;
        if (ok) ctx.clipboard.set_enabled(enabled);
        return wsm::http::json_response(ok ? 200 : 500, {{"ok", ok}, {"enabled", enabled}});
    }, kDefault, true, false});

    // .wsmacconfig from the Manager (P6 U3): the settable keys only, each value checked by the
    // same parser wsmacd and the CLI use (a trust boundary). interop.allow is shown, never written.
    const auto path_utf8 = [](const std::filesystem::path& p) {
        const auto s = p.u8string();
        return std::string(reinterpret_cast<const char*>(s.data()), s.size());
    };
    r.add({"GET", "/api/settings/wsmacconfig", [&ctx, path_utf8](const HttpRequest& req, const json& j) {
        const auto path = wsmac_config_path();
        const auto cfg = load_wsmac_config(path);
        std::string ports;
        for (const auto p : cfg.network_exclude_ports) ports += (ports.empty() ? "" : ",") + std::to_string(p);
        json applies = json::object();
        for (const auto& k : kWsmacSettableKeys) applies[k.key] = k.now ? "now" : "restart";
        json keyboard_map = json::object();   // KB-2: what each key sends now, for the Manager's key test
        json values{{"keyboard.preset", cfg.keyboard.mac_style ? "mac-style" : "windows-style"},
                    {"keyboard.translateShortcuts", cfg.keyboard.translate_shortcuts},
                    {"keyboard.captureSystemKeys", cfg.keyboard.capture_system_keys},
                    {"input.scrollDirection", cfg.scroll_natural ? "natural" : "windows"}};
        for (int i = 0; i < 7; ++i) {
            values[std::string("keyboard.") + kKeyboardKeys[i]] = mac_key_name(cfg.keyboard.keys[i]);
            keyboard_map[kKeyboardKeys[i]] = mac_key_name(keyboard_target(cfg.keyboard, i));
        }
        values.update(json{{"automount.enabled", cfg.automount_enabled}, {"interop.enabled", cfg.interop_enabled},
                        {"interop.appendWindowsPath", cfg.interop_append_windows_path},
                        {"network.localhostForwarding", cfg.network_localhost_forwarding}, {"network.excludePorts", ports},
                        {"user.default", cfg.user_default}, {"proxy.mode", cfg.proxy_mode},
                        {"proxy.server", cfg.proxy_server}, {"proxy.bypass", cfg.proxy_bypass},
                        {"resources.maxDiskSize", cfg.max_disk_bytes % (1ull << 40) == 0
                                                      ? std::to_string(cfg.max_disk_bytes >> 40) + "T"
                                                      : std::to_string(cfg.max_disk_bytes >> 30) + "G"}});
        return wsm::http::json_response(200, json{
            {"path", path_utf8(path)},
            {"values", values},
            {"keyboard_map", keyboard_map},
            {"interop_allow", cfg.interop_allow},
            {"warnings", cfg.warnings},
            {"applies", applies}});
    }, kDefault, true, false});

    // The whole file ("" when missing); false when it exists but can't be read.
    const auto read_wsmacconfig = [](const std::filesystem::path& path, std::string& text) {
        text.clear();
        std::error_code ec;
        if (!std::filesystem::exists(path, ec)) return true;
        std::ifstream in(path, std::ios::binary);
        if (!in) return false;
        text.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        return true;
    };
    const auto write_wsmacconfig = [](const std::filesystem::path& path, const std::string& text) {
        // L3: a symlinked .wsmacconfig keeps its link; the file it points to is replaced.
        auto write_to = path;
        {
            std::error_code ec;
            if (std::filesystem::is_symlink(path, ec))
                if (const auto target = wsm::runtime::share_final_path(path)) write_to = std::filesystem::path(*target);
        }
        // Temp file next to it, then one replace: a crash never leaves half a config.
        auto tmp = write_to;
        tmp += L".wsmac-tmp";
        {
            std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
            out << text;
            if (!out.flush()) return false;
        }
        // Defender or the search indexer may hold the file a moment without FILE_SHARE_DELETE: the
        // replace then fails with a sharing violation or access denied. Retry for about 500 ms.
        for (int attempt = 1;; ++attempt) {
            if (MoveFileExW(tmp.c_str(), write_to.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return true;
            const DWORD error = GetLastError();
            if (attempt == 10 || (error != ERROR_SHARING_VIOLATION && error != ERROR_ACCESS_DENIED)) break;
            Sleep(50);
        }
        std::error_code ec;
        std::filesystem::remove(tmp, ec);
        return false;
    };

    r.add({"POST", "/api/settings/wsmacconfig", [&ctx, path_utf8, read_wsmacconfig, write_wsmacconfig](const HttpRequest& req, const json& j) {
        auto fail = [](int status, const std::string& why) { return wsm::http::json_response(status, json{{"ok", false}, {"error", why}}); };
        if (!j.contains("key") || !j["key"].is_string() || !j.contains("value")) return fail(400, "Send a key and a value.");
        const std::string key = j["key"].get<std::string>();
        const json& v = j["value"];
        const std::string value = v.is_boolean() ? (v.get<bool>() ? "true" : "false") : v.is_string() ? v.get<std::string>() : std::string("\x01");
        if (const auto why = wsmac_config_value_error(key, value); !why.empty()) return fail(400, key + ": " + why);
        const auto path = wsmac_config_path();
        std::string text;
        if (!read_wsmacconfig(path, text)) return fail(500, "WSMac can't read " + path_utf8(path) + ".");
        const auto dot = key.find('.');
        // L-603: Windows keeps Win+letter (Win+V, ...) unless Capture is on, so the switch to mac-style
        // turns it on in the same write. Only the switch: the user may turn it off again afterwards.
        bool capture_turned_on = false;
        if (key == "keyboard.preset" && value == "mac-style") {
            const auto before = parse_wsmac_config(text).keyboard;
            capture_turned_on = !before.mac_style && !before.capture_system_keys;
        }
        text = set_wsmac_config_value(text, key.substr(0, dot), key.substr(dot + 1), value);
        if (capture_turned_on) text = set_wsmac_config_value(text, "keyboard", "captureSystemKeys", "true");
        // KB-1: the whole [keyboard] must still leave a Command key; checked on the new text.
        const bool keyboard = key.rfind("keyboard.", 0) == 0;
        const auto next = keyboard ? parse_wsmac_config(text) : WsmacConfig{};
        if (keyboard && std::find(next.warnings.begin(), next.warnings.end(), kKeyboardNoCommand) != next.warnings.end())
            return fail(400, key + ": this change leaves no Command key. Set another key to command first.");
        if (!write_wsmacconfig(path, text)) return fail(500, "WSMac can't write " + path_utf8(path) + ".");
        if (keyboard && ctx.apply_keyboard) ctx.apply_keyboard(next.keyboard);   // at once, no macOS restart
        if (key == "input.scrollDirection" && ctx.apply_scroll) ctx.apply_scroll(value == "natural");   // B-6, at once
        return wsm::http::json_response(200, json{{"ok", true}, {"applies", find_settable_key(key)->now ? "now" : "restart"},
                                                  {"capture_turned_on", capture_turned_on}});
    }, kDefault, true, false});

    // B-5: manual port rules ([ports] rules). Every change holds port_rules_mutex(), so it never
    // interleaves with wsmacd applying the rules to a new QEMU (wsmd's supervise loop). A new rule
    // goes to the running QEMU first and is saved only when QEMU took it (or macOS is not running).
    const auto rule_json = [](const PortRule& pr) {
        return json{{"protocol", pr.udp ? "udp" : "tcp"}, {"host_port", pr.host_port}, {"guest_port", pr.guest_port}, {"lan", pr.lan}};
    };
    // The rules as saved, or why they can't be changed: a hand-edited [ports] rules with a bad
    // entry is never rewritten (that would drop the entry).
    const auto load_rules = [path_utf8, read_wsmacconfig](std::string& text, WsmacConfig& cfg) -> std::string {
        const auto path = wsmac_config_path();
        if (!read_wsmacconfig(path, text)) return "WSMac can't read " + path_utf8(path) + ".";
        cfg = parse_wsmac_config(text);
        for (const auto& w : cfg.warnings)
            if (w.rfind("ports.rules:", 0) == 0) return "Fix [ports] rules in .wsmacconfig first: " + w;
        return {};
    };
    const auto save_rules = [path_utf8, write_wsmacconfig](const std::string& text, const std::vector<PortRule>& rules) -> std::string {
        const auto path = wsmac_config_path();
        if (!write_wsmacconfig(path, set_wsmac_config_value(text, "ports", "rules", format_port_rules(rules))))
            return "WSMac can't write " + path_utf8(path) + ".";
        return {};
    };
    r.add({"GET", "/api/settings/ports", [rule_json](const HttpRequest& req, const json& j) {
        json rules = json::array();
        for (const auto& pr : load_wsmac_config(wsmac_config_path()).port_rules) rules.push_back(rule_json(pr));
        return wsm::http::json_response(200, json{{"rules", rules}});
    }, kDefault, true, false});
    r.add({"POST", "/api/settings/ports/add", [&ctx, load_rules, save_rules](const HttpRequest& req, const json& j) {
        auto fail = [](int status, const std::string& why) { return wsm::http::json_response(status, json{{"ok", false}, {"error", why}}); };
        const auto port = [&](const char* k) -> uint16_t {
            if (!j.contains(k) || !j[k].is_number_integer()) return 0;
            const auto v = j[k].get<int64_t>();
            return v >= 1 && v <= 65535 ? static_cast<uint16_t>(v) : 0;
        };
        const std::string proto = j.contains("protocol") && j["protocol"].is_string() ? j["protocol"].get<std::string>() : "";
        if (proto != "tcp" && proto != "udp") return fail(400, "The protocol is tcp or udp.");
        if (j.contains("lan") && !j["lan"].is_boolean()) return fail(400, "lan is true or false.");
        const PortRule rule{proto == "udp", port("host_port"), port("guest_port"), j.value("lan", false)};
        if (!rule.host_port || !rule.guest_port) return fail(400, "Ports are numbers from 1 to 65535.");
        const bool confirmed = j.contains("confirm") && j["confirm"].is_boolean() && j["confirm"].get<bool>();
        const Hmp hmp = ctx.hmp ? ctx.hmp : runtime_hmp(ctx.runtime);
        const PortProbe free = ctx.port_probe ? ctx.port_probe : PortProbe(port_rule_free);
        std::lock_guard<std::mutex> lock(port_rules_mutex());
        std::string text;
        WsmacConfig cfg;
        if (const auto why = load_rules(text, cfg); !why.empty()) return fail(400, why);
        const auto automatic = ctx.forwarded_ports ? ctx.forwarded_ports() : std::vector<uint16_t>{};
        if (const auto why = port_rule_error(rule, cfg.port_rules, automatic, runtime_ssh_port(ctx.root), free); !why.empty())
            return fail(400, why);
        if ((rule.guest_port == 22 || rule.lan) && !confirmed)
            return wsm::http::json_response(409, json{{"ok", false}, {"needs_confirm", true},
                {"error", rule.lan ? "Devices on your network can reach this macOS service. Confirm to add the rule."
                                   : "This rule opens the macOS SSH server. Confirm to add the rule."}});
        auto& in_qemu = applied_forwards().of(ctx.runtime.pid());
        const auto applied = apply_port_rule(rule, hmp, free, in_qemu);
        if (applied && !applied->empty()) return fail(500, "QEMU did not take the rule: " + *applied);
        auto rules = cfg.port_rules;
        rules.push_back(rule);
        if (const auto why = save_rules(text, rules); !why.empty()) {
            if (applied) remove_port_rule(rule, hmp, in_qemu);   // not saved: not kept either
            return fail(500, why);
        }
        return wsm::http::json_response(200, json{{"ok", true}, {"applies", applied ? "now" : "next-start"}});
    }, kDefault, true, false});
    r.add({"POST", "/api/settings/ports/remove", [&ctx, load_rules, save_rules](const HttpRequest& req, const json& j) {
        auto fail = [](int status, const std::string& why) { return wsm::http::json_response(status, json{{"ok", false}, {"error", why}}); };
        const std::string proto = j.contains("protocol") && j["protocol"].is_string() ? j["protocol"].get<std::string>() : "";
        if ((proto != "tcp" && proto != "udp") || !j.contains("host_port") || !j["host_port"].is_number_integer())
            return fail(400, "Send the rule's protocol and host_port.");
        const auto host = j["host_port"].get<int64_t>();
        std::lock_guard<std::mutex> lock(port_rules_mutex());
        std::string text;
        WsmacConfig cfg;
        if (const auto why = load_rules(text, cfg); !why.empty()) return fail(400, why);
        auto rules = cfg.port_rules;
        const auto it = std::find_if(rules.begin(), rules.end(), [&](const PortRule& pr) { return pr.udp == (proto == "udp") && pr.host_port == host; });
        if (it == rules.end()) return fail(404, "There is no such rule.");
        const PortRule rule = *it;
        rules.erase(it);
        if (const auto why = save_rules(text, rules); !why.empty()) return fail(500, why);
        // Only a forward WSMac added to this QEMU (GL1); not running: nothing to close.
        remove_port_rule(rule, ctx.hmp ? ctx.hmp : runtime_hmp(ctx.runtime), applied_forwards().of(ctx.runtime.pid()));
        return wsm::http::json_response(200, json{{"ok", true}});
    }, kDefault, true, false});

    // Settings > Developer "Open .wsmacconfig": only the user's own file, never a path from the
    // request. A missing file is created with a header so the editor has something to show.
    r.add({"POST", "/api/settings/wsmacconfig/open", [&ctx, path_utf8](const HttpRequest& req, const json& j) {
        const auto path = wsmac_config_path();
        std::error_code ec;
        if (!std::filesystem::exists(path, ec)) {
            std::ofstream out(path, std::ios::binary);
            out << "# WSMac settings, like .wslconfig: [section] lines and key = value lines.\n"
                   "# A line starting with # or ; is a comment. See docs/settings.md for every key.\n";
            if (!out.flush()) return wsm::http::json_response(500, json{{"ok", false}, {"error", "WSMac can't create " + path_utf8(path) + "."}});
        }
        const auto open = ctx.open_file ? ctx.open_file : [](const std::filesystem::path& p) {
            // The file's own handler; .wsmacconfig usually has none, so Notepad then. Alpha T2:
            // "open" without a handler succeeds by showing Windows' "How do you want to open" box.
            wchar_t handler[MAX_PATH]{};
            DWORD handler_len = MAX_PATH;
            if (SUCCEEDED(AssocQueryStringW(ASSOCF_INIT_IGNOREUNKNOWN, ASSOCSTR_EXECUTABLE, L".wsmacconfig", L"open",
                                            handler, &handler_len)) &&
                reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr, L"open", p.c_str(), nullptr, nullptr, SW_SHOWNORMAL)) > 32)
                return true;
            const std::wstring arg = L"\"" + p.wstring() + L"\"";
            // L4: by full path, never a notepad.exe found on the search path
            wchar_t sys[MAX_PATH]{};
            const UINT n = GetSystemDirectoryW(sys, MAX_PATH);
            if (n == 0 || n >= MAX_PATH) return false;
            const std::wstring notepad = std::wstring(sys) + L"\\notepad.exe";
            return reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr, L"open", notepad.c_str(), arg.c_str(), nullptr, SW_SHOWNORMAL)) > 32;
        };
        if (!open(path)) return wsm::http::json_response(500, json{{"ok", false}, {"error", "WSMac couldn't open " + path_utf8(path) + "."}});
        return wsm::http::json_response(200, json{{"ok", true}, {"path", path_utf8(path)}});
    }, kDefault, true, false});

    // File access for wsmac sessions (C0, L-314): WSMac only opens the Sharing pane in macOS and
    // reads the result; the user turns the switch on or off there.
    const auto guest_command = [&ctx](const std::string& command, std::string* out) {
        if (ctx.guest_command) return ctx.guest_command(command, out);
        if (!ctx.streamer.watching()) return -1;
        return ctx.streamer.guest_exec(command, out, 20000);
    };
    r.add({"GET", "/api/settings/file-access", [&ctx, guest_command](const HttpRequest& req, const json& j) {
        std::vector<std::string> names;
        if (ctx.share.enabled())
            for (const auto& s : ctx.share.shares()) names.push_back(s.name);
        std::string out;
        const int rc = guest_command(file_access_probe_command(names), &out);
        return wsm::http::json_response(200, json{{"state", file_access_state(rc, out)}, {"steps", file_access_steps(true)}});
    }, 30s, false, false});

    r.add({"POST", "/api/settings/file-access/open", [&ctx, guest_command](const HttpRequest& req, const json& j) {
        // {"enable": false} only changes the steps shown ("turn off"); the pane is the same.
        const bool enable = !j.is_object() || !j.contains("enable") || !j["enable"].is_boolean() || j["enable"].get<bool>();
        std::string out;
        const int rc = guest_command(file_access_open_command(), &out);
        if (rc == -1) return wsm::http::json_response(409, json{{"ok", false}, {"error", "Start macOS first."}});
        if (rc != 0) return wsm::http::json_response(500, json{{"ok", false}, {"error", "macOS didn't open System Settings."}});
        return wsm::http::json_response(200, json{{"ok", true}, {"steps", file_access_steps(enable)}});
    }, 30s, false, false});

    r.add({"GET", "/api/settings/auto-start", [&ctx](const HttpRequest& req, const json& j) {
        HttpResponse resp;
        resp = http_response(200, "OK", std::string("{\"enabled\":") + (std::filesystem::exists(ctx.auto_start_file) ? "true" : "false") + "}");
        return resp;
    }, kDefault, true, false});

    r.add({"POST", "/api/settings/auto-start", [&ctx](const HttpRequest& req, const json& j) {
        HttpResponse resp;
        const bool enabled = j.at("enabled").get<bool>();
        {
            std::error_code ec;
            if (enabled) { std::filesystem::create_directories(std::filesystem::path(ctx.auto_start_file).parent_path(), ec); }
            bool ok = !ec && ctx.configure_startup(enabled);
            if (ok && enabled) { std::ofstream f(ctx.auto_start_file); ok = static_cast<bool>(f); }
            else if (ok) { std::filesystem::remove(ctx.auto_start_file, ec); ok = !ec; }
            if (!ok && enabled) ctx.configure_startup(false);
            resp = http_response(ok ? 200 : 500, ok ? "OK" : "Internal Server Error", ok ? "{\"ok\":true}" : "{\"ok\":false}");
        }
        return resp;
    }, kDefault, true, false});

    r.add({"GET", "/api/settings/ui-scale", [&ctx](const HttpRequest& req, const json& j) {
        HttpResponse resp;
        resp = http_response(200, "OK", "{\"setting\":\"" + ctx.ui_scale_setting() + "\",\"scale\":" +
                             std::to_string(static_cast<int>(std::lround(ctx.compositor.ui_scale() * 100))) +
                             ",\"windows\":" + std::to_string(static_cast<int>(std::lround(GetDpiForSystem() * 100.0 / 96))) + "}");
        return resp;
    }, kDefault, true, false});

    r.add({"POST", "/api/settings/ui-scale", [&ctx](const HttpRequest& req, const json& j) {
        HttpResponse resp;
        // Body {"setting":"auto"} or {"setting":100..300} in steps of 25.
        const json& setting = j.at("setting");
        const std::string value = setting.is_string() ? setting.get<std::string>() : std::string();
        const long long pct = setting.is_number_integer() ? setting.get<long long>() : 0;
        if (value == "auto" || (pct >= 100 && pct <= 300 && pct % 25 == 0)) {
            std::error_code uec;
            std::filesystem::create_directories(ctx.root + "\\runtime\\config", uec);
            std::ofstream(ctx.root + "\\runtime\\config\\ui-scale") << (value == "auto" ? "auto" : std::to_string(pct)) << "\n";
            ctx.apply_ui_scale();
            resp = http_response(200, "OK", "{\"ok\":true}");
        } else {
            resp = http_response(400, "Bad Request", "{\"ok\":false}");
        }
        return resp;
    }, kDefault, true, false});

    // UI-1: the Manager's theme ("system" follows Windows) and accent ("system" or #rrggbb), and
    // (UI-B) its style ("fluent" or "orchard"), lines in runtime\config\theme. It is per-user UI
    // state, so not a .wsmacconfig key. An older file without a style line reads as fluent.
    const auto theme_file = ctx.root + "\\runtime\\config\\theme";
    const auto read_theme = [theme_file] {
        json t{{"theme", "system"}, {"accent", "system"}, {"style", "fluent"}};
        std::ifstream in(theme_file);
        for (std::string line; std::getline(in, line);) {
            const auto eq = line.find('=');
            if (eq == std::string::npos) continue;
            const auto k = line.substr(0, eq), v = line.substr(eq + 1);
            if (k == "theme" || k == "accent" || k == "style") t[k] = v;
        }
        return t;
    };
    const auto valid_accent = [](const std::string& v) {
        return v == "system" || (v.size() == 7 && v[0] == '#' && v.find_first_not_of("0123456789abcdefABCDEF", 1) == std::string::npos);
    };
    r.add({"GET", "/api/settings/theme", [read_theme](const HttpRequest& req, const json& j) {
        json t = read_theme();
        // The Windows accent: HKCU DWM AccentColor is 0xAABBGGRR. Fluent's default blue when unset.
        DWORD abgr = 0, size = sizeof(abgr);
        char hex[8] = "#005fb8";
        if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\DWM", L"AccentColor", RRF_RT_REG_DWORD, nullptr, &abgr, &size) == ERROR_SUCCESS)
            snprintf(hex, sizeof(hex), "#%02x%02x%02x", static_cast<unsigned>(abgr & 0xff), static_cast<unsigned>((abgr >> 8) & 0xff), static_cast<unsigned>((abgr >> 16) & 0xff));
        t["accent_system"] = hex;
        return wsm::http::json_response(200, t);
    }, kDefault, true, false});
    r.add({"POST", "/api/settings/theme", [read_theme, valid_accent, theme_file, &ctx](const HttpRequest& req, const json& j) {
        json t = read_theme();
        const auto take = [&](const char* key, const auto& ok) {
            const auto f = j.find(key);
            if (f == j.end()) return true;
            if (!f->is_string() || !ok(f->get<std::string>())) return false;
            std::string v = f->get<std::string>();
            for (auto& c : v) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            t[key] = v;
            return true;
        };
        const bool ok = take("theme", [](const std::string& v) { return v == "system" || v == "light" || v == "dark"; }) &&
                        take("accent", valid_accent) &&
                        take("style", [](const std::string& v) { return v == "fluent" || v == "orchard"; });
        if (!ok) return wsm::http::json_response(400, json{{"ok", false}, {"error", "Choose a theme (system, light, dark), an accent (system or #rrggbb) and a style (fluent, orchard)."}});
        std::error_code ec;
        std::filesystem::create_directories(ctx.root + "\\runtime\\config", ec);
        std::ofstream(theme_file, std::ios::trunc) << "theme=" << t["theme"].get<std::string>() << "\naccent=" << t["accent"].get<std::string>()
                                                 << "\nstyle=" << t["style"].get<std::string>() << "\n";
        return wsm::http::json_response(200, json{{"ok", true}});
    }, kDefault, true, false});

    r.add({"GET", "/api/settings/idle-shutdown", [&ctx](const HttpRequest& req, const json& j) {
        HttpResponse resp;
        MEMORYSTATUSEX ms{}; ms.dwLength = sizeof(ms);
        GlobalMemoryStatusEx(&ms);
        resp = http_response(200, "OK", std::string("{\"enabled\":") +
                             (std::filesystem::exists(ctx.root + "\\runtime\\config\\idle-shutdown") ? "true" : "false") +
                             ",\"host_mib\":" + std::to_string(ms.ullTotalPhys >> 20) + "}");
        return resp;
    }, kDefault, true, false});

    r.add({"POST", "/api/settings/idle-shutdown", [&ctx](const HttpRequest& req, const json& j) {
        HttpResponse resp;
        const bool on = j.at("enabled").get<bool>();
        std::error_code iec;
        const std::string marker = ctx.root + "\\runtime\\config\\idle-shutdown";
        if (on) { std::filesystem::create_directories(ctx.root + "\\runtime\\config", iec); std::ofstream(marker) << "on\n"; }
        else std::filesystem::remove(marker, iec);
        resp = http_response(200, "OK", "{\"ok\":true}");
        return resp;
    }, kDefault, true, false});

    r.add({"GET", "/api/settings/resources", [&ctx](const HttpRequest& req, const json& j) {
        HttpResponse resp;
        int cpus = 4; uint64_t mib = 5120;
        ctx.runtime.resources(cpus, mib);
        MEMORYSTATUSEX ms{}; ms.dwLength = sizeof(ms);
        GlobalMemoryStatusEx(&ms);
        const uint64_t host_mib = ms.ullTotalPhys >> 20;
        const int host_cpus = static_cast<int>(GetActiveProcessorCount(ALL_PROCESSOR_GROUPS));
        // Leave Windows at least 4 GB (or a third of a small PC's memory); macOS needs 4 GB.
        const uint64_t max_mib = std::max<uint64_t>(4096, std::min<uint64_t>(host_mib - std::max<uint64_t>(4096, host_mib / 3), 65536)) / 1024 * 1024;
        const int max_cpus = std::max(2, std::min(host_cpus, 16));
        resp = http_response(200, "OK", "{\"cpus\":" + std::to_string(cpus) + ",\"memory_mib\":" + std::to_string(mib) +
                             ",\"host_cpus\":" + std::to_string(host_cpus) + ",\"host_mib\":" + std::to_string(host_mib) +
                             ",\"max_cpus\":" + std::to_string(max_cpus) + ",\"max_mib\":" + std::to_string(max_mib) +
                             ",\"host_commit_free_mib\":" + std::to_string(ms.ullAvailPageFile >> 20) +
                             ",\"running\":" + (ctx.runtime.status().pid ? "true" : "false") + "}");
        return resp;
    }, kDefault, true, false});

    r.add({"POST", "/api/settings/resources", [move_wait, job = serial_job(ctx, fixed_kind("resources"), [&ctx](const HttpRequest& req, const json& j) {
        HttpResponse resp;
        // Body: {"cpus","memory_mib"}. Checked against this PC; applied at the next start.
        const long long cpus = j.at("cpus").get<long long>(), mib = j.at("memory_mib").get<long long>();
        MEMORYSTATUSEX ms{}; ms.dwLength = sizeof(ms);
        GlobalMemoryStatusEx(&ms);
        const uint64_t host_mib = ms.ullTotalPhys >> 20;
        const long long host_cpus = GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
        const long long max_mib = static_cast<long long>(std::max<uint64_t>(4096, std::min<uint64_t>(host_mib - std::max<uint64_t>(4096, host_mib / 3), 65536)));
        std::string res_err;
        if (cpus < 2 || cpus > std::min<long long>(16, std::max<long long>(2, host_cpus))) res_err = "Choose between 2 and " + std::to_string(std::min<long long>(16, std::max<long long>(2, host_cpus))) + " CPU cores.";
        else if (mib < 4096 || mib > max_mib) res_err = "Choose between 4 GB and " + std::to_string(max_mib / 1024) + " GB of memory.";
        const auto restart_it = j.find("restart");
        if (res_err.empty() && restart_it != j.end() && !restart_it->is_boolean()) res_err = "restart must be true or false.";
        if (!res_err.empty())
            return http_response(400, "Bad Request", "{\"ok\":false,\"error\":\"" + json_escape_str(res_err) + "\"}");
        // R1: saved for the next start, or applied now by a restart the user agreed to.
        int old_cpus = 0;
        uint64_t old_mib = 0;
        ctx.runtime.resources(old_cpus, old_mib);
        const int new_cpus = static_cast<int>(cpus);
        const uint64_t new_mib = static_cast<uint64_t>(mib / 256 * 256);
        wsm::runtime::RestartSteps s;
        s.running = [&ctx] { return ctx.runtime.status().pid != 0; };
        s.stop = [&ctx](std::string& e) { return ctx.runtime.shutdown(e); };
        s.apply = [&ctx, new_cpus, new_mib](std::string& e) { return ctx.runtime.set_resources(new_cpus, new_mib, e); };
        s.undo = [&ctx, old_cpus, old_mib](std::string& e) { return ctx.runtime.set_resources(old_cpus, old_mib, e); };
        s.start = [&ctx](std::string& e) { return ctx.runtime.ensure_running(e); };
        const json out = wsm::runtime::apply_change(s, restart_it != j.end() && restart_it->get<bool>());
        return wsm::http::json_response(out.at("ok") == true ? 200 : 400, out);
    })](const HttpRequest& req, const json& j) {
        if (auto w = move_wait()) return *w;
        return job(req, j);
    }, kDefault, true, false});

    // P3 R3 (TD-52): the selected instance's GPU. "auto" or reims-ctl's number (from 1); applied
    // at the next start, like the resources. A refused GPU at start falls back on its own.
    const auto gpu_list = [&ctx] {
        std::string out;
        return ctx.runtime.reims_command("gpus", &out) == 0 ? wsm::runtime::parse_reims_gpus(out) : std::vector<wsm::runtime::GpuInfo>{};
    };
    r.add({"GET", "/api/settings/gpu", [&ctx, gpu_list](const HttpRequest& req, const json& j) {
        const auto gpus = gpu_list();
        json list = json::array();
        for (const auto& g : gpus) list.push_back({{"index", g.index}, {"name", g.name}});
        const auto sel = wsm::runtime::selected_gpu(gpus, wsm::runtime::read_vm_toml(ctx.runtime.current().vm_toml()).value_or(wsm::runtime::VmToml{}).gpu);
        return wsm::http::json_response(200, json{{"gpus", list}, {"selected", sel ? json(*sel) : json("auto")}});
    }, kDefault, true, false});

    r.add({"POST", "/api/settings/gpu", [&ctx, gpu_list, move_wait](const HttpRequest& req, const json& j) {
        auto fail = [](int status, const std::string& why) { return wsm::http::json_response(status, json{{"ok", false}, {"error", why}}); };
        if (auto w = move_wait()) return *w;
        const auto vm = ctx.runtime.current();
        std::string choice;
        if (j.contains("gpu") && j["gpu"].is_string() && j["gpu"] == "auto") choice = "auto";
        else if (j.contains("gpu") && j["gpu"].is_number_integer()) {
            const auto n = j["gpu"].get<long long>();
            for (const auto& g : gpu_list())
                if (g.index == n) choice = std::to_string(n);
        }
        if (choice.empty()) return fail(400, "Choose \"auto\" or a GPU from the list.");
        if (wsm::runtime::running_instance(ctx.root) == vm.name) return fail(409, "Stop " + vm.name + " first: the GPU applies at the next start.");
        if (std::filesystem::exists(vm.setup_running())) return fail(409, "macOS is still being set up.");
        if (ctx.runtime.reims_command(wsm::runtime::set_gpu_args(vm, choice)) != 0) return fail(500, "WSMac couldn't save the GPU choice.");
        return wsm::http::json_response(200, json{{"ok", true}});
    }, kDefault, true, false});

    r.add({"GET", "/api/update/status", [&ctx](const HttpRequest& req, const json& j) {
        HttpResponse resp;
        resp = http_response(200, "OK", ctx.updater.state_json());
        return resp;
    }, kDefault, false, false});

    r.add({"POST", "/api/update/check", [&ctx](const HttpRequest& req, const json& j) {
        HttpResponse resp;
        ctx.updater.check_async();
        resp = http_response(200, "OK", "{\"ok\":true}");
        return resp;
    }, kDefault, true, false});

    r.add({"POST", "/api/update/auto", [&ctx](const HttpRequest& req, const json& j) {
        HttpResponse resp;
        ctx.updater.set_automatic(j.at("enabled").get<bool>());
        resp = http_response(200, "OK", "{\"ok\":true}");
        return resp;
    }, kDefault, true, false});

    // No update known: answer before anything is shut down or a job starts (TD-21).
    r.add({"POST", "/api/update/install", [&ctx, install = serial_job(ctx, fixed_kind("update-install"), [&ctx](const HttpRequest& req, const json& j) {
        HttpResponse resp;
        // The installer replaces WSM's programs only while macOS is stopped: shut it down
        // the same way Settings > Shut down does, then hand over to the installer.
        std::string upd_err;
        if (ctx.provisioner.busy() || ctx.installer.busy()) upd_err = "Wait until setup or the app installation has finished.";
        if (upd_err.empty() && ctx.runtime.status().pid) {
            if (ctx.streamer.watching()) ctx.streamer.quick("sudo shutdown -h now", nullptr, 5000);
            if (!ctx.runtime.shutdown(upd_err) && upd_err.empty()) upd_err = "macOS didn't shut down.";
        }
        if (upd_err.empty() && ctx.updater.install(upd_err)) resp = http_response(200, "OK", "{\"ok\":true}");
        else resp = http_response(409, "Conflict", "{\"ok\":false,\"error\":\"" + json_escape_str(upd_err) + "\"}");
        return resp;
    })](const HttpRequest& req, const json& j) {
        if (!ctx.updater.state().available) return wsm::http::json_response(409, {{"ok", false}, {"error", "WSMac is up to date."}});
        return install(req, j);
    }, kDefault, true, false});

    r.add({"POST", "/api/vm/compact", [&ctx](const HttpRequest& req, const json& j) {
        HttpResponse resp;
        // Settings > Free up space: done the next time no Mac app is open for a few minutes.
        std::ofstream(ctx.root + "\\runtime\\config\\compact-pending") << "asked\n";
        resp = http_response(200, "OK", "{\"ok\":true,\"scheduled\":true}");
        return resp;
    }, kDefault, true, false});

    r.add({"GET", "/api/setup/frame", [&ctx](const HttpRequest& req, const json& j) {
        HttpResponse resp;
        // L-318: the selected instance's QMP socket (the one being set up), not the default's.
        wsm::core::QmpUnixClient qmp(ctx.runtime.qmp_socket());
        std::string ppm_path = wsm::core::resolve_wsm_root() + "\\cache\\tmp\\wsm_setup_frame.ppm";
        std::string qerr;
        std::vector<uint8_t> bmp;
        if (qmp.capture_screendump_ppm(ppm_path, qerr) && wsm::core::ppm_file_to_bmp_bytes(ppm_path, bmp)) {
            std::string body(reinterpret_cast<const char*>(bmp.data()), bmp.size());
            resp = http_response(200, "OK", body, "image/bmp");
        } else {
            resp = http_response(503, "Service Unavailable", "{\"error\":\"" + json_escape_str(qerr) + "\"}");
        }
        return resp;
    }, kDefault, true, false});

    r.add({"POST", "/api/setup/click", [&ctx](const HttpRequest& req, const json& j) {
        HttpResponse resp;
        const int x = j.at("x").get<int>(), y = j.at("y").get<int>();
        wsm::core::QmpUnixClient qmp(ctx.runtime.qmp_socket());
        bool ok = qmp.send_mouse_click(x, y, "left");
        resp = http_response(200, "OK", std::string("{\"ok\":") + (ok ? "true" : "false") + "}");
        return resp;
    }, kDefault, true, false});

    r.add({"POST", "/api/setup/key", [&ctx](const HttpRequest& req, const json& j) {
        HttpResponse resp;
        const auto qcode = qcode_field(j);
        if (!qcode) return http_response(400, "Bad Request", "{\"ok\":false,\"error\":\"Invalid key.\"}");
        wsm::core::QmpUnixClient qmp(ctx.runtime.qmp_socket());
        bool ok = qmp.send_key_qcode(*qcode);
        resp = http_response(200, "OK", std::string("{\"ok\":") + (ok ? "true" : "false") + "}");
        return resp;
    }, kDefault, true, false});

    r.add({"GET", "/api/setup/telemetry", [&ctx](const HttpRequest& req, const json& j) {
        HttpResponse resp;
        uint64_t disk_bytes = 0;
        std::error_code ec;
        auto disk_p = std::filesystem::path(ctx.runtime.vm_dir() + "\\disk.qcow2");
        if (std::filesystem::exists(disk_p, ec)) disk_bytes = std::filesystem::file_size(disk_p, ec);
        bool has_template = std::filesystem::exists(wsm::core::resolve_wsm_root() + "\\runtime\\templates\\macos-base.qcow2", ec);
        MEMORYSTATUSEX ms{}; ms.dwLength = sizeof(ms); GlobalMemoryStatusEx(&ms);
        std::ostringstream oss;
        oss << "{\"disk_mb\":" << (disk_bytes / (1024ULL * 1024ULL))
            << ",\"host_free_ram_mb\":" << (ms.ullAvailPhys / (1024ULL * 1024ULL))
            << ",\"has_template\":" << (has_template ? "true" : "false") << "}";
        resp = http_response(200, "OK", oss.str());
        return resp;
    }, kDefault, true, false});

    r.add({"POST", "/api/fs/open", serial_job(ctx, fixed_kind("fs-open"), [&ctx](const HttpRequest& req, const json& j) {
        HttpResponse resp;
        // Finder at the Windows drives inside macOS (~/Windows/C, ~/Windows/D ...).
        std::string start_err;
        if (!ctx.share.enabled()) {
            resp = http_response(409, "Conflict", "{\"ok\":false,\"error\":\"Turn on Windows drives in macOS first.\"}");
        } else if (!ctx.runtime.ensure_running(start_err)) {
            resp = http_response(409, "Conflict", "{\"ok\":false,\"error\":\"" + json_escape_str(start_err) + "\"}");
        } else {
            std::thread([&ctx] {
                for (int i = 0; i < 60 && !ctx.streamer.watching(); ++i) Sleep(1000);
                if (ctx.streamer.watching()) ctx.streamer.reveal_windows_drives();
            }).detach();
            resp = http_response(200, "OK", "{\"ok\":true}");
        }
        return resp;
    }), kDefault, true, false});

    r.add({"POST", "/api/dialog/pick-app", as_job(ctx, fixed_kind("pick-app-dialog"), [&ctx](const HttpRequest& req, const json& j) {
        HttpResponse resp;
        std::string picked = pick_macos_file_dialog();
        if (picked.empty()) {
            resp = http_response(200, "OK", "{\"ok\":false,\"cancelled\":true}");
        } else {
            resp = http_response(200, "OK", "{\"ok\":true,\"path\":\"" + json_escape_str(picked) + "\"}");
        }
        return resp;
    }), kDefault, true, false});

    r.add({"GET", "/api/apps", [&ctx](const HttpRequest& req, const json& j) {
        HttpResponse resp;
        std::lock_guard<std::mutex> lock(ctx.apps_mu);
        resp = http_response(200, "OK", ctx.apps.to_json());
        return resp;
    }, kDefault, true, false});

    r.add({"POST", "/api/apps/import", [&ctx](const HttpRequest& req, const json& j) {
        HttpResponse resp;
        const std::string app_path = j.at("path").get<std::string>();
        wsm::runtime::AppBundleInfo info;
        std::string imp_err;
        bool registered;
        { std::lock_guard<std::mutex> lock(ctx.apps_mu); registered = ctx.apps.register_app(app_path, info, imp_err); }
        if (registered) {
            std::string ico_out = wsm::runtime::app_icon_file(wsm::core::resolve_wsm_root(), info.id, ".ico");
            if (!info.icon_path.empty() && !ico_out.empty()) wsm::runtime::convert_icns_to_ico(info.icon_path, ico_out);
            std::string lnk;
            wsm::runtime::create_app_start_menu_shortcut(info.name, info.id, ico_out, lnk);
            resp = http_response(200, "OK", "{\"ok\":true,\"id\":\"" + json_escape_str(info.id) + "\",\"name\":\"" + json_escape_str(info.name) + "\"}");
        } else {
            resp = http_response(400, "Bad Request", "{\"ok\":false,\"error\":\"" + json_escape_str(imp_err) + "\"}");
        }
        return resp;
    }, kDefault, true, false});

    const Handler launch_job = serial_job(ctx, app_launch_kind, [&ctx](const HttpRequest& req, const json& j) {
        HttpResponse resp;
        ++ctx.foreground_requests;
        const std::string app_id = j.at("id").get<std::string>();
        wsm::runtime::AppBundleInfo info;
        if (!find_app(ctx, app_id, info)) {
            resp = http_response(404, "Not Found", "{\"ok\":false,\"error\":\"App not found\"}");
        } else {
            std::string start_err;
            // Opens the app inside the runtime; its windows then appear on the Windows desktop.
            // A paused runtime resumes instantly; a cold one boots, and the open is retried
            // in the background so this request returns at once.
            auto t0 = GetTickCount64();
            const bool was_running = ctx.runtime.status().state == wsm::runtime::RtState::Running;
            ctx.runtime.ensure_running(start_err);
            // Reconnect the window watcher only after a resume/boot. Doing it on every launch
            // dropped and re-created every open window (flicker) and slowed the launch.
            if (!was_running || !ctx.streamer.watching()) ctx.streamer.kick();
            std::string launch_err;
            bool sent = ctx.streamer.launch_app(info.id, launch_err);
            if (!sent) {
                std::string id = info.id;
                std::thread([&ctx, id] {
                    std::string e;
                    for (int i = 0; i < 60 && !ctx.streamer.launch_app(id, e); ++i) Sleep(3000);
                }).detach();
            }
            // Xcode with the default 5 GB: macOS runs out of memory while it indexes or builds
            // and Xcode quits. Point at Settings > Resources.
            std::string hint;
            if (info.id == "com.apple.dt.Xcode") {
                int cpus = 4; uint64_t mib = 5120;
                ctx.runtime.resources(cpus, mib);
                if (mib < 8192) hint = ",\"hint\":\"Xcode works best with at least 8 GB of memory for macOS. You can change this in Settings > Resources.\"";
            }
            resp = http_response(200, "OK",
                                 std::string("{\"ok\":true") + hint + ",\"dispatched\":" + (sent ? "true" : "false") +
                                 ",\"ms\":" + std::to_string(GetTickCount64() - t0) +
                                 ",\"runtime_state\":\"" + std::string(wsm::runtime::rt_state_name(ctx.runtime.status().state)) + "\"}");
        }
        return resp;
    });
    // An unknown app is answered at once; only a real launch becomes a job.
    r.add({"POST", "/api/apps/launch", [&ctx, launch_job](const HttpRequest& req, const json& j) {
        AppBundleInfo info;
        if (!find_app(ctx, j.at("id").get<std::string>(), info))
            return http_response(404, "Not Found", "{\"ok\":false,\"error\":\"App not found\"}");
        return launch_job(req, j);
    }, kDefault, true, false});

    // Apps whose quit macOS did not confirm (L-117): they keep running, e.g. behind a consent
    // prompt. [{"pid","bundle"}]. Force quit is the user's explicit choice and takes only a
    // listed pid.
    r.add({"GET", "/api/apps/quit-unconfirmed", [&ctx](const HttpRequest& req, const json& j) {
        json list = json::array();
        for (const auto& e : ctx.streamer.unconfirmed_quits()) list.push_back({{"pid", e.pid}, {"bundle", e.bundle}});
        return wsm::http::json_response(200, list);
    }, kDefault, false, false});

    r.add({"POST", "/api/apps/force-quit", [&ctx](const HttpRequest& req, const json& j) {
        const auto pid = j.find("pid");
        if (pid == j.end() || !pid->is_number_unsigned() || pid->get<uint64_t>() == 0 || pid->get<uint64_t>() > UINT32_MAX)
            return wsm::http::json_response(400, {{"ok", false}, {"error", "Invalid pid."}});
        std::string err;
        if (!ctx.streamer.force_quit(pid->get<uint32_t>(), err)) return wsm::http::json_response(409, {{"ok", false}, {"error", err}});
        return wsm::http::json_response(200, {{"ok", true}});
    }, kDefault, true, false});

    r.add({"POST", "/api/apps/check", [&ctx](const HttpRequest& req, const json& j) {
        HttpResponse resp;
        // The app was opened but no window came (#155): why, in words the user can act on.
        const std::string app_id = j.at("id").get<std::string>();
        wsm::runtime::AppBundleInfo info;
        if (!find_app(ctx, app_id, info)) {
            resp = http_response(404, "Not Found", "{\"ok\":false,\"error\":\"App not found\"}");
        } else {
            const std::string r = ctx.streamer.check_app(info.bundle_path);
            const std::string reason = r.substr(0, r.find(' '));
            const std::string detail = r.find(' ') == std::string::npos ? "" : r.substr(r.find(' ') + 1);
            std::string msg;
            if (reason == "running") msg = detail == "menu-bar" ? info.name + " is running in the macOS menu bar (it has no window)." : "";
            else if (reason == "arm64") msg = info.name + " is built only for Apple silicon Macs and can't run in WSMac's macOS.";
            else if (reason == "needs-macos") msg = info.name + " needs a newer macOS (" + detail.substr(0, detail.find(' ')) + ") than WSMac's runtime has.";
            else if (reason == "crashed") msg = info.name + " quit while starting (" + detail + "). It may need hardware or a macOS feature WSMac's runtime doesn't have.";
            else if (reason == "damaged") msg = info.name + " looks damaged (" + detail + "). Try adding it again from a fresh download.";
            else if (reason == "missing") msg = info.name + " is no longer installed in macOS. Add it again.";
            else if (reason == "unknown") msg = info.name + " didn't open a window. It may still be starting; try opening it again.";
            resp = http_response(200, "OK", "{\"ok\":true,\"reason\":\"" + json_escape_str(reason) + "\",\"message\":\"" + json_escape_str(msg) + "\"}");
        }
        return resp;
    }, kDefault, true, false});

    r.add({"POST", "/api/apps/remove", [&ctx](const HttpRequest& req, const json& j) {
        HttpResponse resp;
        const std::string app_id = j.at("id").get<std::string>();
        wsm::runtime::AppBundleInfo gone;
        if (find_app(ctx, app_id, gone)) {
            wsm::runtime::remove_app_shortcuts(gone.name, gone.id);
            // Remove the app from the runtime too (only bundles WSM installed in /Applications).
            // Apps that ship with macOS (Safari, …) are only taken off the library.
            if (gone.id.rfind("com.apple.", 0) != 0 &&
                gone.bundle_path.rfind("/Applications/", 0) == 0 && gone.bundle_path.find("..") == std::string::npos &&
                gone.bundle_path.size() > 18 && gone.bundle_path.find('\'') == std::string::npos) {
                std::string b = gone.bundle_path;
                std::thread([&ctx, b] {
                    ctx.streamer.quick("pkill -f '" + b + "/Contents/MacOS/'; sudo rm -rf '" + b + "'", nullptr, 60000);
                }).detach();
            }
            std::error_code rec;
            if (const auto ico = wsm::runtime::app_icon_file(ctx.root, gone.id, ".ico"); !ico.empty()) std::filesystem::remove(ico, rec);
            if (const auto png = wsm::runtime::app_icon_file(ctx.root, gone.id, ".png"); !png.empty()) std::filesystem::remove(png, rec);
        }
        bool removed;
        { std::lock_guard<std::mutex> lock(ctx.apps_mu); removed = ctx.apps.remove_app(app_id); }
        // Taken off on purpose: the app sync mustn't bring it back (Apple's apps stay in macOS;
        // others until their removal there has finished).
        if (removed) std::ofstream(ctx.root + "\\runtime\\config\\hidden-apps.txt", std::ios::app) << app_id << "\n";
        resp = http_response(200, "OK", std::string("{\"ok\":") + (removed ? "true" : "false") + "}");
        return resp;
    }, kDefault, true, false});

    r.add({"POST", "/api/apps/install", [&ctx](const HttpRequest& req, const json& j) {
        HttpResponse resp;
        const std::string file = j.at("path").get<std::string>();
        const auto flag = [&j](const char* key, bool absent) {
            return j.contains(key) && j[key].is_boolean() ? j[key].get<bool>() : absent;
        };
        // accept_license absent = true: the Manager's drop-in accepts Xcode's licence silently,
        // intended behaviour per the owner (Q-P4-2, 2026-12-08). wsmac --xcode-install always sends it.
        uint64_t job = ctx.installer.start(file, flag("open_after", true), flag("accept_license", true), flag("ios_platform", false));
        resp = http_response(job ? 200 : 409, job ? "OK" : "Conflict",
                             job ? "{\"ok\":true,\"job\":" + std::to_string(job) + "}"
                                 : std::string("{\"ok\":false,\"error\":\"Another app is being installed. Try again when it finishes.\"}"));
        return resp;
    }, kDefault, true, false});

    r.add({"POST", "/api/apps/add-builtin", [&ctx](const HttpRequest& req, const json& j) {
        HttpResponse resp;
        // Body {"path"}: an app that ships with macOS, e.g. /Applications/Safari.app.
        std::string app = j.at("path").get<std::string>();
        while (!app.empty() && (app.back() == '\r' || app.back() == '\n' || app.back() == ' ')) app.pop_back();
        uint64_t job = ctx.installer.start_builtin(app, true);
        resp = http_response(job ? 200 : 409, job ? "OK" : "Conflict",
                             job ? "{\"ok\":true,\"job\":" + std::to_string(job) + "}"
                                 : std::string("{\"ok\":false,\"error\":\"WSMac is busy adding another app. Try again when it finishes.\"}"));
        return resp;
    }, kDefault, true, false});

    r.add({"GET", "/api/apps/install/status", [&ctx](const HttpRequest& req, const json& j) {
        HttpResponse resp;
        resp = http_response(200, "OK", ctx.installer.status_json());
        return resp;
    }, kDefault, false, false});

    r.add({"GET", "/api/stream/status", [&ctx](const HttpRequest& req, const json& j) {
        HttpResponse resp;
        resp = http_response(200, "OK", std::string("{\"watching\":") + (ctx.streamer.watching() ? "true" : "false") +
                             ",\"launching\":" + (ctx.streamer.launching() ? "true" : "false") +
                             ",\"setup_active\":" + (ctx.streamer.setup_active() ? "true" : "false") +
                             ",\"setup_needs_attention\":" + (ctx.streamer.setup_needs_attention() ? "true" : "false") +
                             ",\"windows\":" + std::to_string(ctx.streamer.window_count()) +
                             ",\"frames\":" + std::to_string(ctx.streamer.frames_presented()) +
                             ",\"transport\":\"" + (ctx.streamer.vnc_live() ? "vnc" : "screendump") + "\"}");
        return resp;
    }, kDefault, false, false});

    r.add({"GET", "/api/stream/latency", [&ctx](const HttpRequest& req, const json& j) {
        HttpResponse resp;
        resp = http_response(200, "OK", ctx.streamer.latency_json());
        return resp;
    }, kDefault, true, false});

    r.add({"POST", "/api/stream/key", [&ctx](const HttpRequest& req, const json& j) {
        HttpResponse resp;
        // Diagnostics: body = QEMU qcode ("a", "ret"); pressed through the same path as a real key.
        const auto qcode = qcode_field(j);
        if (!qcode) return http_response(400, "Bad Request", "{\"ok\":false,\"error\":\"Invalid key.\"}");
        ctx.streamer.debug_key(*qcode);
        resp = http_response(200, "OK", "{\"ok\":true}");
        return resp;
    }, kDefault, true, false});

    r.add({"GET", "/api/stream/windows", [&ctx](const HttpRequest& req, const json& j) {
        HttpResponse resp;
        resp = http_response(200, "OK", ctx.streamer.debug_json());
        return resp;
    }, kDefault, true, false});

    r.add({"POST", "/api/stream/dump", [&ctx](const HttpRequest& req, const json& j) {
        HttpResponse resp;
        // Body {"window_id"}: runtime window id. Saves the frame last presented for it (diagnostics).
        const json& id_field = j.at("window_id");
        if (!id_field.is_number_unsigned() || id_field.get<uint64_t>() > UINT32_MAX)
            return http_response(400, "Bad Request", "{\"ok\":false}");
        const uint32_t window_id = id_field.get<uint32_t>();
        std::string out = ctx.root + "\\cache\\tmp\\frame-" + std::to_string(window_id) + ".bmp";
        bool ok = ctx.streamer.debug_dump_frame(window_id, out);
        resp = http_response(ok ? 200 : 404, ok ? "OK" : "Not Found", std::string("{\"ok\":") + (ok ? "true" : "false") + "}");
        return resp;
    }, kDefault, true, false});

    r.add({"GET", "/api/windows", [&ctx](const HttpRequest& req, const json& j) {
        HttpResponse resp;
        // Built with nlohmann::json, so window titles are escaped (TD-19).
        json list = json::array();
        for (const auto& w : ctx.compositor.list_windows())
            list.push_back({{"id", w.window_id}, {"pid", w.pid}, {"title", w.title}, {"width", w.width},
                            {"height", w.height}, {"frames", w.frames_presented}});
        resp = wsm::http::json_response(200, list);
        return resp;
    }, kDefault, true, false});

    // Dynamic resources: storage move, disk size, job cancel (docs/superpowers/specs/
    // 2026-12-08-dynamic-resources-design.md, section 8). Checks answer 400/409 before a job starts.
    const auto refuse = [](int status, const std::string& why) { return wsm::http::json_response(status, json{{"ok", false}, {"error", why}}); };
    const auto utf8 = [](const std::filesystem::path& p) {
        const auto s = p.u8string();
        return std::string(reinterpret_cast<const char*>(s.data()), s.size());
    };
    const auto from_utf8 = [](const std::string& s) { return std::filesystem::path(std::u8string(s.begin(), s.end())); };
    const auto share_roots = [&ctx] {
        const std::filesystem::path root(ctx.root);
        std::vector<std::filesystem::path> out;
        for (const auto& e : load_shares(root)) out.push_back(e.path);
        out.push_back(default_share_folder(root));
        return out;
    };
    // The live WebDAV learns a move's folders at once; share_protected_paths adds them at startup.
    const auto protect = [&ctx](const std::vector<std::filesystem::path>& extra) {
        auto p = ctx.share.protected_paths();
        p.insert(p.end(), extra.begin(), extra.end());
        ctx.share.set_protected_paths(std::move(p));
    };
    const auto serial_controlled = [&ctx](const char* kind, std::function<json(wsm::runtime::JobControl&)> work) {
        if (ctx.provisioner.busy()) return busy_response();
        const auto id = ctx.jobs.start_controlled(kind, std::move(work), true);
        if (id == 0) return busy_response();
        return wsm::http::json_response(202, {{"ok", true}, {"job", id}});
    };
    const auto running_here = [&ctx] { return wsm::runtime::running_instance(ctx.root); };

    r.add({"GET", "/api/settings/storage", [&ctx, utf8, from_utf8, running_here](const HttpRequest& req, const json& j) {
        const std::filesystem::path root(ctx.root);
        const auto path = wsm::runtime::runtime_storage_path(root);
        ULARGE_INTEGER free{};
        GetDiskFreeSpaceExW(path.c_str(), &free, nullptr, nullptr);
        json move = nullptr;
        if (const auto jn = wsm::runtime::read_move_journal(root))
            move = {{"state", jn->at("state")}, {"from", jn->value("from", "")}, {"to", jn->at("to")},
                    {"proven", jn->value("proven", false)}, {"old_copy_bytes", jn->value("old_copy_bytes", 0ull)}};
        // Instances registered outside the storage (imported in place) are not moved.
        json not_moved = json::array();
        std::string out;
        if (ctx.runtime.list_vms(out)) {
            const auto list = json::parse(out, nullptr, false);
            const auto vms = (root / "runtime" / "reims-ctl" / "vms").lexically_normal();
            if (list.is_array())
                for (const auto& v : list)
                    if (v.is_object() && v.contains("dir") && v["dir"].is_string() &&
                        _wcsicmp(from_utf8(v["dir"].get<std::string>()).lexically_normal().parent_path().c_str(), vms.c_str()) != 0)
                        not_moved.push_back(v.value("name", ""));
        }
        const auto running = running_here();
        return wsm::http::json_response(200, json{{"ok", true}, {"path", utf8(path)}, {"used_bytes", wsm::runtime::storage_used_bytes(root)},
                                                  {"free_bytes", free.QuadPart}, {"running", running ? json(*running) : json(nullptr)},
                                                  {"move", move}, {"not_moved", not_moved}});
    }, 30s, true, false});

    r.add({"POST", "/api/settings/storage/move", [&ctx, refuse, from_utf8, share_roots, protect, serial_controlled, running_here](
                                                     const HttpRequest& req, const json& j) {
        // D1: a location per instance and external drives come later, as these optional fields.
        if (j.contains("instance") || j.contains("allow_removable")) return refuse(400, "Not supported yet.");
        const std::filesystem::path root(ctx.root);
        std::optional<std::filesystem::path> dest;
        if (j.contains("destination")) {
            if (!j["destination"].is_string() || j["destination"].get<std::string>().empty()) return refuse(400, "destination must be a folder path.");
            dest = from_utf8(j["destination"].get<std::string>());
        }
        if (const auto running = running_here()) return refuse(409, wsm::runtime::one_vm_message(*running));
        if (wsm::runtime::read_move_journal(root)) return refuse(409, "A storage move is already in progress. Resume it or roll it back.");
        if (dest)
            if (const auto why = wsm::runtime::check_move_destination(root, *dest, share_roots(), wsm::runtime::real_move_env()); !why.empty())
                return refuse(400, why);
        return serial_controlled("storage-move", [&ctx, dest, from_utf8, share_roots, protect](wsm::runtime::JobControl& c) -> json {
            const std::filesystem::path root(ctx.root);
            auto picked = dest;
            if (!picked) {
                const auto s = ctx.pick_folder ? ctx.pick_folder() : pick_storage_folder();
                if (s.empty()) return {{"ok", false}, {"cancelled", true}};
                picked = from_utf8(s);
            }
            protect({picked->lexically_normal() / "WSMac-Runtime", wsm::runtime::runtime_storage_path(root)});
            return wsm::runtime::move_storage(root, *picked, share_roots(), wsm::runtime::real_move_env(), &c);
        });
    }, kDefault, true, false});

    r.add({"POST", "/api/settings/storage/move/resume", [&ctx, refuse, protect, serial_controlled, running_here](const HttpRequest& req, const json& j) {
        const std::filesystem::path root(ctx.root);
        const auto jn = wsm::runtime::read_move_journal(root);
        if (!jn || jn->at("state") == "switched") return refuse(409, "There is no unfinished storage move.");
        if (const auto running = running_here()) return refuse(409, wsm::runtime::one_vm_message(*running));
        protect(wsm::runtime::move_protected_paths(root));
        return serial_controlled("storage-move", [&ctx](wsm::runtime::JobControl& c) {
            return wsm::runtime::resume_move(std::filesystem::path(ctx.root), wsm::runtime::real_move_env(), &c);
        });
    }, kDefault, true, false});

    r.add({"POST", "/api/settings/storage/move/rollback", [&ctx, refuse, serial_controlled](const HttpRequest& req, const json& j) {
        const auto jn = wsm::runtime::read_move_journal(std::filesystem::path(ctx.root));
        if (!jn || (jn->at("state") != "copying" && jn->at("state") != "copied"))
            return refuse(409, "Only a move that has not switched to the new location can be rolled back.");
        return serial_controlled("storage-move", [&ctx](wsm::runtime::JobControl&) {
            return wsm::runtime::rollback_move(std::filesystem::path(ctx.root));
        });
    }, kDefault, true, false});

    r.add({"POST", "/api/settings/storage/cleanup", [&ctx, refuse, serial_controlled](const HttpRequest& req, const json& j) {
        const auto jn = wsm::runtime::read_move_journal(std::filesystem::path(ctx.root));
        if (!jn || jn->at("state") != "switched") return refuse(409, "There is no old copy to delete.");
        if (!jn->value("proven", false)) return refuse(409, "Start macOS once from the new location first.");
        return serial_controlled("storage-cleanup", [&ctx](wsm::runtime::JobControl&) {
            return wsm::runtime::cleanup_move(std::filesystem::path(ctx.root));
        });
    }, kDefault, true, false});

    r.add({"POST", "/api/jobs/cancel", [&ctx, refuse](const HttpRequest& req, const json& j) {
        if (!j.contains("id") || !j["id"].is_number_unsigned() || j["id"].get<uint64_t>() == 0) return refuse(400, "Invalid job id.");
        switch (ctx.jobs.cancel(j["id"].get<uint64_t>())) {
            case wsm::runtime::JobRunner::Cancel::Ok: return wsm::http::json_response(200, json{{"ok", true}});
            case wsm::runtime::JobRunner::Cancel::Unknown: return refuse(404, "Unknown job.");
            case wsm::runtime::JobRunner::Cancel::NotCancellable: break;
        }
        return refuse(409, "This job can't be cancelled now.");
    }, kDefault, false, false});

    const auto selected_disk = [&ctx] { return ctx.runtime.current().vm_dir() / "disk.qcow2"; };
    const auto drive_free = [&ctx](const std::filesystem::path& dir) {
        ULARGE_INTEGER free{};
        std::error_code ec;
        const auto where = std::filesystem::exists(dir, ec) ? dir : wsm::runtime::runtime_storage_path(std::filesystem::path(ctx.root));
        return GetDiskFreeSpaceExW(where.c_str(), &free, nullptr, nullptr) ? free.QuadPart : 0ull;
    };

    r.add({"GET", "/api/settings/disk", [&ctx, guest_command, selected_disk, drive_free, running_here](const HttpRequest& req, const json& j) {
        const auto vm = ctx.runtime.current();
        const auto disk = selected_disk();
        std::error_code ec;
        const uint64_t virt = wsm::runtime::qcow2_virtual_size(disk).value_or(0);
        uint64_t file = std::filesystem::file_size(disk, ec);
        if (ec) file = 0;
        const bool running = running_here() == vm.name;
        // D4: the guest's own numbers while it is connected; the file's size is a lower bound.
        std::optional<uint64_t> guest_used;
        std::string out;
        if (running && guest_command("df -k /System/Volumes/Data", &out) == 0) guest_used = wsm::runtime::parse_df_used(out);
        const uint64_t used = guest_used.value_or(file);
        return wsm::http::json_response(200, json{
            {"ok", true}, {"instance", vm.name}, {"virtual_bytes", virt}, {"file_bytes", file}, {"used_bytes", used},
            {"used_source", guest_used ? "guest" : "host"}, {"nearly_full", wsm::runtime::disk_nearly_full(used, virt)},
            {"host_free_bytes", drive_free(vm.vm_dir())},
            {"max_bytes", load_wsmac_config(wsmac_config_path()).max_disk_bytes}, {"running", running},
            {"grow_pending", std::filesystem::exists(vm.vm_dir() / "disk-grow-pending", ec)},
            {"grow_failed", std::filesystem::exists(vm.vm_dir() / "disk-grow-failed", ec)}});
    }, 30s, false, false});

    r.add({"POST", "/api/settings/disk", [&ctx, refuse, selected_disk, drive_free, running_here, move_wait](const HttpRequest& req, const json& j) {
        if (auto w = move_wait()) return *w;
        if (!j.contains("size_gib") || !j["size_gib"].is_number_integer() || j["size_gib"].get<long long>() <= 0 ||
            j["size_gib"].get<long long>() > (1ll << 26))
            return refuse(400, "size_gib must be a whole number of GB.");
        if (j.contains("restart") && !j["restart"].is_boolean()) return refuse(400, "restart must be true or false.");
        const bool restart = j.value("restart", false);
        const auto vm = ctx.runtime.current();
        std::error_code ec;
        if (std::filesystem::exists(vm.setup_running(), ec)) return refuse(409, "macOS is still being set up.");
        const auto virt = wsm::runtime::qcow2_virtual_size(selected_disk());
        if (!virt) return refuse(409, "The macOS disk wasn't found.");
        const uint64_t bytes = static_cast<uint64_t>(j["size_gib"].get<long long>()) << 30;
        if (const auto why = wsm::runtime::disk_grow_error(*virt, bytes, load_wsmac_config(wsmac_config_path()).max_disk_bytes); !why.empty())
            return refuse(400, why);
        if (running_here() == vm.name && !restart) return refuse(409, "Stop macOS first, or let WSMac restart it.");
        if (ctx.provisioner.busy()) return busy_response();
        uint64_t file = std::filesystem::file_size(selected_disk(), ec);
        if (ec) file = 0;
        // D4: allowed, but the drive could fill up before macOS does, which pauses macOS.
        const bool overcommit = bytes - file > drive_free(vm.vm_dir());
        const std::string name = vm.name;
        const auto id = ctx.jobs.start("disk-resize", [&ctx, bytes, restart, overcommit, name] {
            wsm::runtime::RestartSteps s;
            s.running = [&ctx, name] { return wsm::runtime::running_instance(ctx.root) == name; };
            s.stop = [&ctx](std::string& e) { return ctx.runtime.shutdown(e); };
            s.apply = [&ctx, bytes](std::string& e) { return ctx.runtime.grow_disk(bytes, e); };
            s.undo = [](std::string&) { return true; };   // a failed grow changed nothing
            s.start = [&ctx](std::string& e) { return ctx.runtime.ensure_running(e); };
            json out = wsm::runtime::apply_change(s, restart);
            if (out.at("ok") == true) {
                out.erase("restart_needed");
                out["virtual_bytes"] = bytes;
                out["warn_overcommit"] = overcommit;
            }
            return out;
        }, true);
        if (id == 0) return busy_response();
        return wsm::http::json_response(202, json{{"ok", true}, {"job", id}});
    }, kDefault, true, false});

    // P4 M4.1: the Command Line Tools and MacPorts (L-405). Installing them accepts Apple's licence, so the
    // request must say so; only wsmac --devtools --accept-license sends it.
    r.add({"POST", "/api/devtools/install", [&ctx](const HttpRequest& req, const json& j) {
        if (!j.is_object() || !j.contains("accept_license") || !j["accept_license"].is_boolean() || !j["accept_license"].get<bool>())
            return wsm::http::json_response(400, json{{"ok", false}, {"error",
                "Installing the developer tools accepts Apple's Command Line Tools licence. Run again with --accept-license."}});
        if (ctx.provisioner.busy()) return busy_response();
        const uint64_t id = ctx.jobs.start_controlled("devtools", [&ctx](wsm::runtime::JobControl& c) -> json {
            const auto raw = read_file_text(ctx.root + "\\src\\wsm-guest\\agent\\wsmac-devtools.sh");
            std::string script;   // without CR: a CRLF checkout must not reach sh
            std::copy_if(raw.begin(), raw.end(), std::back_inserter(script), [](char ch) { return ch != '\r'; });
            if (script.empty()) return {{"ok", false}, {"error", "wsmac-devtools.sh is missing from this WSMac install."}};
            const auto cfg = load_wsmac_config(wsmac_config_path());
            std::string in;
            try {
                in = devtools_stdin(script, kPortPin, proxy_env(effective_proxy(cfg.proxy_mode, cfg.proxy_server, cfg.proxy_bypass, read_host_proxy)), true);
            } catch (const std::invalid_argument& e) {
                return {{"ok", false}, {"error", std::string("The proxy setting can't be sent to macOS: ") + e.what()}};
            }
            std::vector<std::string> lines;
            const auto on_line = [&](const std::string& l) {
                keep_devtools_line(lines, l);
                if (l.rfind("STAGE ", 0) == 0) c.progress(0, l.substr(6));
            };
            int rc = -1;
            if (ctx.guest_script) rc = ctx.guest_script(in, kDevtoolsTimeoutMs, on_line);
            else if (ctx.streamer.watching()) rc = run_guest_script(guest_ssh_for_root(ctx.root), in, kDevtoolsTimeoutMs, on_line);
            if (rc == -1) return {{"ok", false}, {"error", "Start macOS first."}};
            if (rc == kGuestScriptTimedOut)   // L-405: ssh is cut, but softwareupdate in macOS goes on
                return {{"ok", false}, {"error", "The developer tools install took longer than 3 hours, so WSMac stopped waiting. "
                                                 "softwareupdate may still be running in macOS: run wsmac --devtools --accept-license again later."}};
            const auto r = devtools_result(rc, lines);
            if (!r.ok) return {{"ok", false}, {"error", r.error}};
            std::error_code ec;
            const auto dir = ctx.runtime.current().config_dir();
            std::filesystem::create_directories(dir, ec);
            std::ofstream(dir / "devtools", std::ios::binary | std::ios::trunc) << r.line << "\n";
            return {{"ok", true}, {"clt", r.clt}, {"port", r.port}};
        }, true);
        if (id == 0) return busy_response();
        return wsm::http::json_response(202, json{{"ok", true}, {"job", id}});
    }, kDefault, true, false});

    // P4 K1: an identity or profile into the guest's login keychain, and a keychain unlock for
    // codesign over ssh. Passwords travel on ssh's stdin only (D-9); the keychain password is the
    // runtime password, which never leaves the host otherwise.
    const auto keychain_job = [&ctx](std::function<std::string(const std::string& script, const std::string& kc_password)> make_stdin) {
        return [&ctx, make_stdin]() -> json {
            const auto raw = read_file_text(ctx.root + "\\src\\wsm-guest\\agent\\wsmac-keychain.sh");
            std::string script;   // without CR: a CRLF checkout must not reach sh
            std::copy_if(raw.begin(), raw.end(), std::back_inserter(script), [](char ch) { return ch != '\r'; });
            if (script.empty()) return {{"ok", false}, {"error", "wsmac-keychain.sh is missing from this WSMac install."}};
            std::string kc, why;
            if (!read_runtime_password(ctx.root, kc, why)) return {{"ok", false}, {"error", "The macOS account password is not available: " + why}};
            std::string in;
            try { in = make_stdin(script, kc); } catch (const std::invalid_argument& e) { return {{"ok", false}, {"error", e.what()}}; }
            std::string result, error;
            const auto on_line = [&](const std::string& l) {
                if (l.rfind("KEYCHAIN ", 0) == 0) result = l.substr(9);
                if (l.rfind("ERROR ", 0) == 0) error = l.substr(6);
            };
            int rc = -1;
            if (ctx.guest_script) rc = ctx.guest_script(in, 120000, on_line);
            else if (ctx.streamer.watching()) rc = run_guest_script(guest_ssh_for_root(ctx.root), in, 120000, on_line);
            if (rc == -1) return {{"ok", false}, {"error", "Start macOS first."}};
            if (rc != 0 || result.empty()) return {{"ok", false}, {"error", error.empty() ? "The keychain step failed (exit " + std::to_string(rc) + ")." : error}};
            return {{"ok", true}, {"result", result}};
        };
    };
    r.add({"POST", "/api/keychain/import", [&ctx, keychain_job](const HttpRequest& req, const json& j) {
        const auto f = j.find("file");
        const auto p = f != j.end() && f->is_string() ? std::filesystem::u8path(f->get<std::string>()) : std::filesystem::path();
        const auto kind = keychain_item_kind(p);
        if (!kind || !p.is_absolute())
            return wsm::http::json_response(400, json{{"ok", false}, {"error", "Give the full path of a .p12, .pfx, .mobileprovision or .provisionprofile file."}});
        std::error_code ec;
        const auto size = std::filesystem::file_size(p, ec);
        if (ec || !std::filesystem::is_regular_file(p, ec))
            return wsm::http::json_response(400, json{{"ok", false}, {"error", "That file couldn't be found."}});
        if (size > kKeychainFileMax) return wsm::http::json_response(400, json{{"ok", false}, {"error", "The file is larger than 1 MiB."}});
        const auto pw = j.find("password");
        const std::string password = pw != j.end() && pw->is_string() ? pw->get<std::string>() : std::string();
        if (ctx.provisioner.busy()) return busy_response();
        std::string bytes;
        {
            std::ifstream in(p, std::ios::binary);
            bytes.assign(std::istreambuf_iterator<char>(in), {});
        }
        const uint64_t id = ctx.jobs.start("keychain", keychain_job([kind, bytes, password](const std::string& script, const std::string& kc) {
            return keychain_stdin(script, *kind, bytes, password, kc);
        }), true);
        if (id == 0) return busy_response();
        return wsm::http::json_response(202, json{{"ok", true}, {"job", id}});
    }, kDefault, true, false});
    r.add({"POST", "/api/keychain/unlock", [&ctx, keychain_job](const HttpRequest& req, const json& j) {
        if (ctx.provisioner.busy()) return busy_response();
        const uint64_t id = ctx.jobs.start("keychain", keychain_job([](const std::string& script, const std::string& kc) {
            return keychain_unlock_stdin(script, kc);
        }), true);
        if (id == 0) return busy_response();
        return wsm::http::json_response(202, json{{"ok", true}, {"job", id}});
    }, kDefault, true, false});

    // P5 Q1 (L-12): quit WSMac from the command line, as the tray's Quit does (the guest shuts
    // down first). Token and Host checks as every route; the reply goes out before the exit.
    r.add({"POST", "/api/quit", [&ctx](const HttpRequest& req, const json& j) {
        if (!ctx.request_quit) return wsm::http::json_response(501, json{{"ok", false}, {"error", "Quit is not available."}});
        ctx.request_quit();
        return wsm::http::json_response(202, json{{"ok", true}});
    }, kDefault, false, false});

    r.add({"GET", "/api/jobs", [&ctx](const HttpRequest& req, const json& j) {
        const auto id_text = wsm::http::query_param(req.query, "id");
        uint64_t id = 0;
        bool valid = id_text && !id_text->empty() && id_text->size() <= 19;
        for (char c : id_text.value_or("")) valid = valid && c >= '0' && c <= '9';
        if (valid) id = std::stoull(*id_text);
        if (!valid || id == 0) return http_response(400, "Bad Request", "{\"ok\":false,\"error\":\"Invalid job id.\"}");
        const auto status = ctx.jobs.status(id);
        if (!status) return http_response(404, "Not Found", "{\"ok\":false,\"error\":\"Unknown job.\"}");
        return wsm::http::json_response(200, *status);
    }, kDefault, false, false});
}

} // namespace wsm::runtime
