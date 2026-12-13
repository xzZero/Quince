#pragma once
// The VM's GPU (TD-52): reims-ctl's GPU list, QEMU's refusal of a GPU, and the fallback to the
// next GPU when a start is refused (the GTX 1050 Ti before the Pascal fix, L-01).
#include "wsm/vm_paths.hpp"

#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace wsm::runtime {

struct GpuInfo {
    int index = 0;       // reims-ctl's number, from 1 (`set <vm> --gpu <index>`)
    std::string name;
    std::string ids;     // "vvvv:dddd", as vm.toml's [gpu] select names it
};

// `reims-ctl gpus`: one line per GPU, " 1. <name>  [vvvv:dddd]  <driver file>" (cli.rs gpus).
std::vector<GpuInfo> parse_reims_gpus(std::string_view out);

// QEMU's or metal2vulkan's refusal of the GPU, in reims-ctl's start output or qemu.log.
bool gpu_refused(std::string_view log);

// P7 (Xid 13): whether reims has lost its GPU device for good, after the qemu.log text `log` (whole
// lines). `lost` is the answer for the text before it. reims's loss line ("nothing makes the device
// again") sets it; reims-ctl's "reims-ctl <ver> started <vm> at ..." line, at each start, clears it.
bool gpu_lost_after(std::string_view log, bool lost);

// The GPU after `failed` in reims-ctl's order; the first one when `failed` is empty (the
// automatic choice); nullopt when none is left.
std::optional<int> next_gpu(const std::vector<GpuInfo>& gpus, std::optional<int> failed);

// The listed GPU a vm.toml [gpu] select names; nullopt for the automatic choice or an unlisted one.
std::optional<int> selected_gpu(const std::vector<GpuInfo>& gpus, std::string_view select);

// Quince L-116: provision.log's line for the GPU reims-vgpu uses, from `reims-ctl gpus`: the one the VM's
// vm.toml [gpu] select names when listed, else reims-ctl's automatic choice (its first: discrete first).
std::string reims_gpu_line(std::string_view listing, std::string_view select);

using ReimsCall = std::function<int(const std::string& args, std::string* out)>;

// `start <vm>`; while QEMU refuses the GPU, pins the next one (`set <vm> --gpu <n>`, kept for
// later starts) and starts again, each GPU at most once. True when a start succeeded. False with
// `err` set when every GPU was refused; false with `err` empty for any other failure (`out` holds
// the last start's output for the caller's own message).
bool start_with_gpu_fallback(const VmPaths& vm, const ReimsCall& reims, const std::function<void(const std::string&)>& log,
                             std::string& out, std::string& err);

// The text of the last "reims-ctl: " line in a failed start's output (at most 300 characters), or
// "" (L-320: "the firmware ...OVMF_CODE.fd is missing" was only in runtime.log).
std::string reims_failure_reason(const std::string& out);

} // namespace wsm::runtime
