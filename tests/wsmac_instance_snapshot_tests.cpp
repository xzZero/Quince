// P4 V1 (Linux): offline snapshots (qemu-img snapshot on disk.qcow2 plus a copy of OVMF_VARS.fd), with a
// stand-in for qemu-img that keeps its snapshot tags in memory and records every call.
#include "wsm/instance_snapshot.hpp"

#include <sys/wait.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>

#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#define CHECK(cond) do { \
    if (!(cond)) { \
        std::cerr << "CHECK FAILED at line " << __LINE__ << ": " #cond "\n"; \
        return 1; \
    } \
} while (0)

namespace fs = std::filesystem;
using namespace wsm::runtime;

namespace {

std::string slurp(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), {});
}

struct FakeQemuImg {
    std::set<std::string> tags;
    std::vector<std::string> calls;
    bool fail_next = false;
    RunTool tool() {
        return [this](const std::string& args, std::string& out) {
            calls.push_back(args);
            if (fail_next) { fail_next = false; out = "qemu-img: Could not open: Permission denied"; return 1; }
            std::istringstream words(args);
            std::string verb, op, tag;
            words >> verb >> op;
            if (op == "-l") {
                out = "Snapshot list:\nID        TAG               VM SIZE                DATE     VM CLOCK     ICOUNT\n";
                int id = 1;
                for (const auto& t : tags) out += std::to_string(id++) + "         " + t + "                 0 B 2026-12-10 10:00:00  00:00:00.000          0\n";
                if (tags.empty()) out.clear();   // qemu-img prints nothing without snapshots
                return 0;
            }
            words >> tag;
            if (op == "-c") tags.insert(tag);
            if (op == "-d") tags.erase(tag);
            return 0;
        };
    }
};

} // namespace

int main() {
    // The documented `qemu-img snapshot -l` format (fixture; replace with real output at T2).
    CHECK((parse_snapshot_list(slurp(WSMAC_SNAPSHOT_FIXTURE)) == std::vector<std::string>{"clean", "xcode"}));
    CHECK(parse_snapshot_list("").empty());
    CHECK(parse_snapshot_list("Snapshot list:\nID TAG VM SIZE DATE VM CLOCK\n").empty());

    const char* tmp = std::getenv("TMPDIR");
    const fs::path root = fs::path(tmp && *tmp ? tmp : fs::temp_directory_path().c_str()) / ("wsmac-snapshot-" + std::to_string(getpid()));
    std::error_code ec;
    fs::remove_all(root, ec);
    const auto vm = *vm_paths(root, "snap-test");
    fs::create_directories(vm.vm_dir());
    std::ofstream(vm.vm_dir() / "disk.qcow2") << "disk";
    std::ofstream(vm.vm_dir() / "OVMF_VARS.fd", std::ios::binary) << "vars-1";
    const std::string disk = "\"" + (vm.vm_dir() / "disk.qcow2").string() + "\"";

    FakeQemuImg q;
    std::string err;
    CHECK(snapshot_create(vm, "clean", q.tool(), err));
    CHECK(q.calls.back() == "snapshot -c clean " + disk);
    CHECK(slurp(snapshot_vars_file(vm, "clean")) == "vars-1");
    CHECK(fs::status(snapshot_vars_file(vm, "clean")).permissions() == (fs::perms::owner_read | fs::perms::owner_write));
    CHECK(!snapshot_create(vm, "clean", q.tool(), err) && err == "A snapshot named clean exists.");
    CHECK(!snapshot_create(vm, "Bad Name", q.tool(), err) && err == "Invalid snapshot name.");
    CHECK(!snapshot_create(vm, "..", q.tool(), err));
    std::vector<std::string> list;
    CHECK(snapshot_list(vm, q.tool(), list, err) && list == std::vector<std::string>{"clean"});

    // Restore copies the vars back after -a.
    std::ofstream(vm.vm_dir() / "OVMF_VARS.fd", std::ios::binary | std::ios::trunc) << "vars-2";
    CHECK(snapshot_restore(vm, "clean", q.tool(), err));
    CHECK(q.calls.back() == "snapshot -a clean " + disk && slurp(vm.vm_dir() / "OVMF_VARS.fd") == "vars-1");
    // Without its vars copy, restore stops before -a and changes nothing.
    fs::remove(snapshot_vars_file(vm, "clean"));
    const size_t before = q.calls.size();
    CHECK(!snapshot_restore(vm, "clean", q.tool(), err) && err.find("UEFI variables are missing") != std::string::npos);
    for (size_t i = before; i < q.calls.size(); ++i) CHECK(q.calls[i].rfind("snapshot -a", 0) != 0);
    CHECK(!snapshot_restore(vm, "none", q.tool(), err) && err == "No snapshot named none.");

    // A failing qemu-img: the error carries its output.
    q.fail_next = true;
    CHECK(!snapshot_create(vm, "second", q.tool(), err) && err.find("Permission denied") != std::string::npos);

    CHECK(snapshot_delete(vm, "clean", q.tool(), err));
    CHECK(q.calls.back() == "snapshot -d clean " + disk && q.tags.empty());
    CHECK(!fs::exists(snapshot_vars_file(vm, "clean")));
    CHECK(!snapshot_delete(vm, "clean", q.tool(), err));
    // Round trip through the real fake_qemu_img binary (state in <disk>.snaps).
    const RunTool spawn = [](const std::string& args, std::string& out) {
        FILE* p = popen((std::string("\"") + WSMAC_FAKE_QEMU_IMG + "\" " + args + " 2>&1").c_str(), "r");
        if (!p) return -1;
        char buf[256];
        out.clear();
        while (size_t n = fread(buf, 1, sizeof buf, p)) out.append(buf, n);
        const int st = pclose(p);
        return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
    };
    list.clear();
    CHECK(snapshot_list(vm, spawn, list, err) && list.empty());
    CHECK(snapshot_create(vm, "clean", spawn, err) && snapshot_create(vm, "xcode", spawn, err));
    CHECK(!snapshot_create(vm, "clean", spawn, err));
    CHECK(snapshot_list(vm, spawn, list, err) && (list == std::vector<std::string>{"clean", "xcode"}));
    CHECK(fs::exists(snapshot_vars_file(vm, "xcode")));
    CHECK(snapshot_restore(vm, "clean", spawn, err));
    CHECK(snapshot_delete(vm, "clean", spawn, err));
    CHECK(snapshot_list(vm, spawn, list, err) && list == std::vector<std::string>{"xcode"});
    CHECK(!snapshot_restore(vm, "clean", spawn, err));
    fs::remove_all(root, ec);
    std::cout << "wsmac_instance_snapshot_tests passed\n";
    return 0;
}
