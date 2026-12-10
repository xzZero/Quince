#include "wsm/recovery_script.hpp"
#include <windows.h>
#include <filesystem>
#include <fstream>
#include <iostream>

namespace fs = std::filesystem;
bool run(const fs::path& bash, const fs::path& script) {
    std::wstring command = L"\"" + bash.wstring() + L"\" \"" + script.wstring() + L"\"";
    STARTUPINFOW si{}; si.cb = sizeof(si); PROCESS_INFORMATION pi{};
    if (!CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) return false;
    const auto wait = WaitForSingleObject(pi.hProcess, 15000);
    if (wait != WAIT_OBJECT_0) TerminateProcess(pi.hProcess, 1);
    DWORD code = 1; GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
    return wait == WAIT_OBJECT_0 && code == 0;
}
int main(int argc, char** argv) {
    if (argc != 2) return 1;
    const auto base = fs::current_path() / ("wsm-transfer-test-" + std::to_string(GetCurrentProcessId()));
    if (fs::exists(base)) return 2;
    fs::create_directory(base);
    const auto target = base / "received-script.sh", marker = base / "executed", harness = base / "test.sh", error_log = base / "copy.log";
    const auto payload = "#!/bin/sh\n# quotes ' and backslashes \\ and percent % and !\n#" + std::string(6000, 'x') + "\nprintf success > " + wsm::runtime::guest_shell_quote(marker.generic_string()) + "\n";
    auto transfer = wsm::runtime::recovery_script_transfer(payload, target.generic_string());
    auto write_harness = [&](const std::string& body) {
        // No external utilities are available during transfer or verification.
        std::ofstream(harness, std::ios::binary) << "export PATH=/nonexistent\n(\n" << body << " &&\nPATH=/usr/bin sh " <<
            wsm::runtime::guest_shell_quote(target.generic_string()) << "\n) > " << wsm::runtime::guest_shell_quote(error_log.generic_string()) << " 2>&1\n";
    };
    write_harness(transfer);
    if (!run(argv[1], harness) || !fs::exists(marker)) return 3;
    fs::remove(marker);
    auto bad = transfer;
    const auto first = bad.find("printf %s '") + 11;
    bad[first] = bad[first] == 'A' ? 'B' : 'A';
    write_harness(bad);
    if (run(argv[1], harness) || fs::exists(marker) || !fs::exists(error_log)) return 4;
    bad = transfer;
    bad.erase(first, 1);
    write_harness(bad);
    if (run(argv[1], harness) || fs::exists(marker) || fs::file_size(error_log) == 0) return 5;
    if (base.parent_path() != fs::current_path() || base.filename().string().rfind("wsm-transfer-test-", 0) != 0) return 6;
    // P3 R1: the script comes from the payload stick (a folder standing in for /Volumes/<stick>);
    // only this short command is typed. Without the stick nothing runs.
    // Security review L6: the copy is checked against the host's CRC and length, like a typed one,
    // and only the WSMPAYLOAD volume is searched.
    const std::string stage_text = "printf '%s' \"$1\" > got\n";
    fs::create_directories(base / "vols" / "WSMPAYLOAD");
    std::ofstream(base / "vols" / "WSMPAYLOAD" / "wsm-stage-installer.sh", std::ios::binary) << stage_text;
    const auto stick = wsm::runtime::stick_copy_command("wsm-stage-installer.sh", "vols", "staged.sh", stage_text);
    std::ofstream(harness, std::ios::binary) << "cd " << wsm::runtime::guest_shell_quote(base.generic_string()) <<
        " && V='/Volumes/Macintosh HD' && " << stick << " && sh staged.sh \"$V\"\n";
    if (!run(argv[1], harness)) return 7;
    { std::ifstream got(base / "got", std::ios::binary); std::string v; std::getline(got, v); if (v != "/Volumes/Macintosh HD") return 8; }
    fs::remove(base / "got");
    // The command is one group: a failure before it still stops the && list (Recovery's shell already
    // has wsm_crc from an earlier command).
    std::ofstream(harness, std::ios::binary) << wsm::runtime::kWsmCrcFn << "cd " << wsm::runtime::guest_shell_quote(base.generic_string()) <<
        " && false && " << stick << " && sh staged.sh x\n";
    if (run(argv[1], harness) || fs::exists(base / "got")) return 15;
    std::ofstream(harness, std::ios::binary) << wsm::runtime::kWsmCrcFn << "cd " << wsm::runtime::guest_shell_quote(base.generic_string()) <<
        " && false && " << wsm::runtime::recovery_script_transfer(stage_text, "staged.sh") << " && sh staged.sh x\n";
    if (run(argv[1], harness) || fs::exists(base / "got")) return 16;
    std::ofstream(harness, std::ios::binary) << "cd " << wsm::runtime::guest_shell_quote(base.generic_string()) <<
        " && V='/Volumes/Macintosh HD' && " << stick << " && sh staged.sh \"$V\"\n";
    // A changed or truncated copy on the stick never runs.
    std::ofstream(base / "vols" / "WSMPAYLOAD" / "wsm-stage-installer.sh", std::ios::binary) << stage_text << "# changed\n";
    if (run(argv[1], harness) || fs::exists(base / "got")) return 12;
    std::ofstream(base / "vols" / "WSMPAYLOAD" / "wsm-stage-installer.sh", std::ios::binary) << stage_text.substr(0, 10);
    if (run(argv[1], harness) || fs::exists(base / "got")) return 13;
    // The right script on a volume with another label is not used.
    fs::remove_all(base / "vols" / "WSMPAYLOAD");
    fs::create_directories(base / "vols" / "OTHER");
    std::ofstream(base / "vols" / "OTHER" / "wsm-stage-installer.sh", std::ios::binary) << stage_text;
    if (run(argv[1], harness) || fs::exists(base / "got")) return 14;
    fs::remove_all(base / "vols" / "OTHER");
    if (run(argv[1], harness) || fs::exists(base / "got")) return 9;
    // V2 T2 (Sequoia Recovery 15.6.1): the stick is attached but not mounted, and `diskutil mount`
    // fails; the command mounts it read-only by label with mount -t msdos (fakes stand in here).
    fs::create_directories(base / "fakebin");
    fs::create_directories(base / "unmounted");
    std::ofstream(base / "unmounted" / "wsm-stage-installer.sh", std::ios::binary) << stage_text;
    std::ofstream(base / "fakebin" / "diskutil", std::ios::binary) << "#!/bin/sh\n"
        "[ \"$1 $2\" = 'info WSMPAYLOAD' ] && echo '   Device Node:              /dev/disk9s1'\n";
    std::ofstream(base / "fakebin" / "mount", std::ios::binary) << "#!/bin/sh\n"
        "[ \"$1 $2 $3 $4 $5\" = '-t msdos -o rdonly /dev/disk9s1' ] && cp " <<
        wsm::runtime::guest_shell_quote((base / "unmounted").generic_string()) << "/* \"$6\"\n";
    const auto by_label = wsm::runtime::stick_copy_command("wsm-stage-installer.sh", "vols", "staged.sh", stage_text,
                                                           (base / "mnt").generic_string());
    std::ofstream(harness, std::ios::binary) << "cd " << wsm::runtime::guest_shell_quote(base.generic_string()) <<
        " && PATH=\"$PWD/fakebin:$PATH\" && V='/Volumes/Macintosh HD' && " << by_label << " && sh staged.sh \"$V\"\n";
    if (!run(argv[1], harness)) return 10;
    { std::ifstream got(base / "got", std::ios::binary); std::string v; std::getline(got, v); if (v != "/Volumes/Macintosh HD") return 11; }
    fs::remove_all(base);
    std::cout << "PASS: long script transferred exactly; corrupt/truncated input never executes; preparation errors captured; stick command runs the stick's script only when its CRC and length match, only from WSMPAYLOAD, also from an unmounted stick\n";
}
