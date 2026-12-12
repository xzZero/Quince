// Stand-in for reims-ctl in wsmac_reims_runner_tests (and the routes tests):
//   sleep <ms>     prints "started", then sleeps
//   echo <text>    prints the text, exits 0
//   exit <code>    exits with the code
//   start <vm>     waits while start-gate exists beside it (see below), exits 0
//   spawn <ms>     a sleeping grandchild (like QEMU): prints "pid <n>", then sleeps itself
//   start <ms>     the same grandchild, then exits at once (reims-ctl start leaves QEMU running)
//   tree <file>    a writing grandchild in this group (WSMac L-120), see below
//   fd <n>         exits 1 when fd n is open here (inherited), 0 when it is not
//   env            prints XDG_DATA_HOME, XDG_CACHE_HOME, QUINCE_REIMS_KERNEL_70 and, when set, WAYLAND_DISPLAY
//   progress       prints "10%" and "50%", exits 0
//   --version      prints a version line that differs from kReimsCtlVersion (P3 B2)
//   list --json, gpus   reims-ctl's output shapes; gpus prints "No Vulkan GPU found" while no-vulkan is beside this exe (L-111); list also names each name = "..." of $REIMS_CTL_CONFIG_DIR/vms.toml (P4 R1);
//                  like reims-ctl, list fails ("duplicate key") on a top-level vm = ... beside a [[vm]] table (L-810)
//   delete <vm> ...  drops its [[vm]] table from that vms.toml and saves the rest, "vm = []" once none is
//                  left, as reims-ctl's Registry::save does (L-810); without --keep-files its folder goes
//                  when it holds a vm.toml; logged to calls.log when that file exists
//                  list fails, after making $REIMS_CTL_CONFIG_DIR read-only, once vms.toml names the VM list-locks names
//   usb <vm> [--add|--remove X]   the listing: usb-list beside this exe, else reims-ctl's "No USB devices"
//                  line; with --add or --remove, usb-said if it exists (what reims-ctl says). Logged to
//                  calls.log like create (P3 D2); --add exits 1 while usb-fails exists,
//                  --remove while usb-remove-fails does
//   create, stop, set   stubs (set also takes --ssh-port N, P3 N3): print their arguments, exit 0; each also appends them as one line
//                       to calls.log beside this exe when that file exists (K5's setup tests);
//                       set exits 1 while set-fails exists beside this exe
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>

