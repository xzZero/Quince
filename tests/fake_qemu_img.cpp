// Stand-in for qemu-img (wsmac_resource_change_tests and later setup/archive tests). Appends each
// command line to qemu-img.log beside itself. The "virtual size" is the qcow2 header's size field
// (big-endian, offset 24).
//   check -q <file>                     exits 1 when the file fail-check exists beside it, else 0
//   resize -q <file> <bytes>            writes <bytes> as the header's size
//   create -f qcow2 <file> <bytes>      writes a 512-byte qcow2 header ("QFI\xfb") with that size
//   convert [options] <src> <dst>       copies src to dst
//   info [--backing-chain] --output=json <file>   prints {"virtual-size","actual-size","format","filename"} (an array for the chain)
//   snapshot -l <file> | -c|-a|-d <tag> <file>   tags kept in <file>.snaps, -l in the qemu-img format
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

static bool write_size(std::fstream& f, uint64_t size) {
    f.seekp(24);
    for (int i = 7; i >= 0; --i) f.put(static_cast<char>((size >> (8 * i)) & 0xff));
    return static_cast<bool>(f);
}

int main(int argc, char** argv) {
    const auto dir = fs::absolute(argv[0]).parent_path();
    {
        std::ofstream log(dir / "qemu-img.log", std::ios::app);
        for (int i = 1; i < argc; ++i) log << (i > 1 ? " " : "") << argv[i];
        log << "\n";
    }
    if (argc < 2) return 2;
    const std::string cmd = argv[1];
    if (cmd == "check" && argc >= 4) return fs::exists(dir / "fail-check") ? 1 : 0;
    if (cmd == "resize" && argc >= 5) {
        std::fstream f(argv[3], std::ios::in | std::ios::out | std::ios::binary);
        return f && write_size(f, std::strtoull(argv[4], nullptr, 10)) ? 0 : 1;
    }
    if (cmd == "create" && argc >= 6 && std::strcmp(argv[2], "-f") == 0) {
        {
            std::ofstream(argv[4], std::ios::binary) << std::string("QFI\xfb", 4) << std::string(508, '\0');
        }
        std::fstream f(argv[4], std::ios::in | std::ios::out | std::ios::binary);
        return f && write_size(f, std::strtoull(argv[5], nullptr, 10)) ? 0 : 1;
    }
    if (cmd == "convert" && argc >= 4) {
        std::error_code ec;
        fs::copy_file(argv[argc - 2], argv[argc - 1], fs::copy_options::overwrite_existing, ec);
        return ec ? 1 : 0;
    }
    if (cmd == "snapshot" && argc >= 4) {
        // snapshot -l <file> | -c|-a|-d <tag> <file>; tags live one per line in <file>.snaps.
        const std::string op = argv[2];
        const fs::path snaps = std::string(argv[argc - 1]) + ".snaps";
        std::vector<std::string> tags;
        { std::ifstream in(snaps); for (std::string t; std::getline(in, t);) if (!t.empty()) tags.push_back(t); }
        if (op == "-l") {
            if (tags.empty()) return 0;   // qemu-img prints nothing without snapshots
            std::cout << "Snapshot list:\nID        TAG               VM SIZE                DATE     VM CLOCK     ICOUNT\n";
            for (size_t i = 0; i < tags.size(); ++i)
                std::cout << i + 1 << "         " << tags[i] << "                 0 B 2026-12-10 10:00:00  00:00:00.000          0\n";
            return 0;
        }
        if (argc < 5) return 2;
        const std::string tag = argv[3];
        const auto it = std::find(tags.begin(), tags.end(), tag);
        if (op == "-c") { if (it != tags.end()) return 1; tags.push_back(tag); }
        else if (op == "-d") { if (it == tags.end()) return 1; tags.erase(it); }
        else if (op == "-a") { if (it == tags.end()) return 1; return 0; }
        else return 2;
        std::ofstream out(snaps, std::ios::trunc);
        for (const auto& t : tags) out << t << "\n";
        return out ? 0 : 1;
    }
    // info [--backing-chain] --output=json <file>; with --backing-chain a JSON array that follows
    // <image>.backing (a text file naming the backing image) beside each image (L-406).
    const bool chain = cmd == "info" && argc >= 5 && std::strcmp(argv[2], "--backing-chain") == 0;
    if (cmd == "info" && argc >= 4 + chain && std::strcmp(argv[2 + chain], "--output=json") == 0) {
        std::string image = argv[3 + chain], all;
        for (int depth = 0; !image.empty() && depth < 8; ++depth) {
            std::ifstream f(image, std::ios::binary);
            char h[32] = {};
            if (!f.read(h, sizeof h)) { std::cerr << "qemu-img: Could not open '" << image << "'\n"; return 1; }
            uint64_t size = 0;
            for (int i = 24; i < 32; ++i) size = (size << 8) | static_cast<unsigned char>(h[i]);
            std::error_code ec;
            all += std::string(all.empty() ? "" : ", ") + "{\"virtual-size\": " + std::to_string(size) + ", \"filename\": \"" + image +
                   "\", \"format\": \"" + (std::memcmp(h, "QFI\xfb", 4) == 0 ? "qcow2" : "raw") + "\", \"actual-size\": " +
                   std::to_string(fs::file_size(image, ec)) + "}";
            std::ifstream b(image + ".backing");
            image.clear();
            if (chain) std::getline(b, image);
        }
        std::cout << (chain ? "[" + all + "]" : all) << "\n";
        return 0;
    }
    return 2;
}
