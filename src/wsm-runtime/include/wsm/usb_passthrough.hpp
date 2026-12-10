#pragma once
#include <windows.h>
#include <cfgmgr32.h>
#include <setupapi.h>
#include <cstdint>
#include <cwchar>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace wsm::runtime {
// A USB device as libusb describes it, before the filter. Interface classes come from the active
// (else the first) configuration; empty when libusb could not read it.
struct UsbInterfaceClass { uint8_t cls = 0, sub = 0, protocol = 0; };
struct UsbDeviceInfo {
    unsigned bus = 0, address = 0, vendor = 0, product = 0;
    uint8_t cls = 0, sub = 0, protocol = 0;          // device descriptor class triple
    std::vector<UsbInterfaceClass> interfaces;
    std::string port;                                // QEMU's hostport ("1.4.2"); empty if unknown
};

// A device WSMac offers to macOS. kind: "apple" (iPhone, iPad), "bluetooth" (an adapter: Windows
// loses it meanwhile; macOS drives only Apple-compatible Broadcom chips by itself) or "serial"
// (USB-serial bridges and boards with native USB such as the ESP32-S3 and ESP32-C6).
struct UsbDevice { unsigned bus, address, product, vendor; std::string kind, port; };

inline uint32_t usb_vid_pid(unsigned vendor, unsigned product) { return ((vendor & 0xFFFF) << 16) | (product & 0xFFFF); }

// The filter (H11-2). Returns the kind, or nullopt when the device is refused. host_network holds
// the vid:pid of every USB device that backs a Windows network adapter (host_network_usb_ids).
// Refusals come first and win over every allow rule:
//  - hubs; HID boot devices (the keyboard and mouse in use); mass storage (the host's disks);
//  - any device Windows uses as a network adapter, and any device with a network interface
//    (CDC ECM, ATM, MDLM, EEM, NCM, MBIM; RNDIS). Passing one through can cut the host's
//    internet: this host's Wi-Fi is the RTL8851BU (0BDA:B851), the same USB device as its
//    Bluetooth radio.
inline std::optional<std::string> usb_device_kind(const UsbDeviceInfo& d, const std::set<uint32_t>& host_network) {
    std::vector<UsbInterfaceClass> all = d.interfaces;
    all.push_back({d.cls, d.sub, d.protocol});
    const auto any = [&all](auto pred) { for (const auto& c : all) if (pred(c)) return true; return false; };
    const bool refused = host_network.count(usb_vid_pid(d.vendor, d.product)) > 0 ||
        any([](const UsbInterfaceClass& c) {
            if (c.cls == 0x09 || c.cls == 0x08 || (c.cls == 0x03 && c.sub == 0x01)) return true;
            if (c.cls == 0x02 && (c.sub == 0x06 || c.sub == 0x07 || c.sub == 0x0A || c.sub == 0x0C ||
                                  c.sub == 0x0D || c.sub == 0x0E)) return true;
            return (c.cls == 0xE0 && c.sub == 0x01 && c.protocol == 0x03) ||    // RNDIS
                   (c.cls == 0xEF && c.sub == 0x04 && c.protocol == 0x01);      // RNDIS over Ethernet
        });
    if (refused) return std::nullopt;
    if (d.vendor == 0x05AC) return "apple";
    if (any([](const UsbInterfaceClass& c) { return c.cls == 0xE0 && c.sub == 0x01 && c.protocol == 0x01; }))
        return "bluetooth";
    // Espressif (native USB-Serial/JTAG), Silicon Labs CP210x, WCH CH34x, FTDI, Prolific PL2303.
    const bool serial_chip = d.vendor == 0x303A || (d.vendor == 0x10C4 && d.product == 0xEA60) ||
                             d.vendor == 0x1A86 || d.vendor == 0x0403 || d.vendor == 0x067B;
    if (serial_chip || d.cls == 0x02 || any([](const UsbInterfaceClass& c) { return c.cls == 0x02 && c.sub == 0x02; }))
        return "serial";   // CDC-ACM; the CDC network subclasses were refused above
    return std::nullopt;
}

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