namespace {

void sleep_ms(unsigned long ms) { usleep(static_cast<useconds_t>(ms % 1000) * 1000); sleep(static_cast<unsigned>(ms / 1000)); }

std::string self_dir() {
    char self[4096]{};
    const ssize_t n = readlink("/proc/self/exe", self, sizeof(self) - 1);
    std::string dir(self, n > 0 ? static_cast<size_t>(n) : 0);
    return dir.substr(0, dir.find_last_of('/') + 1);
}

bool exists(const std::string& p) { struct stat st{}; return stat(p.c_str(), &st) == 0; }

// $REIMS_CTL_CONFIG_DIR/vms.toml, empty when unset or missing.
std::string registry_path() { const char* reg = std::getenv("REIMS_CTL_CONFIG_DIR"); return reg ? std::string(reg) + "/vms.toml" : ""; }
std::string registry_text() {
    std::string text;
    if (FILE* in = registry_path().empty() ? nullptr : std::fopen(registry_path().c_str(), "rb")) {
        char buf[4096];
        for (size_t n; (n = std::fread(buf, 1, sizeof buf, in)) > 0;) text.append(buf, n);
        std::fclose(in);
    }
    return text;
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 2) return 2;
    const std::string verb = argv[1];
    if (verb == "sleep" && argc > 2) {
        std::printf("started\n");
        std::fflush(stdout);
        sleep_ms(std::strtoul(argv[2], nullptr, 10));
        return 0;
    }
    if (verb == "echo") {
        for (int i = 2; i < argc; ++i) std::printf(i > 2 ? " %s" : "%s", argv[i]);
        std::printf("\n");
        return 0;
    }
    if (verb == "exit" && argc > 2) return std::atoi(argv[2]);
    // start <vm> while a file start-gate is beside this exe: writes start-entered there and waits
    // (at most 20 s) until the gate is removed, a slow QEMU start (security review DL2).
    if (verb == "start" && argc > 2 && !std::isdigit(static_cast<unsigned char>(argv[2][0]))) {
        const std::string dir = self_dir();
        if (exists(dir + "start-gate")) {
            if (FILE* f = std::fopen((dir + "start-entered").c_str(), "wb")) std::fclose(f);
            for (int i = 0; i < 800 && exists(dir + "start-gate"); ++i) sleep_ms(25);
        }
        return 0;
    }
    if ((verb == "spawn" || verb == "start") && argc > 2) {
        // The grandchild keeps this stdout (the runner's pipe), as a QEMU that inherits it would.
        const pid_t pid = fork();
        if (pid < 0) return 3;
        if (pid == 0) {
            char sleep_verb[] = "sleep";
            char* args[] = {argv[0], sleep_verb, argv[2], nullptr};
            execv("/proc/self/exe", args);
            _exit(127);
        }
        std::printf("pid %d\n", static_cast<int>(pid));
        std::fflush(stdout);
        if (verb == "spawn") sleep_ms(std::strtoul(argv[2], nullptr, 10));
        return 0;
    }
    // tree <file> (WSMac L-120): a grandchild (reims-util) in this group. It appends "pid <n>\n" to <file>,
    // then "x" every 10 ms; this prints "tree" once it has started, then sleeps. The test makes itself
    // the subreaper, so the killed grandchild stays in the group as its zombie until it reaps it.
    if (verb == "tree" && argc > 2) {
        const std::string file = argv[2];
        const pid_t w = fork();
        if (w < 0) return 3;
        if (w == 0) {
            const int null_fd = open("/dev/null", O_RDWR);   // not the runner's pipe: its EOF must not wait for this
            dup2(null_fd, 1);
            dup2(null_fd, 2);
            const int fd = open(file.c_str(), O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0600);
            const std::string line = "pid " + std::to_string(getpid()) + "\n";
            if (fd < 0 || write(fd, line.data(), line.size()) < 0) _exit(1);
            for (;;) { if (write(fd, "x", 1) < 0) _exit(1); sleep_ms(10); }
        }
        for (int i = 0; i < 1000 && !exists(file); ++i) sleep_ms(10);
        std::printf("tree\n");
        std::fflush(stdout);
        sleep_ms(60000);
        return 0;
    }
    if (verb == "fd" && argc > 2) return fcntl(std::atoi(argv[2]), F_GETFD) != -1 ? 1 : 0;
    if (verb == "env") {
        const auto show = [](const char* name, bool always) {
            const char* v = std::getenv(name);
            if (v || always) std::printf("%s=%s\n", name, v ? v : "");
        };
        show("XDG_DATA_HOME", true);
        show("XDG_CACHE_HOME", true);
        show("QUINCE_REIMS_KERNEL_70", true);
        show("WAYLAND_DISPLAY", false);
        show("DISPLAY", false);
        return 0;
    }
    if (verb == "--version") {
        std::printf("reims-ctl 0.0.1\n");
        return 0;
    }
    // list --json: reims-ctl's shape (docs/reims-ctl-contract.md), two stopped VMs (P3 L1).
    if (verb == "list" && argc > 2 && std::strcmp(argv[2], "--json") == 0) {
        // Once the registry names the VM that list-locks (beside this exe) names: makes the registry's folder
        // read-only, then fails (a registration reims-ctl doesn't list, whose rollback can't be written).
        char lock[64] = "";
        if (FILE* lf = std::fopen((self_dir() + "list-locks").c_str(), "rb")) { if (!std::fgets(lock, sizeof lock, lf)) lock[0] = 0; std::fclose(lf); }
        lock[std::strcspn(lock, "\n")] = 0;
        if (lock[0] && registry_text().find("name = \"" + std::string(lock) + "\"") != std::string::npos) {
            if (const char* reg = std::getenv("REIMS_CTL_CONFIG_DIR")) chmod(reg, 0555);
            return 1;
        }
        const std::string text = "\n" + registry_text();
        if (text.find("\n[[vm]]") != std::string::npos && text.find("\nvm =") != std::string::npos) {
            std::fprintf(stderr, "Error: parse %s: duplicate key `vm`\n", registry_path().c_str());
            return 1;
        }
        std::printf("[\n  {\n    \"dir\": \"/x/vms/sonoma\",\n    \"name\": \"sonoma\",\n    \"pid\": null,\n    \"state\": \"stopped\"\n  },\n"
                    "  {\n    \"dir\": \"/x/vms/quince-default\",\n    \"name\": \"quince-default\",\n    \"pid\": null,\n    \"state\": \"stopped\"\n  }");
        // P4 R1: plus each name = "..." line of $REIMS_CTL_CONFIG_DIR/vms.toml (the instances Quince registered).
        for (size_t at = text.find("\nname = \""); at != std::string::npos; at = text.find("\nname = \"", at + 1)) {
            const std::string name = text.substr(at + 9, text.find('"', at + 9) - at - 9);
            std::printf(",\n  {\n    \"dir\": \"/x\",\n    \"name\": \"%s\",\n    \"pid\": null,\n    \"state\": \"stopped\"\n  }", name.c_str());
        }
        std::printf("\n]\n");
        return 0;
    }
    if (verb == "delete" && argc > 2) {
        const std::string text = registry_text(), table = "[[vm]]\nname = \"" + std::string(argv[2]) + "\"\n";
        const size_t at = text.find(table);
        if (at == std::string::npos) { std::fprintf(stderr, "Error: no VM named %s\n", argv[2]); return 1; }
        const size_t next = text.find("[[vm]]", at + 1);
        std::string rest = text.substr(0, at) + (next == std::string::npos ? "" : text.substr(next));
        if (rest.find("[[vm]]") == std::string::npos) rest = "vm = []\n";
        FILE* f = std::fopen(registry_path().c_str(), "wb");
        if (!f || std::fputs(rest.c_str(), f) < 0 || std::fclose(f) != 0) return 1;
        // As reims-ctl: without --keep-files, the folder goes when it holds a vm.toml. Logged to calls.log.
        bool keep = false;
        for (int i = 3; i < argc; ++i) keep = keep || std::strcmp(argv[i], "--keep-files") == 0;
        const size_t d = text.find("dir = '", at), e = d == std::string::npos ? d : text.find('\'', d + 7);
        const std::filesystem::path dir = e == std::string::npos ? "" : text.substr(d + 7, e - d - 7);
        std::error_code ec;
        if (!keep && !dir.empty() && std::filesystem::is_regular_file(dir / "vm.toml", ec)) std::filesystem::remove_all(dir, ec);
        if (FILE* log = exists(self_dir() + "calls.log") ? std::fopen((self_dir() + "calls.log").c_str(), "ab") : nullptr) {
            for (int i = 1; i < argc; ++i) std::fprintf(log, i > 1 ? " %s" : "%s", argv[i]);
            std::fprintf(log, "\n");
            std::fclose(log);
        }
        std::printf("%s deleted\n", argv[2]);
        return 0;
    }
    // gpus: reims-ctl's layout (cli.rs gpus, numbered from 1), as tests/fixtures/reims-gpus-linux.txt.
    if (verb == "gpus" && exists(self_dir() + "no-vulkan")) {   // reims-ctl on a host without Vulkan: exit 0 (L-111)
        std::printf("No Vulkan GPU found (is the Vulkan loader, vulkan-1.dll, installed with your GPU's driver?)\n");
        return 0;
    }
    if (verb == "gpus") {
        std::printf("By default a VM gets the only GPU, or, of several, a discrete GPU before an integrated one.\n"
                    " 1. Quadro M2200  [10de:1436]  /usr/share/vulkan/icd.d/nvidia_icd.json\n"
                    " 2. Intel(R) HD Graphics 630 (KBL GT2)  [8086:591b]  /usr/share/vulkan/icd.d/intel_icd.json\n"
                    "Give a VM one with: reims-ctl set NAME --gpu NUMBER\n");
        return 0;
    }
    if (verb == "usb") {
        if (FILE* in = std::fopen((self_dir() + (argc > 3 ? "usb-said" : "usb-list")).c_str(), "rb")) {
            char buf[4096];
            for (size_t n; (n = std::fread(buf, 1, sizeof buf, in)) > 0;) std::fwrite(buf, 1, n, stdout);
            std::fclose(in);
        } else if (argc <= 3) {
            std::printf("No USB devices are plugged into this host, other than hubs.\n");
        }
    }
    if (verb == "create" || verb == "stop" || verb == "set" || verb == "usb") {
        for (int i = 1; i < argc; ++i) std::printf(i > 1 ? " %s" : "%s", argv[i]);
        std::printf("\n");
        const std::string log = self_dir() + "calls.log";
        if (exists(log))
            if (FILE* f = std::fopen(log.c_str(), "ab")) {
                for (int i = 1; i < argc; ++i) std::fprintf(f, i > 1 ? " %s" : "%s", argv[i]);
                std::fprintf(f, "\n");
                std::fclose(f);
            }
        if (verb == "usb" && argc > 3 && std::strcmp(argv[3], "--add") == 0 && exists(self_dir() + "usb-fails")) return 1;
        if (verb == "usb" && argc > 3 && std::strcmp(argv[3], "--remove") == 0 && exists(self_dir() + "usb-remove-fails")) return 1;
        return verb == "set" && exists(self_dir() + "set-fails") ? 1 : 0;
    }
    if (verb == "progress") {
        std::printf("10%%\n");
        std::fflush(stdout);
        std::printf("50%%\n");
        return 0;
    }
    return 2;
}
