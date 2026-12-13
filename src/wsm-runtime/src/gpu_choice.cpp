#include "wsm/gpu_choice.hpp"

#include "wsm/reims_args.hpp"
#include "wsm/runtime_host.hpp"
#include "wsm/vm_toml.hpp"

#include <fstream>
#include <iterator>
#include <regex>
#include <sstream>
#include <system_error>

namespace fs = std::filesystem;

namespace wsm::runtime {

std::vector<GpuInfo> parse_reims_gpus(std::string_view out) {
    static const std::regex line(R"(^\s*(\d+)\. (.+?)  \[([0-9a-fA-F]{4}:[0-9a-fA-F]{4})\])");
    std::vector<GpuInfo> gpus;
    size_t pos = 0;
    while (pos < out.size()) {
        size_t end = out.find('\n', pos);
        if (end == std::string_view::npos) end = out.size();
        std::string l(out.substr(pos, end - pos));
        if (!l.empty() && l.back() == '\r') l.pop_back();
        std::smatch m;
        if (std::regex_search(l, m, line)) gpus.push_back({std::stoi(m[1].str()), m[2].str(), m[3].str()});
        pos = end + 1;
    }
    return gpus;
}

bool gpu_refused(std::string_view log) {
    return log.find("rvg_graphics_device_create") != std::string_view::npos ||
           log.find("InvalidDescriptor(DeviceDescription") != std::string_view::npos;
}

bool gpu_lost_after(std::string_view log, bool lost) {
    for (size_t pos = 0; pos < log.size();) {
        size_t end = log.find('\n', pos);
        if (end == std::string_view::npos) end = log.size();
        const auto line = log.substr(pos, end - pos);
        if (line.rfind("reims-ctl ", 0) == 0 && line.find(" started ") != std::string_view::npos) lost = false;
        else if (line.find("nothing makes the device again") != std::string_view::npos) lost = true;
        pos = end + 1;
    }
    return lost;
}

std::optional<int> next_gpu(const std::vector<GpuInfo>& gpus, std::optional<int> failed) {
    if (!failed) return gpus.empty() ? std::nullopt : std::optional<int>(gpus.front().index);
    for (size_t i = 0; i + 1 < gpus.size(); ++i)
        if (gpus[i].index == *failed) return gpus[i + 1].index;
    return std::nullopt;
}

std::optional<int> selected_gpu(const std::vector<GpuInfo>& gpus, std::string_view select) {
    for (const auto& g : gpus)
        if (!select.empty() && g.ids == select) return g.index;
    return std::nullopt;
}

std::string reims_gpu_line(std::string_view listing, std::string_view select) {
    const auto gpus = parse_reims_gpus(listing);
    const auto pinned = selected_gpu(gpus, select);
    const auto index = pinned ? pinned : next_gpu(gpus, std::nullopt);
    for (const auto& g : gpus)
        if (index && g.index == *index)
            return "GPU for reims-vgpu: " + g.name + " [" + g.ids + "] (reims-ctl GPU " + std::to_string(g.index) +
                   (pinned ? ", set for this VM)" : ", automatic choice)");
    return "GPU for reims-vgpu: none listed by reims-ctl gpus";
}

namespace {

// What QEMU appended to qemu.log since `from` (reims-ctl appends one block per start).
std::string log_since(const fs::path& file, std::uintmax_t from) {
    std::ifstream f(file, std::ios::binary);
    if (!f) return {};
    f.seekg(static_cast<std::streamoff>(from));
    return std::string(std::istreambuf_iterator<char>(f), {});
}

} // namespace

std::string reims_failure_reason(const std::string& out) {
    static const std::string prefix = "reims-ctl: ";
    std::string reason;
    std::istringstream in(out);
    for (std::string line; std::getline(in, line);) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.size() > prefix.size() && line.compare(0, prefix.size(), prefix) == 0) reason = line.substr(prefix.size(), 300);
    }
    return reason;
}

bool start_with_gpu_fallback(const VmPaths& vm, const ReimsCall& reims, const std::function<void(const std::string&)>& log,
                             std::string& out, std::string& err) {
    const fs::path qemu_log = qemu_log_path(vm.vm_dir().string());   // reims-ctl writes <vm>/logs/qemu.log (L-220)
    auto start = [&] {
        std::error_code ec;
        const auto size = fs::file_size(qemu_log, ec);
        out.clear();
        if (reims("start " + vm.name, &out) == 0) return true;
        out += "\n" + log_since(qemu_log, ec ? 0 : size);
        return false;
    };
    if (start()) return true;
    if (!gpu_refused(out)) return false;
    std::string listing;
    reims("gpus", &listing);
    const auto gpus = parse_reims_gpus(listing);
    auto name_of = [&](std::optional<int> i) {
        for (const auto& g : gpus)
            if (i && g.index == *i) return g.name;
        return std::string("(automatic choice)");
    };
    std::optional<int> current = selected_gpu(gpus, read_vm_toml(vm.vm_toml()).value_or(VmToml{}).gpu);
    std::string refused;
    for (;;) {
        if (current) refused += (refused.empty() ? "" : ", ") + name_of(current);
        const auto next = next_gpu(gpus, current);
        if (!next) {
            err = "No GPU on this PC worked for macOS graphics: " + (refused.empty() ? name_of(std::nullopt) : refused) +
                  ". Save a diagnostic report.";
            return false;
        }
        log("GPU " + name_of(current) + " refused; using " + name_of(next));
        if (reims(set_gpu_args(vm, std::to_string(*next)), nullptr) != 0) return false;
        current = next;
        if (start()) return true;
        if (!gpu_refused(out)) return false;
    }
}

} // namespace wsm::runtime