// vid:pid of the USB device behind one Windows network adapter. chain: the adapter's device
// instance ID, then its parents'. The first "USB\VID_xxxx&PID_yyyy" wins. A Bluetooth PAN
// adapter (BTH\...) is skipped: every Bluetooth radio has one.
inline std::optional<uint32_t> usb_id_of_network_adapter(const std::vector<std::wstring>& chain) {
    if (chain.empty() || _wcsnicmp(chain[0].c_str(), L"BTH", 3) == 0) return std::nullopt;
    for (const auto& id : chain) {
        unsigned vid = 0, pid = 0;
        if (_wcsnicmp(id.c_str(), L"USB\\VID_", 8) == 0 && swscanf_s(id.c_str() + 8, L"%4x&PID_%4x", &vid, &pid) == 2)
            return usb_vid_pid(vid, pid);
    }
    return std::nullopt;
}

// Every present Windows network adapter (device class Net) that sits on a USB device. False when
// the list cannot be read: the caller then lists nothing (fail closed).
inline bool host_network_usb_ids(std::set<uint32_t>& out) {
    static const GUID net = {0x4d36e972, 0xe325, 0x11ce, {0xbf, 0xc1, 0x08, 0x00, 0x2b, 0xe1, 0x03, 0x18}};  // GUID_DEVCLASS_NET
    HDEVINFO set = SetupDiGetClassDevsW(&net, nullptr, nullptr, DIGCF_PRESENT);
    if (set == INVALID_HANDLE_VALUE) return false;
    SP_DEVINFO_DATA info{}; info.cbSize = sizeof(info);
    DWORD i = 0;
    for (; SetupDiEnumDeviceInfo(set, i, &info); ++i) {
        std::vector<std::wstring> chain;
        DEVINST node = info.DevInst;
        for (int depth = 0; depth < 8; ++depth) {
            wchar_t id[MAX_DEVICE_ID_LEN + 1] = {};
            if (CM_Get_Device_IDW(node, id, MAX_DEVICE_ID_LEN, 0) != CR_SUCCESS) break;
            chain.emplace_back(id);
            if (CM_Get_Parent(&node, node, 0) != CR_SUCCESS) break;
        }
        if (auto v = usb_id_of_network_adapter(chain)) out.insert(*v);
    }
    const bool ok = GetLastError() == ERROR_NO_MORE_ITEMS;
    SetupDiDestroyDeviceInfoList(set);
    return ok;
}

