// Stand-in for qemu-img.exe in wsmac_resource_change_tests. Appends each command line to
// qemu-img.log beside itself.
//   check -q <file>          exits 1 when the file fail-check exists beside the exe, else 0
//   resize -q <file> <bytes> writes <bytes> as the qcow2 header's size (big-endian, offset 24)
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>

int main(int argc, char** argv) {
    const auto dir = std::filesystem::absolute(argv[0]).parent_path();
    {
        std::ofstream log(dir / "qemu-img.log", std::ios::app);
        for (int i = 1; i < argc; ++i) log << (i > 1 ? " " : "") << argv[i];
        log << "\n";
    }
    if (argc >= 4 && std::strcmp(argv[1], "check") == 0) return std::filesystem::exists(dir / "fail-check") ? 1 : 0;
    if (argc >= 5 && std::strcmp(argv[1], "resize") == 0) {
        const uint64_t size = std::strtoull(argv[4], nullptr, 10);
        std::fstream f(argv[3], std::ios::in | std::ios::out | std::ios::binary);
        if (!f) return 1;
        f.seekp(24);
        for (int i = 7; i >= 0; --i) f.put(static_cast<char>((size >> (8 * i)) & 0xff));
        return f ? 0 : 1;
    }
    return 2;
}
