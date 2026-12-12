#pragma once
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace wsm::runtime {
// A USB device as sysfs describes it (beta.1: libusb), before the filter. Interface classes come from
// the active configuration (sysfs lists only its interfaces).
struct UsbInterfaceClass {
    uint8_t cls = 0, sub = 0, protocol = 0;
    std::string driver;   // the bound driver's name ("usb-storage"), "" when none (review I1)
};
struct UsbDeviceInfo {
    unsigned bus = 0, address = 0, vendor = 0, product = 0;
    uint8_t cls = 0, sub = 0, protocol = 0;          // device descriptor class triple
    std::vector<UsbInterfaceClass> interfaces;
    std::string port;                                // Linux's port path after "<bus>-" ("1.4.2"); empty if unknown
    std::string name;                                // Linux: its sysfs name ("3-2.1"); empty from libusb
};

// A device Quince offers to macOS. kind: "apple" (iPhone, iPad), "bluetooth" (an adapter; refused
// by usb_refusal, L-328), "serial" (USB-serial bridges, CDC-ACM boards), or a generic kind by its
// interface classes, first match (U-1): "camera", "audio", "smart card", "printer", else "other".
struct UsbDevice { unsigned bus, address, product, vendor; std::string kind, port; };

inline uint32_t usb_vid_pid(unsigned vendor, unsigned product) { return ((vendor & 0xFFFF) << 16) | (product & 0xFFFF); }

// The class rules (H11-2): why a device is never offered, "" when they allow it. host_network holds
// the vid:pid of every USB device that backs a host network adapter (host_network_usb_ids_sysfs).
// The device class and every interface are checked, so one refused interface refuses a composite:
//  - hubs; HID boot devices (the keyboard and mouse in use); mass storage (the host's disks);
//  - any device the host uses as a network adapter, and any device with a network interface
//    (CDC ECM, ATM, MDLM, EEM, NCM, MBIM; RNDIS). Passing one through can cut the host's
//    internet: this host's Wi-Fi is the RTL8851BU (0BDA:B851), the same USB device as its
//    Bluetooth radio.
inline std::string usb_class_refusal(const UsbDeviceInfo& d, const std::set<uint32_t>& host_network) {
    if (host_network.count(usb_vid_pid(d.vendor, d.product))) return "this computer uses it for its network";
    std::vector<UsbInterfaceClass> all = d.interfaces;
    all.push_back({d.cls, d.sub, d.protocol});
    for (const auto& c : all) {
        if (c.cls == 0x09) return "it is a USB hub";
        // Review I1: also a vendor-class card reader the host drives as a disk (ums-realtek and the other ums-*).
        if (c.cls == 0x08 || c.driver == "usb-storage" || c.driver == "uas" || c.driver.rfind("ums-", 0) == 0)
            return "it is a disk or other storage device";
        if (c.cls == 0x03 && c.sub == 0x01) return "it is a keyboard, mouse or other input device";
        if ((c.cls == 0x02 && (c.sub == 0x06 || c.sub == 0x07 || c.sub == 0x0A || c.sub == 0x0C || c.sub == 0x0D || c.sub == 0x0E)) ||
            (c.cls == 0xE0 && c.sub == 0x01 && c.protocol == 0x03) ||    // RNDIS
            (c.cls == 0xEF && c.sub == 0x04 && c.protocol == 0x01))      // RNDIS over Ethernet
            return "it is a network adapter";
    }
    return {};
}

// The filter: the kind, or nullopt when the class rules refuse the device. Every device they allow
// gets a kind (U-1); usb_refusal adds Quince's input and Bluetooth rules.
inline std::optional<std::string> usb_device_kind(const UsbDeviceInfo& d, const std::set<uint32_t>& host_network) {
    if (!usb_class_refusal(d, host_network).empty()) return std::nullopt;
    std::vector<UsbInterfaceClass> all = d.interfaces;
    all.push_back({d.cls, d.sub, d.protocol});
    const auto any = [&all](auto pred) { for (const auto& c : all) if (pred(c)) return true; return false; };
    if (d.vendor == 0x05AC) return "apple";
    if (any([](const UsbInterfaceClass& c) { return c.cls == 0xE0 && c.sub == 0x01 && c.protocol == 0x01; }))
        return "bluetooth";
    // Espressif (native USB-Serial/JTAG), Silicon Labs CP210x, WCH CH34x, FTDI, Prolific PL2303.
    const bool serial_chip = d.vendor == 0x303A || (d.vendor == 0x10C4 && d.product == 0xEA60) ||
                             d.vendor == 0x1A86 || d.vendor == 0x0403 || d.vendor == 0x067B;
    if (serial_chip || d.cls == 0x02 || any([](const UsbInterfaceClass& c) { return c.cls == 0x02 && c.sub == 0x02; }))
        return "serial";   // CDC-ACM; the CDC network subclasses were refused above
    for (const auto& [cls, kind] : {std::pair<uint8_t, const char*>{0x0E, "camera"}, {0x01, "audio"}, {0x0B, "smart card"}, {0x07, "printer"}})
        if (any([cls = cls](const UsbInterfaceClass& c) { return c.cls == cls; })) return kind;
    return "other";
}

// usb_port_path, usb_qom_id and usb_host_add_command are beta.1's libusb and QMP path, kept only for
// wsmac_usb_filter_tests (unchanged by ruling 1): Linux attaches through reims-ctl usb (P3 D2).
// QEMU's usb_host_get_port (hw/usb/host-libusb.c): "1" or "1.4.2" from libusb_get_port_numbers.
// QEMU compares within a 16-byte buffer, so a longer path could never match: empty (hostaddr) then.
inline std::string usb_port_path(const uint8_t* ports, int count) {
    std::string s;
    for (int i = 0; i < count; ++i) s += (i ? "." : "") + std::to_string(ports[i]);
    return s.size() > 15 ? std::string() : s;
}

// Keyed by port when known, so it survives a re-enumeration: an ESP32 reset into its bootloader
// comes back on the same port with a new address.
inline std::string usb_device_id(const UsbDevice& d) {
    return std::to_string(d.bus) + "-" + (d.port.empty() ? std::to_string(d.address) : "p" + d.port) + "-" + std::to_string(d.product);
}
inline std::string usb_qom_id(const UsbDevice& d) {
    std::string qid = "wsmusb_" + usb_device_id(d);
    for (char& c : qid) if (c == '-') c = '_';
    return qid;
}

// QMP device_add for usb-host. QEMU opens the device that matches every filter set, and re-checks
// every 2 s, re-opening a matching device that comes back (usb_host_auto_check in
// hw/usb/host-libusb.c). hostaddr "isn't stable" (https://www.qemu.org/docs/master/system/devices/usb.html),
// so with a known port the filter is hostbus + hostport + vendorid + productid, and the attachment
// follows a re-enumeration on the same port.
inline std::string usb_host_add_command(const UsbDevice& d) {
    nlohmann::json a = {{"driver", "usb-host"}, {"bus", "xhci.0"}, {"id", usb_qom_id(d)}, {"hostbus", d.bus},
                        {"vendorid", d.vendor}, {"productid", d.product}};
    if (d.port.empty()) a["hostaddr"] = d.address; else a["hostport"] = d.port;
    return nlohmann::json{{"execute", "device_add"}, {"arguments", a}}.dump();
}

// P3 D2: Linux reads the devices from sysfs (no libusb), and attaches through reims-ctl usb.
namespace usb_detail {
// A sysfs attribute's first line, read from at most 64 bytes (a fake or odd tree is not read whole); "" when unreadable.
inline std::string attr(const std::filesystem::path& p) {
    std::ifstream in(p, std::ios::binary);
    char buf[64] = {};
    in.read(buf, sizeof buf);
    const std::string s(buf, static_cast<size_t>(in.gcount()));
    return s.substr(0, s.find('\n'));
}
inline constexpr size_t kMaxEntries = 4096;   // a sysfs directory read stops here (bounded)
// Exactly `digits` hex digits (idVendor "05ac", bDeviceClass "09"), else nullopt.
inline std::optional<unsigned> hex(const std::string& s, size_t digits) {
    if (s.size() != digits) return std::nullopt;
    unsigned v = 0;
    for (char c : s) {
        const int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (d < 0) return std::nullopt;
        v = v * 16 + static_cast<unsigned>(d);
    }
    return v;
}
// 1 to 3 decimal digits, no leading zero (a bus, port or address number), else nullopt.
inline std::optional<unsigned> dec(const std::string& s) {
    if (s.empty() || s.size() > 3 || s[0] == '0') return std::nullopt;
    unsigned v = 0;
    for (char c : s) {
        if (c < '0' || c > '9') return std::nullopt;
        v = v * 10 + static_cast<unsigned>(c - '0');
    }
    return v;
}
// Linux's name for a device by its port, "3-2.1" (reims-ctl's parse_usb_port): the bus, then 1 to 7
// port numbers. Root hubs ("usb3") and interfaces ("3-2:1.0") are not.
inline bool port_name(const std::string& n, unsigned& bus, std::string& ports) {
    const auto dash = n.find('-');
    const auto b = dash == std::string::npos ? std::nullopt : dec(n.substr(0, dash));
    if (!b) return false;
    ports = n.substr(dash + 1);
    size_t count = 0;
    for (size_t start = 0;; ++count) {
        const auto dot = ports.find('.', start);
        if (!dec(ports.substr(start, dot == std::string::npos ? std::string::npos : dot - start))) return false;
        if (dot == std::string::npos) break;
        start = dot + 1;
    }
    bus = *b;
    return count < 7;
}
} // namespace usb_detail

// From sysfs, without libusb: /sys/bus/usb/devices/<bus>-<port path> with idVendor, idProduct,
// bDeviceClass/SubClass/Protocol, busnum, devnum, and each "<dev>:<cfg>.<if>/bInterface{Class,SubClass,Protocol}".
// Port is the path after "<bus>-" with '.' kept ("4.2"), "" when longer than 15 characters.
// Device ids are untrusted: an entry with a malformed name, attribute or interface is skipped whole.
// complete (review N2): false when the folder could not be read to its end (an error, or kMaxEntries).
inline std::vector<UsbDeviceInfo> enumerate_usb_sysfs(const std::filesystem::path& sys_usb, bool* complete = nullptr) {
    namespace fs = std::filesystem;
    using namespace usb_detail;
    std::vector<std::string> names;
    std::error_code ec;
    bool whole = true;
    for (fs::directory_iterator it(sys_usb, ec), end; !ec && it != end; it.increment(ec)) {
        if (names.size() == kMaxEntries) { whole = false; break; }
        names.push_back(it->path().filename().string());
    }
    if (complete) *complete = whole && !ec;
    std::sort(names.begin(), names.end());
    std::vector<UsbDeviceInfo> out;
    for (const auto& name : names) {
        UsbDeviceInfo d;
        std::string ports;
        if (!port_name(name, d.bus, ports)) continue;
        const auto a = [&](const std::string& n, const char* f) { return attr(sys_usb / n / f); };
        const auto vid = hex(a(name, "idVendor"), 4), pid = hex(a(name, "idProduct"), 4), cls = hex(a(name, "bDeviceClass"), 2),
                   sub = hex(a(name, "bDeviceSubClass"), 2), proto = hex(a(name, "bDeviceProtocol"), 2);
        const auto bus = dec(a(name, "busnum")), address = dec(a(name, "devnum"));
        if (!vid || !pid || !cls || !sub || !proto || !bus || *bus != d.bus || !address) continue;
        bool ok = true;
        for (const auto& i : names)
            if (i.rfind(name + ":", 0) == 0) {
                const auto ic = hex(a(i, "bInterfaceClass"), 2), is = hex(a(i, "bInterfaceSubClass"), 2), ip = hex(a(i, "bInterfaceProtocol"), 2);
                if (!ic || !is || !ip) { ok = false; break; }   // unread, it could be a keyboard: not offered
                std::error_code de;   // no driver link: none bound
                d.interfaces.push_back({static_cast<uint8_t>(*ic), static_cast<uint8_t>(*is), static_cast<uint8_t>(*ip),
                                        fs::read_symlink(sys_usb / i / "driver", de).filename().string()});
            }
        if (!ok) continue;
        d.address = *address; d.vendor = *vid; d.product = *pid;
        d.cls = static_cast<uint8_t>(*cls); d.sub = static_cast<uint8_t>(*sub); d.protocol = static_cast<uint8_t>(*proto);
        d.port = ports.size() > 15 ? std::string() : ports;
        d.name = name;
        out.push_back(std::move(d));
    }
    return out;
}

// vid:pid of every USB device behind /sys/class/net/*/device (the interface's parent device).
// complete: as enumerate_usb_sysfs (a missing device link is normal: lo).
inline std::set<uint32_t> host_network_usb_ids_sysfs(const std::filesystem::path& sys_class_net, bool* complete = nullptr) {
    namespace fs = std::filesystem;
    std::set<uint32_t> out;
    std::error_code ec;
    size_t seen = 0;
    bool whole = true;
    for (fs::directory_iterator it(sys_class_net, ec), end; !ec && it != end; it.increment(ec)) {
        if (seen++ == usb_detail::kMaxEntries) { whole = false; break; }
        std::error_code e;
        const fs::path dev = fs::canonical(it->path() / "device", e);
        if (e) continue;   // lo and other virtual devices
        for (const fs::path& p : {dev, dev.parent_path()}) {
            const auto vid = usb_detail::hex(usb_detail::attr(p / "idVendor"), 4), pid = usb_detail::hex(usb_detail::attr(p / "idProduct"), 4);
            if (vid && pid) { out.insert(usb_vid_pid(*vid, *pid)); break; }
        }
    }
    if (complete) *complete = whole && !ec;
    return out;
}

// The sysfs names ("3-4") of the USB devices behind every device of a sysfs class. For class/input:
// the keyboards, mice and other input the host is using now, also through a Bluetooth adapter (its
// hci node is below the adapter's USB device). For class/block: the host's disks (review I1). Each
// entry's real path is walked up to the first USB device.
// complete: as enumerate_usb_sysfs, and false when an entry's real path can't be resolved.
inline std::set<std::string> usb_devices_below_sysfs(const std::filesystem::path& sys_class, bool* complete = nullptr) {
    namespace fs = std::filesystem;
    std::set<std::string> out;
    std::error_code ec;
    size_t seen = 0;
    bool whole = true;
    for (fs::directory_iterator it(sys_class, ec), end; !ec && it != end; it.increment(ec)) {
        if (seen++ == usb_detail::kMaxEntries) { whole = false; break; }
        std::error_code e;
        fs::path p = fs::canonical(it->path(), e);
        if (e) whole = false;
        for (int depth = 0; !e && depth < 32 && p.has_relative_path(); ++depth, p = p.parent_path()) {
            unsigned bus = 0;
            std::string ports;
            if (usb_detail::port_name(p.filename().string(), bus, ports) && usb_detail::hex(usb_detail::attr(p / "idVendor"), 4)) {
                out.insert(p.filename().string());
                break;
            }
        }
    }
    if (complete) *complete = whole && !ec;
    return out;
}

// Why Quince never offers a device (P3 D2 review C1), checked before usb_device_kind; "" when it may.
// The Manager shows it on the greyed-out row (U-1).
// The keyboard and mouse the user types with can never be taken: any HID interface (boot or not,
// as on a Leonardo or ESP32-S3 keyboard + serial board), any device behind a current input device,
// and every Bluetooth adapter (L-328) are refused. Without readable interfaces (no active
// configuration) a device can't be judged: refused (fail closed). Then the class rules (usb_class_refusal).
inline std::string usb_refusal(const UsbDeviceInfo& d, const std::set<std::string>& input_devices, const std::set<uint32_t>& host_network,
                               const std::set<std::string>& disks) {
    if (d.interfaces.empty()) return "it has no readable configuration";
    if (input_devices.count(d.name)) return "this computer uses it for input";
    if (disks.count(d.name)) return "this computer uses it as a disk";
    if (auto why = usb_class_refusal(d, host_network); !why.empty()) return why;
    std::vector<UsbInterfaceClass> all = d.interfaces;
    all.push_back({d.cls, d.sub, d.protocol});
    for (const auto& c : all) {
        if (c.cls == 0x03) return "it is a keyboard, mouse or other input device";
        if (c.cls == 0xE0 && c.sub == 0x01 && c.protocol == 0x01) return "Bluetooth adapters aren't offered (L-328)";
    }
    return {};
}

// reims-ctl usb's arguments: by Linux's port name ("3-2") when known, else by "vvvv:pppp".
inline std::vector<std::string> reims_usb_args(const std::string& vm, bool add, const UsbDevice& d) {
    char id[10];
    std::snprintf(id, sizeof id, "%04x:%04x", d.vendor & 0xFFFFu, d.product & 0xFFFFu);
    return {"usb", vm, add ? "--add" : "--remove", d.port.empty() ? std::string(id) : std::to_string(d.bus) + "-" + d.port};
}

// The VM's chosen devices from `reims-ctl usb <vm>`: rows " 1. [x] <name>  [vvvv:pppp]  <notes>".
// The ids are the line's last bracket (a device names itself, so its name may hold brackets); the
// port is the "port 3-2" note, printed only when another device has the same ids.
// row: reims-ctl's own number for the row, which names it to --remove whatever else shares its ids (review N1).
struct UsbChoice { uint32_t ids = 0; std::string port; unsigned row = 0; };
inline std::vector<UsbChoice> reims_usb_chosen(const std::string& listing) {
    std::vector<UsbChoice> out;
    size_t pos = 0;
    while (pos < listing.size()) {
        const auto eol = listing.find('\n', pos);
        const std::string line = listing.substr(pos, eol == std::string::npos ? std::string::npos : eol - pos);
        pos = eol == std::string::npos ? listing.size() : eol + 1;
        const auto dot = line.find(". [x] ");
        const auto open = line.rfind('[');
        if (dot == std::string::npos || line.find_first_not_of(" 0123456789") != dot || dot == 0 || open == std::string::npos ||
            open < dot + 6 || line.size() < open + 11 || line[open + 5] != ':' || line[open + 10] != ']')
            continue;
        const auto vid = usb_detail::hex(line.substr(open + 1, 4), 4), pid = usb_detail::hex(line.substr(open + 6, 4), 4);
        if (!vid || !pid) continue;
        const auto row = usb_detail::dec(line.substr(line.find_first_not_of(' '), dot - line.find_first_not_of(' ')));
        if (!row) continue;
        UsbChoice c{usb_vid_pid(*vid, *pid), {}, *row};
        const std::string notes = line.substr(open + 11);
        for (const std::string key : {"port ", "not plugged in at "})
            if (const auto p = notes.find(key); p != std::string::npos && c.port.empty()) {
                const auto end = notes.find(',', p);
                c.port = notes.substr(p + key.size(), end == std::string::npos ? std::string::npos : end - p - key.size());
                unsigned bus = 0;
                std::string ports;
                if (!usb_detail::port_name(c.port, bus, ports)) c.port.clear();   // only Linux's port form ("3-2.1")
            }
        out.push_back(c);
    }
    return out;
}
// Whether `reims-ctl usb <vm>` printed its list (rows, or its "Give" or "No USB devices" line): an
// unknown format must not read as "nothing chosen" (review M2).
inline bool reims_usb_listing_known(const std::string& listing) {
    return listing.find(". [") != std::string::npos || listing.find("\nGive ") != std::string::npos || listing.rfind("Give ", 0) == 0 ||
           listing.find("No USB devices are plugged") != std::string::npos;
}
inline bool usb_chosen(const std::vector<UsbChoice>& chosen, const UsbDevice& d) {
    for (const auto& c : chosen)
        if (c.ids == usb_vid_pid(d.vendor, d.product) && (c.port.empty() || (!d.port.empty() && c.port == std::to_string(d.bus) + "-" + d.port)))
            return true;
    return false;
}

// What the rules need from sysfs (<sys>/bus/usb/devices, class/input, class/net, class/block).
// known: false when any of them was not read whole; then nothing may be offered (review N2).
struct UsbHostState { std::vector<UsbDeviceInfo> infos; std::set<std::string> inputs, disks; std::set<uint32_t> net; bool known = false; };
inline UsbHostState read_usb_host_sysfs(const std::filesystem::path& sys) {
    UsbHostState h;
    bool usb_ok = false, input_ok = false, net_ok = false, block_ok = false;
    h.infos = enumerate_usb_sysfs(sys / "bus" / "usb" / "devices", &usb_ok);
    h.inputs = usb_devices_below_sysfs(sys / "class" / "input", &input_ok);
    h.disks = usb_devices_below_sysfs(sys / "class" / "block", &block_ok);
    h.net = host_network_usb_ids_sysfs(sys / "class" / "net", &net_ok);
    h.known = usb_ok && input_ok && net_ok && block_ok;
    if (!h.known) h.infos.clear();
    return h;
}

// Review I2: reims-ctl gives every saved choice to macOS at each start and re-plug, by vid:pid, with
// no class rule. This takes back each choice that matches a plugged-in device Quince refuses now
// (`reims-ctl usb <vm> --remove <bus-port>` for a device with a short port, as detach does, so a re-plug that
// re-sorts reims-ctl's rows can't make it name another choice (review N2); else by row, highest first:
// reims-ctl renumbers after a removal) and
// logs one line each. An unplugged choice can't be judged and stays; with host state not known,
// nothing is judged. Returns "" or the first removal reims-ctl refused.
inline std::string usb_drop_refused_choices(const std::string& vm, const std::string& listing, const UsbHostState& host,
                                            const std::function<int(const std::string&)>& reims,
                                            const std::function<void(const std::string&)>& log) {
    if (!host.known) return {};
    auto chosen = reims_usb_chosen(listing);
    std::sort(chosen.begin(), chosen.end(), [](const UsbChoice& a, const UsbChoice& b) { return a.row > b.row; });
    for (const auto& c : chosen)
        for (const auto& i : host.infos) {
            if (usb_vid_pid(i.vendor, i.product) != c.ids || (!c.port.empty() && c.port != i.name)) continue;
            const std::string why = usb_refusal(i, host.inputs, host.net, host.disks);
            if (why.empty()) continue;
            char ids[10];
            std::snprintf(ids, sizeof ids, "%04x:%04x", c.ids >> 16, c.ids & 0xFFFFu);
            const std::string arg = i.port.empty() ? std::to_string(c.row) : std::to_string(i.bus) + "-" + i.port;
            if (reims("usb " + vm + " --remove " + arg) != 0)
                return "Quince couldn't take back the saved USB choice " + std::string(ids) + " (" + why + ").";
            log("USB: took back the saved choice " + std::string(ids) + ": " + why);
            break;
        }
    return {};
}
}
