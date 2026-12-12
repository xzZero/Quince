// P3 D2: the USB devices Quince offers, read from a fake sysfs tree under $TMPDIR (laid out as
// Linux does: device folders under devices/, symlinks in bus/usb/devices and class/net), and the
// reims-ctl usb arguments that attach one.
#include "wsm/usb_passthrough.hpp"

#include <unistd.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>

#define CHECK(cond) do { \
    if (!(cond)) { \
        std::cerr << "CHECK FAILED at line " << __LINE__ << ": " #cond "\n"; \
        return 1; \
    } \
} while (0)

namespace fs = std::filesystem;
using namespace wsm::runtime;

namespace {

void put(const fs::path& dir, const std::map<std::string, std::string>& files) {
    fs::create_directories(dir);
    for (const auto& [k, v] : files) std::ofstream(dir / k) << v << "\n";
}

// One device on bus 3 at sysfs name `name`, with its interfaces ("cc/ss/pp" each, hex).
fs::path device(const fs::path& sys, const std::string& name, const std::string& vid, const std::string& pid,
                const std::string& cls, const std::vector<std::string>& ifs, const std::string& busnum = "3") {
    const fs::path dir = sys / "devices" / "usb3" / name;
    put(dir, {{"idVendor", vid}, {"idProduct", pid}, {"bDeviceClass", cls}, {"bDeviceSubClass", "00"},
              {"bDeviceProtocol", "00"}, {"busnum", busnum}, {"devnum", "5"}});
    fs::create_directories(sys / "bus" / "usb" / "devices");
    fs::create_directory_symlink(dir, sys / "bus" / "usb" / "devices" / name);
    for (size_t i = 0; i < ifs.size(); ++i) {
        const std::string in = name + ":1." + std::to_string(i);
        put(dir / in, {{"bInterfaceClass", ifs[i].substr(0, 2)}, {"bInterfaceSubClass", ifs[i].substr(3, 2)},
                       {"bInterfaceProtocol", ifs[i].substr(6, 2)}});
        fs::create_directory_symlink(dir / in, sys / "bus" / "usb" / "devices" / in);
    }
    return dir;
}

int run(const fs::path& sys) {
    const fs::path usb = sys / "bus" / "usb" / "devices", net = sys / "class" / "net";
    put(sys / "devices" / "usb3" / "usb3", {{"idVendor", "1d6b"}, {"idProduct", "0003"}, {"bDeviceClass", "09"}, {"busnum", "3"}, {"devnum", "1"}});
    device(sys, "3-2", "05ac", "12a8", "00", {"06/01/01", "ff/fe/02"});                 // iPhone
    device(sys, "3-1", "10c4", "ea60", "00", {"ff/00/00"});                             // CP210x
    device(sys, "3-3", "05e3", "0610", "09", {"09/00/00"});                             // hub
    device(sys, "3-4", "046d", "c31c", "00", {"03/01/01"});                             // keyboard
    device(sys, "3-5", "0781", "5567", "00", {"08/06/50"});                             // USB stick
    const fs::path rtl = device(sys, "3-6", "0bda", "b851", "00", {"e0/01/01", "e0/01/01", "ff/ff/ff"});   // Wi-Fi + BT
    device(sys, "3-11.12.13.14.15.1", "0403", "6001", "00", {"ff/ff/ff"});              // port over 15 characters
    device(sys, "3-7", "zz10", "ea60", "00", {"ff/00/00"});                             // not hex: skipped
    device(sys, "3-8", "10c4", "ea60", "00", {"ff/00/00"}, "4");                        // busnum not the name's bus
    device(sys, "3-09", "10c4", "ea60", "00", {"ff/00/00"});                            // not Linux's port form
    // Review C1: never the keyboard or mouse in use.
    device(sys, "3-12", "2341", "8036", "ef", {"03/00/00", "02/02/01", "0a/00/00"});   // Leonardo: non-boot HID + CDC-ACM
    const fs::path ch340 = device(sys, "3-13", "1a86", "7523", "ff", {"ff/01/02"});      // serial chip, but an input device is below it
    const fs::path bt = device(sys, "3-14", "0a12", "0001", "e0", {"e0/01/01"});          // Bluetooth adapter, a BT keyboard on it
    device(sys, "3-15", "05ac", "0250", "00", {});                                         // no active configuration
    device(sys, "3-16", "046d", "08b6", "ef", {"0e/01/00", "0e/02/00", "01/01/00", "01/02/00"});   // U-1: Logitech C920e webcam
    // Review I1: storage the host drives through a vendor-class interface: a bound storage driver, or a disk below it.
    const fs::path reader = device(sys, "3-17", "0bda", "0129", "ff", {"ff/ff/ff"});
    fs::create_directories(sys / "bus" / "usb" / "drivers" / "ums-realtek");
    fs::create_directory_symlink(sys / "bus" / "usb" / "drivers" / "ums-realtek", reader / "3-17:1.0" / "driver");
    const fs::path disk = device(sys, "3-18", "1234", "5678", "ff", {"ff/06/50"});
    const fs::path sdb = disk / "3-18:1.0" / "host0" / "target0:0:0" / "0:0:0:0" / "block" / "sdb";
    fs::create_directories(sdb);
    fs::create_directories(sys / "class" / "block");
    fs::create_directory_symlink(sdb, sys / "class" / "block" / "sdb");
    fs::create_directories(sys / "devices" / "virtual" / "block" / "loop0");
    fs::create_directory_symlink(sys / "devices" / "virtual" / "block" / "loop0", sys / "class" / "block" / "loop0");   // not USB
    const auto input = [&](const fs::path& under, const std::string& n) {
        fs::create_directories(under / "input" / n);
        fs::create_directories(sys / "class" / "input");
        fs::create_directory_symlink(under / "input" / n, sys / "class" / "input" / n);
    };
    input(ch340 / "3-13:1.0" / "ttyUSB0" / "0003:1A86:7523.0004", "input7");
    input(bt / "3-14:1.0" / "bluetooth" / "hci0" / "hci0:256" / "0005:05AC:0267.0005", "input9");
    input(sys / "devices" / "platform" / "i8042" / "serio0", "input0");                // a built-in keyboard: not USB
    fs::create_directories(net / "wlan0");
    fs::create_directory_symlink(rtl / "3-6:1.2", net / "wlan0" / "device");           // the interface, as Linux links it
    fs::create_directories(sys / "devices" / "pci0000:00" / "0000:00:1f.6");
    fs::create_directories(net / "eth0");
    fs::create_directory_symlink(sys / "devices" / "pci0000:00" / "0000:00:1f.6", net / "eth0" / "device");
    fs::create_directories(net / "lo");                                                  // no device link

    const auto host_net = host_network_usb_ids_sysfs(net);
    CHECK((host_net == std::set<uint32_t>{usb_vid_pid(0x0BDA, 0xB851)}));
    CHECK(host_network_usb_ids_sysfs(sys / "missing").empty());

    const auto inputs = usb_devices_below_sysfs(sys / "class" / "input");
    const auto disks = usb_devices_below_sysfs(sys / "class" / "block");
    CHECK((disks == std::set<std::string>{"3-18"}));
    CHECK((inputs == std::set<std::string>{"3-13", "3-14"}));
    CHECK(usb_devices_below_sysfs(sys / "missing").empty());
    {   // N2: a read that fails or stops partway says so (the routes then offer nothing).
        bool ok = false;
        usb_devices_below_sysfs(sys / "class" / "input", &ok);
        CHECK(ok);
        fs::create_directory_symlink(sys / "nowhere", sys / "class" / "input" / "input8");   // canonical() fails
        CHECK((usb_devices_below_sysfs(sys / "class" / "input", &ok) == std::set<std::string>{"3-13", "3-14"}) && !ok);
        fs::remove(sys / "class" / "input" / "input8");
        usb_devices_below_sysfs(sys / "missing", &ok);
        CHECK(!ok);
        enumerate_usb_sysfs(usb, &ok);
        CHECK(ok);
        enumerate_usb_sysfs(sys / "missing", &ok);
        CHECK(!ok);
        host_network_usb_ids_sysfs(net, &ok);
        CHECK(ok);
        host_network_usb_ids_sysfs(sys / "missing", &ok);
        CHECK(!ok);
    }
    const auto infos = enumerate_usb_sysfs(usb);
    CHECK(enumerate_usb_sysfs(sys / "missing").empty());
    const auto find = [&](unsigned vid, unsigned pid) {
        return std::find_if(infos.begin(), infos.end(), [&](const UsbDeviceInfo& d) { return d.vendor == vid && d.product == pid; });
    };
    // Every well-formed device is read, before the filter; the malformed ones are not.
    CHECK(infos.size() == 14);
    CHECK(find(0x0BDA, 0x0129)->interfaces.at(0).driver == "ums-realtek" && find(0x1234, 0x5678)->interfaces.at(0).driver.empty());
    CHECK(find(0x1D6B, 0x0003) == infos.end());                                          // usbN is a root hub, not a port
    const auto iphone = find(0x05AC, 0x12A8);
    CHECK(iphone != infos.end() && iphone->bus == 3 && iphone->address == 5 && iphone->port == "2");
    CHECK(iphone->interfaces.size() == 2 && iphone->interfaces[0].cls == 0x06 && iphone->interfaces[1].sub == 0xFE);
    CHECK(find(0x0403, 0x6001)->port.empty());

    // What Quince offers: the filter on the sysfs list with the host's network devices.
    std::map<std::string, std::string> kinds;
    std::vector<UsbDevice> offered;
    for (const auto& d : infos)
        if (auto k = usb_refusal(d, inputs, host_net, disks).empty() ? usb_device_kind(d, host_net) : std::nullopt) {
            char id[10];
            std::snprintf(id, sizeof id, "%04x:%04x", d.vendor, d.product);
            kinds[id] = *k;
            offered.push_back({d.bus, d.address, d.product, d.vendor, *k, d.port});
        }
    CHECK((kinds == std::map<std::string, std::string>{{"05ac:12a8", "apple"}, {"10c4:ea60", "serial"}, {"0403:6001", "serial"}, {"046d:08b6", "camera"}}));
    // C1: why each is refused, and a plain device (CP210x, an iPhone) still is offered.
    const auto refusal = [&](unsigned vid, unsigned pid, const std::set<std::string>& in) { return usb_refusal(*find(vid, pid), in, host_net, disks); };
    CHECK(refusal(0x2341, 0x8036, {}) == "it is a keyboard, mouse or other input device");
    CHECK(usb_device_kind(*find(0x2341, 0x8036), host_net) == std::optional<std::string>("serial"));   // the beta.1 filter alone offered it
    CHECK(refusal(0x1A86, 0x7523, inputs) == "this computer uses it for input");
    CHECK(refusal(0x0A12, 0x0001, inputs) == "this computer uses it for input");
    CHECK(refusal(0x0A12, 0x0001, {}) == "Bluetooth adapters aren't offered (L-328)");
    CHECK(refusal(0x05AC, 0x0250, {}) == "it has no readable configuration");
    // U-1: the class rules, with the reason the Manager shows.
    CHECK(refusal(0x05E3, 0x0610, {}) == "it is a USB hub");
    CHECK(refusal(0x0781, 0x5567, {}) == "it is a disk or other storage device");
    CHECK(refusal(0x046D, 0xC31C, {}) == "it is a keyboard, mouse or other input device");
    CHECK(refusal(0x0BDA, 0xB851, {}) == "this computer uses it for its network");
    CHECK(refusal(0x046D, 0x08B6, inputs).empty());
    CHECK(refusal(0x0BDA, 0x0129, {}) == "it is a disk or other storage device");
    CHECK(refusal(0x1234, 0x5678, {}) == "this computer uses it as a disk");
    CHECK(refusal(0x10C4, 0xEA60, inputs).empty() && refusal(0x05AC, 0x12A8, inputs).empty());
    // The RTL8851BU has Bluetooth interfaces but backs wlan0: never offered.
    CHECK(usb_device_kind(*find(0x0BDA, 0xB851), {}) == std::optional<std::string>("bluetooth"));
    CHECK(!usb_device_kind(*find(0x0BDA, 0xB851), host_net));

    {   // Review I2: saved choices of a device refused now are taken back (highest row first: reims-ctl renumbers).
        const UsbHostState host = read_usb_host_sysfs(sys);
        CHECK(host.known && host.infos.size() == 14 && host.disks == disks && host.inputs == inputs && host.net == host_net);
        CHECK(!read_usb_host_sysfs(sys / "missing").known);
        const std::string saved =
            " 1. [x] Hub  [05e3:0610]\n 2. [x] Apple iPhone  [05ac:12a8]\n 3. [x] Reader  [0bda:0129]  port 3-17\n"
            " 4. [ ] Stick  [0781:5567]\n 5. [x] Gone  [1111:2222]  not plugged in\n";
        std::vector<std::string> ran, logged;
        const auto reims = [&](const std::string& a) { ran.push_back(a); return 0; };
        const auto log = [&](const std::string& l) { logged.push_back(l); };
        CHECK(usb_drop_refused_choices("work", saved, host, reims, log).empty());
        // Review N2: a plugged device is named by its port, not by a row number a re-plug could shift.
        CHECK((ran == std::vector<std::string>{"usb work --remove 3-17", "usb work --remove 3-3"}));
        CHECK(logged.size() == 2 && logged[0] == "USB: took back the saved choice 0bda:0129: it is a disk or other storage device");
        ran.clear();
        CHECK(usb_drop_refused_choices("work", saved, UsbHostState{}, reims, log).empty() && ran.empty());   // not read whole: nothing judged
        const auto failing = [&](const std::string& a) { ran.push_back(a); return 1; };
        CHECK(!usb_drop_refused_choices("work", saved, host, failing, log).empty());
    }
    const UsbDevice ip{3, 5, 0x12A8, 0x05AC, "apple", "2"};
    CHECK((reims_usb_args("quince-default", true, ip) == std::vector<std::string>{"usb", "quince-default", "--add", "3-2"}));
    CHECK((reims_usb_args("quince-default", false, ip) == std::vector<std::string>{"usb", "quince-default", "--remove", "3-2"}));
    const UsbDevice deep{3, 5, 0x6001, 0x0403, "serial", ""};
    CHECK((reims_usb_args("work", true, deep) == std::vector<std::string>{"usb", "work", "--add", "0403:6001"}));
    CHECK(usb_device_id(ip) == "3-p2-4776");

    // reims-ctl usb <vm>'s list: the chosen rows' IDs and, where printed, ports.
    const std::string listing =
        " 1. [x] Apple iPhone  [05ac:12a8]\n"
        " 2. [ ] CP2102 [x] fake  [10c4:ea60]\n"
        " 3. [x] FT232R  [0403:6001]  serial, port 3-4\n"
        " 4. [x] Gone  [1a86:7523]  not plugged in\n"
        " 5. [x] Away  [1a86:55d3]  not plugged in at 3-9, x\n"
        " 6. [x] Odd  [1a86:55d4]  port 3-9;rm\n"
        "Give quince-default one with: reims-ctl usb quince-default --add NUMBER\n";
    const auto chosen = reims_usb_chosen(listing);
    CHECK(chosen.size() == 5 && chosen[3].port == "3-9" && chosen[4].port.empty());
    CHECK(chosen[0].row == 1 && chosen[1].row == 3 && chosen[4].row == 6);   // reims-ctl's own numbers (N1)   // a port not in Linux's form is dropped
    CHECK(reims_usb_listing_known(listing) && !reims_usb_listing_known("{}") && reims_usb_listing_known("No USB devices are plugged into this host, other than hubs.\n"));
    CHECK(usb_chosen(chosen, ip));
    CHECK(!usb_chosen(chosen, {3, 5, 0xEA60, 0x10C4, "serial", "1"}));                   // a name holding "[x]" is not chosen
    CHECK(usb_chosen(chosen, {3, 6, 0x6001, 0x0403, "serial", "4"}));                    // its port
    CHECK(!usb_chosen(chosen, {3, 6, 0x6001, 0x0403, "serial", "5"}));                   // its twin on another port
    return 0;
}

} // namespace

int main() {
    const fs::path base = fs::temp_directory_path() / ("quince-usb-sysfs-" + std::to_string(getpid()));
    std::error_code ec;
    fs::remove_all(base, ec);
    const int rc = run(base);
    fs::remove_all(base, ec);
    if (rc == 0) std::cout << "quince_usb_sysfs_tests passed\n";
    return rc;
}
