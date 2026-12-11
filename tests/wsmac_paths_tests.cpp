// Host path mapping against the vector table shared with the guest quincepath tool.
#include "wsm/guest_paths.hpp"

#include <fstream>
#include <iterator>
#include <iostream>
#include <string>

int main() {
    using namespace wsm::runtime;
    std::ifstream in(WSMAC_PATHS_VECTORS, std::ios::binary);
    if (!in) { std::cerr << "cannot open " WSMAC_PATHS_VECTORS "\n"; return 1; }
    std::ifstream table(WSMAC_SHARES_TABLE, std::ios::binary);
    const auto shares = parse_share_table(std::string(std::istreambuf_iterator<char>(table), {}));
    if (shares.size() != 3) { std::cerr << "cannot read " WSMAC_SHARES_TABLE "\n"; return 1; }
    int failures = 0, count = 0;
    const auto expect = [&](const char* what, const std::optional<std::string>& got, const std::string& want) {
        if (got.value_or("!") != want) { ++failures; std::cerr << "FAIL " << what << " expected [" << want << "] got [" << got.value_or("!") << "]\n"; }
    };
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line[0] == '#') continue;
        const auto t1 = line.find('\t'), t2 = line.find('\t', t1 + 1);
        const std::string mode = line.substr(0, t1), input = line.substr(t1 + 1, t2 - t1 - 1), expected = line.substr(t2 + 1);
        ++count;
        expect((mode + " [" + input + "]").c_str(), mode == "g" ? host_to_guest(shares, input) : guest_to_host(shares, input), expected);
    }
    // Control characters, "." segments and a ':' or '\' in a guest name are handled like the sh tool.
    expect("g control char", host_to_guest(shares, "/home/u/Quince-share/a\nb"), "!");
    expect("g dot", host_to_guest(shares, "/home/u/Quince-share/./x"), "!");
    expect("g share parent", host_to_guest(shares, "/home/u"), "!");
    expect("l control char", guest_to_host(shares, "/Volumes/data/a\x7f"), "!");
    expect("l colon", guest_to_host(shares, "/Volumes/Quince-share/a:b"), "/home/u/Quince-share/a:b");
    expect("l backslash", guest_to_host(shares, "/Volumes/data/a\\b"), "/mnt/data/a\\b");
    expect("l share root", guest_to_host(shares, "/Volumes/proj b"), "/home/u/Code/proj b");
    expect("l name is exact", guest_to_host(shares, "/Volumes/quince-share/x"), "!");
    // Nested shares: the deepest root wins; a sibling with the same prefix is not inside.
    {
        const std::vector<Share> nested = {{"outer", "/s", DriveAccess::ReadWrite}, {"inner", "/s/in", DriveAccess::ReadWrite}};
        expect("nested inner", host_to_guest(nested, "/s/in/x"), "/Volumes/inner/x");
        expect("nested outer", host_to_guest(nested, "/s/inx"), "/Volumes/outer/inx");
        expect("nested back", guest_to_host(nested, "/Volumes/inner/x"), "/s/in/x");
    }
    // Moved from wsmac_guest_setup_tests by P1 G1: the share table guest_setup_stdin sends as WSMAC_SHARES.
    {
        const std::vector<Share> t = {{"root", "/", DriveAccess::ReadWrite}, {"proj b", "/home/u/Code/proj b", DriveAccess::ReadWrite},
                                      {"bad/name", "/x", DriveAccess::ReadWrite}, {"badroot", "/a\nb", DriveAccess::ReadWrite}};
        if (share_table(t) != "root\t/\nproj b\t/home/u/Code/proj b\n") { ++failures; std::cerr << "FAIL share_table\n"; }
        if (parse_share_table(share_table(t)).size() != 2) { ++failures; std::cerr << "FAIL share_table round trip\n"; }
    }
    if (not_shared_message("/etc") != "quincepath: /etc: not in a shared folder") { ++failures; std::cerr << "FAIL not_shared_message\n"; }
    if (count < 14) { std::cerr << "only " << count << " vectors read\n"; return 1; }
    if (failures) return 1;
    std::cout << "wsmac_paths_tests: " << count << " vectors ok\n";
    return 0;
}
