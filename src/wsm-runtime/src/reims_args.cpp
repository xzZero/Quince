#include "wsm/reims_args.hpp"

#include "wsm/qemu_extra_args.hpp"
#include "wsm/reims_contract.hpp"
#include "wsm/runtime_sockets.hpp"

#include <stdexcept>

namespace wsm::runtime {
namespace {

const std::string& checked_name(const VmPaths& vm) {
    if (!valid_instance_name(vm.name)) throw std::invalid_argument("invalid instance name");
    return vm.name;
}

std::string no_quote(std::string s) {
    if (s.find('"') != std::string::npos) throw std::invalid_argument("a path holds a double quote");
    return s;
}

} // namespace

std::string extra_args_value(const ExtraArgs& e) {
    std::string out;
    auto add = [&out](const std::string& part) { out += (out.empty() ? "" : " ") + part; };
    const std::string payload = e.payload_dir.empty() ? std::string() : no_quote(e.payload_dir.string());
    const std::string sockets = no_quote(e.socket_dir);
    if (!sockets.empty()) add(wsmac_qemu_extra_args(sockets, e.disk_direct));   // already sets the 32 MiB L2 cache
    if (e.install_io) {
        if (sockets.empty()) add("-set drive.disk.l2-cache-size=32M");
        add("-set drive.disk.cache.no-flush=on");
    }
    if (!payload.empty()) add(payload_extra_args(payload));
    if (e.no_display) add("-display none");
    return out;
}

std::vector<std::string> extra_args_list(const ExtraArgs& e) {
    const std::string v = extra_args_value(e);
    std::vector<std::string> out;
    std::string word;
    bool in_word = false, quoted = false;
    for (size_t i = 0; i < v.size(); ++i) {
        const char c = v[i];
        if (quoted) { if (c == '\'') quoted = false; else word += c; continue; }
        if (c == ' ') { if (in_word) out.push_back(word); word.clear(); in_word = false; continue; }
        in_word = true;
        if (c == '\'') quoted = true;
        else if (c == '\\' && i + 1 < v.size()) word += v[++i];
        else word += c;
    }
    if (in_word) out.push_back(word);
    return out;
}

std::string create_args(const VmPaths& vm, std::string_view macos_slug, const std::optional<std::filesystem::path>& installer,
                        uint64_t memory_mib, int cpus, int ssh_port, std::string_view graphics, bool network) {
    std::string a = "create " + checked_name(vm);
    // reims-ctl: --macos conflicts with --installer; --offline needs --macos.
    if (installer) a += " --installer \"" + no_quote(installer->string()) + "\"";
    else a += " --macos " + std::string(macos_slug) + " --offline";
    return a + " --memory " + std::to_string(memory_mib) + "M --cpus " + std::to_string(cpus) +
           " --ssh-port " + std::to_string(ssh_port) + " --graphics " + std::string(graphics) +
           // An online installer (Apple's recovery image) downloads macOS from Apple's servers.
           " --network " + (network ? "true" : "false") + " --audio false";
}

std::string set_extra_args(const VmPaths& vm, const ExtraArgs& e) {
    return "set " + checked_name(vm) + " --extra-args \"" + extra_args_value(e) + "\"";
}

std::string set_gpu_args(const VmPaths& vm, std::string_view gpu) {
    for (char c : gpu)
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'))) throw std::invalid_argument("bad GPU choice");
    return "set " + checked_name(vm) + " --gpu " + std::string(gpu.empty() ? "auto" : gpu);
}

std::string set_ssh_port_args(const VmPaths& vm, int port) {
    if (port < 1 || port > 65535) throw std::invalid_argument("bad SSH port");
    return "set " + checked_name(vm) + " --ssh-port " + std::to_string(port);
}

std::string set_graphics_args(const VmPaths& vm, std::string_view graphics) {
    if (graphics != "reims-vgpu" && graphics != "vmware-svga") return {};
    return "set " + checked_name(vm) + " --graphics " + std::string(graphics);
}

std::string delete_args(const VmPaths& vm, bool keep_files) {
    return "delete " + checked_name(vm) + (keep_files ? " --keep-files" : "") + " --yes";
}

ReimsVersion check_reims_version(std::string_view out) {
    while (!out.empty() && (out.back() == '\n' || out.back() == '\r' || out.back() == ' ')) out.remove_suffix(1);
    if (out.empty()) return ReimsVersion::Missing;
    return out == kReimsCtlVersion ? ReimsVersion::Match : ReimsVersion::Mismatch;
}

} // namespace wsm::runtime
