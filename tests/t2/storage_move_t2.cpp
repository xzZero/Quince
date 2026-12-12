// T2 harness for the storage move (L-321): runs the same job bodies wsmacd runs
// (move_storage, resume_move, rollback_move, cleanup_move with real_move_env) on an isolated
// data root, without the service, so it can run beside the owner's quinced. Not a CTest test: it
// fills gigabytes on real drives. Build: cmake --build <build> --target storage_move_t2.
//
//   storage_move_t2 setup    <root> <storage> <MiB per big file>
//   storage_move_t2 move     <root> <folder> [crash=<step>:<n>] [cancel=<percent>]
//   storage_move_t2 resume   <root> [crash=<step>:<n>]
//   storage_move_t2 rollback <root>
//   storage_move_t2 prove    <root>     (the first sign-in: mark_move_proven, with this process as
//                                        move-a's QEMU holding its disk from the new place open)
//   storage_move_t2 cleanup  <root>     ("Delete old copy")
//   storage_move_t2 state    <root>
// crash=<step>:<n> ends the process (SIGKILL) at the n-th MoveEnv::keep_going call for <step>
// ("file", "copied", "switching", "link-dir", "link"), as a crash or power loss would.
#include "wsm/job_runner.hpp"
#include "wsm/runtime_storage.hpp"
#include "wsm/share_policy.hpp"
#include "wsm/storage_move.hpp"

#include <signal.h>
#include <unistd.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;
using nlohmann::json;
using namespace wsm::runtime;