// Enumerate the devices WSMac offers, using the same libusb shipped with QEMU. Listing does not
// open or rebind a device. Attaching still requires a suitable Windows driver and an explicit user action.
inline bool enumerate_usb(const std::string& root, std::vector<UsbDevice>& result) {
    std::set<uint32_t> host_network;
    if (!host_network_usb_ids(host_network)) return false;
    const std::string dll = root + "\\runtime\\reims-ctl\\qemu\\current\\bin\\libusb-1.0.dll";
    HMODULE lib = LoadLibraryA(dll.c_str());
    if (!lib) return false;
    struct Descriptor { uint8_t len, type; uint16_t usb; uint8_t cls, sub, protocol, packet;
        uint16_t vendor, product, release; uint8_t manufacturer, name, serial, configs; };
    static_assert(sizeof(Descriptor) == 18, "libusb descriptor layout");
    // libusb.h's libusb_interface_descriptor, libusb_interface and libusb_config_descriptor.
    struct IfDesc { uint8_t len, type, number, alt, endpoints, cls, sub, protocol, name;
        const void* endpoint; const unsigned char* extra; int extra_length; };
    struct Interface { const IfDesc* altsetting; int num_altsetting; };
    struct Config { uint8_t len, type; uint16_t total; uint8_t interfaces, value, name, attributes, power;
        const Interface* ifaces; const unsigned char* extra; int extra_length; };
    using Init = int (*)(void**); using Exit = void (*)(void*);
    using List = intptr_t (*)(void*, void***); using Free = void (*)(void**, int);
    using Desc = int (*)(void*, Descriptor*); using Number = uint8_t (*)(void*);
    using Ports = int (*)(void*, uint8_t*, int);
    using ActiveConfig = int (*)(void*, Config**); using GetConfig = int (*)(void*, uint8_t, Config**);
    using FreeConfig = void (*)(Config*);
    auto init = reinterpret_cast<Init>(GetProcAddress(lib, "libusb_init"));
    auto exit = reinterpret_cast<Exit>(GetProcAddress(lib, "libusb_exit"));
    auto list = reinterpret_cast<List>(GetProcAddress(lib, "libusb_get_device_list"));
    auto free_list = reinterpret_cast<Free>(GetProcAddress(lib, "libusb_free_device_list"));
    auto desc = reinterpret_cast<Desc>(GetProcAddress(lib, "libusb_get_device_descriptor"));
    auto bus = reinterpret_cast<Number>(GetProcAddress(lib, "libusb_get_bus_number"));
    auto address = reinterpret_cast<Number>(GetProcAddress(lib, "libusb_get_device_address"));
    auto ports = reinterpret_cast<Ports>(GetProcAddress(lib, "libusb_get_port_numbers"));
    auto active_config = reinterpret_cast<ActiveConfig>(GetProcAddress(lib, "libusb_get_active_config_descriptor"));
    auto get_config = reinterpret_cast<GetConfig>(GetProcAddress(lib, "libusb_get_config_descriptor"));
    auto free_config = reinterpret_cast<FreeConfig>(GetProcAddress(lib, "libusb_free_config_descriptor"));
    // QEMU's usb-host turns on libusb's UsbDk backend on Windows (LIBUSB_OPTION_USE_USBDK = 1)
    // when UsbDk is installed, with packaging/patches/qemu-usbdk-backend.patch (L-1104).
    // UsbDk numbers buses and addresses differently from the default WinUSB backend (a
    // Bluetooth adapter: bus 1 addr 7 here, bus 2 addr 15 for QEMU), so the list must use the same backend or device_add looks for the wrong device: iPhones never
    // connected. UsbDk also opens devices that Apple's own Windows driver holds.
    using SetOption = int (*)(void*, int, ...);
    auto set_option = reinterpret_cast<SetOption>(GetProcAddress(lib, "libusb_set_option"));
    bool ok = init && exit && list && free_list && desc && bus && address && ports && active_config && get_config && free_config;
    void* context = nullptr; void** devices = nullptr;
    if (ok) ok = init(&context) == 0;
    if (ok && set_option) set_option(context, 1 /*LIBUSB_OPTION_USE_USBDK*/);   // fails harmlessly without UsbDk
    if (ok) {
        intptr_t count = list(context, &devices); ok = count >= 0;
        for (intptr_t i = 0; i < count; ++i) {
            Descriptor d{};
            if (desc(devices[i], &d) != 0) continue;
            UsbDeviceInfo info;
            info.bus = bus(devices[i]); info.address = address(devices[i]);
            info.vendor = d.vendor; info.product = d.product; info.cls = d.cls; info.sub = d.sub; info.protocol = d.protocol;
            // libusb caches these descriptors at enumeration: reading them does not open the device.
            Config* config = nullptr;
            if (active_config(devices[i], &config) != 0 && get_config(devices[i], 0, &config) != 0) config = nullptr;
            if (config) {
                for (int f = 0; f < config->interfaces; ++f)
                    for (int a = 0; a < config->ifaces[f].num_altsetting; ++a) {
                        const IfDesc& s = config->ifaces[f].altsetting[a];
                        info.interfaces.push_back({s.cls, s.sub, s.protocol});
                    }
                free_config(config);
            }
            uint8_t path[7] = {};
            info.port = usb_port_path(path, ports(devices[i], path, 7));
            if (auto kind = usb_device_kind(info, host_network))
                result.push_back({info.bus, info.address, info.product, info.vendor, *kind, info.port});
        }
        if (devices) free_list(devices, 1);
        exit(context);
    }
    FreeLibrary(lib);
    return ok;
}
}