namespace {

void fill(const fs::path& p, uint64_t mib, uint64_t seed) {
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    std::vector<uint64_t> buf((1u << 20) / 8);
    for (uint64_t m = 0; m < mib; ++m) {
        for (auto& w : buf) { seed ^= seed << 13; seed ^= seed >> 7; seed ^= seed << 17; w = seed; }   // xorshift: not compressible
        out.write(reinterpret_cast<const char*>(buf.data()), static_cast<std::streamsize>(buf.size() * 8));
    }
}

int setup(const fs::path& root, const fs::path& storage, uint64_t mib) {
    // What setup's select_runtime_storage leaves, without its 59.7 GB free-space check.
    if (fs::exists(storage) && !fs::is_empty(storage)) { std::cerr << storage << " is not empty\n"; return 1; }
    const fs::path links[3] = {root / "runtime/reims-ctl/vms", root / "runtime/reims-ctl/installers", root / "cache/tmp"};
    const char* names[3] = {"vms", "installers", "tmp"};
    for (int i = 0; i < 3; ++i) {
        fs::create_directories(storage / names[i]);
        fs::create_directories(links[i].parent_path());
        if (!make_storage_link(links[i], storage / names[i])) { std::cerr << "make_storage_link " << links[i] << " failed\n"; return 1; }
    }
    fs::create_directories(root / "runtime/config");
    std::ofstream(root / "runtime/config/storage-path.txt") << storage.string() << "\n";
    const auto vms = root / "runtime/reims-ctl/vms", inst = root / "runtime/reims-ctl/installers";
    for (const char* name : {"move-a", "move-b"}) {
        const auto vm = vms / name;
        fs::create_directories(vm / "logs");
        std::ofstream(vm / "vm.toml") << "name = \"" << name << "\"\n";
        std::ofstream(vm / "wsm-installed") << "1\n";
        std::ofstream(vm / "qemu.pid") << "0";        // never copied
        std::ofstream(vm / "qmp.sock") << "";         // never copied
        std::ofstream(vm / "logs/runtime.log") << "log of " << name << "\n";
        fill(vm / "OVMF_VARS.fd", 1, 3);
    }
    fill(vms / "move-a/disk.qcow2", mib * 2, 11);
    fill(vms / "move-b/disk.qcow2", mib, 13);
    fill(inst / "macOS-test-offline-installer.img", mib, 17);
    std::ofstream(inst / ".lock") << "";
    std::ofstream(root / "cache/tmp/scratch.txt") << "temp, not moved\n";
    // A link a user might leave inside a VM folder: the move skips it and never follows it.
    const auto outside = root.parent_path() / "outside-link-target";
    fs::create_directories(outside);
    std::ofstream(outside / "keep.txt") << "outside the storage\n";
    fs::create_directory_symlink(outside, vms / "move-a/link");
    std::cout << "storage " << runtime_storage_path(root).string() << " used_bytes " << storage_used_bytes(root) << "\n";
    return 0;
}

MoveEnv env_with_crash(const std::string& crash) {
    MoveEnv env = real_move_env();
    if (crash.empty()) return env;
    const auto colon = crash.find(':');
    const std::string step = crash.substr(0, colon);
    const int n = colon == std::string::npos ? 1 : std::stoi(crash.substr(colon + 1));
    auto count = std::make_shared<int>(0);
    env.keep_going = [step, n, count](const std::string& s) {
        if (s == step && ++*count == n) {
            std::cout << "CRASH at " << s << " #" << n << std::endl;
            kill(getpid(), SIGKILL);
        }
        return true;
    };
    return env;
}

std::vector<fs::path> shares(const fs::path& root) { return {default_share_folder(root)}; }

// Runs the job on a JobRunner, as wsmacd does, printing progress; cancels at cancel_at percent.
int run_job(std::function<json(JobControl&)> work, int cancel_at) {
    JobRunner jobs;
    const auto id = jobs.start_controlled("storage-move", std::move(work), true);
    int last = -1;
    bool sent = false;
    for (;;) {
        const auto st = jobs.status(id).value();
        const int pct = st.value("percent", 0);
        if (pct / 10 != last / 10) { std::cout << "progress " << pct << " " << st.value("stage", "") << std::endl; last = pct; }
        if (cancel_at >= 0 && !sent && pct >= cancel_at) {
            const auto c = jobs.cancel(id);
            std::cout << "cancel at " << pct << " -> " << (c == JobRunner::Cancel::Ok ? "accepted" : "refused") << std::endl;
            sent = c == JobRunner::Cancel::Ok;
        }
        if (st.value("state", "") != "running") {
            std::cout << st.dump() << "\n";
            return st.value("state", "") == "done" && st.contains("result") && st["result"].value("ok", false) ? 0 : 2;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
}

std::string arg(int argc, char** argv, const std::string& key) {
    for (int i = 3; i < argc; ++i)
        if (std::string(argv[i]).rfind(key + "=", 0) == 0) return std::string(argv[i]).substr(key.size() + 1);
    return {};
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 3) { std::cerr << "usage: see the file's header\n"; return 64; }
    const std::string cmd = argv[1];
    const fs::path root = fs::path(argv[2]);
    if (cmd == "setup" && argc == 5) return setup(root, fs::path(argv[3]), std::stoull(argv[4]));
    if (cmd == "move" && argc >= 4) {
        const fs::path picked = fs::path(argv[3]);
        const auto crash = arg(argc, argv, "crash");
        const auto cancel = arg(argc, argv, "cancel");
        const auto env = env_with_crash(crash);
        return run_job([&](JobControl& c) { return move_storage(root, picked, shares(root), env, &c); },
                       cancel.empty() ? -1 : std::stoi(cancel));
    }
    if (cmd == "resume") {
        const auto env = env_with_crash(arg(argc, argv, "crash"));
        return run_job([&](JobControl& c) { return resume_move(root, env, &c); }, -1);
    }
    json r;
    if (cmd == "rollback") r = rollback_move(root);
    else if (cmd == "cleanup") r = cleanup_move(root);
    else if (cmd == "prove") {
        const auto vm = root / "runtime/reims-ctl/vms/move-a";
        std::ofstream(vm / "qemu.pid", std::ios::trunc) << getpid();
        std::ifstream disk(vm / "disk.qcow2", std::ios::binary);   // through the link: the new place
        mark_move_proven(root);
        fs::remove(vm / "qemu.pid");
        const auto j = read_move_journal(root);
        r = {{"ok", j && j->value("proven", false)}};
    }
    else if (cmd == "state") {
        const auto j = read_move_journal(root);
        r = {{"journal", j ? json{{"state", j->at("state")}, {"proven", j->value("proven", false)}, {"from", j->value("from", "")},
                                 {"to", j->at("to")}, {"old", j->value("old", json::array())}, {"files", j->at("files").size()}}
                           : json(nullptr)},
             {"block_reason", move_block_reason(root)}, {"storage", runtime_storage_path(root).string()}};
    } else { std::cerr << "unknown command\n"; return 64; }
    std::cout << r.dump() << "\n";
    return r.value("ok", true) ? 0 : 2;
}
