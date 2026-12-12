// H11-2 (beta.1 import, P3 D2): which USB devices WSMac offers to macOS, and the QMP filter that follows a re-enumeration.
#include "wsm/usb_passthrough.hpp"

#include <iostream>

#define CHECK(cond) do { \
    if (!(cond)) { \
        std::cerr << "CHECK FAILED at line " << __LINE__ << ": " #cond "\n"; \
        return 1; \
    } \
} while (0)

using namespace wsm::runtime;

static UsbDeviceInfo dev(unsigned vendor, unsigned product, std::vector<UsbInterfaceClass> ifs, uint8_t cls = 0) {
    UsbDeviceInfo d; d.bus = 1; d.address = 7; d.vendor = vendor; d.product = product; d.cls = cls;
    d.interfaces = std::move(ifs); d.port = "4"; return d;
}

int main() {
    const std::set<uint32_t> none;
    const auto kind = [&](const UsbDeviceInfo& d, const std::set<uint32_t>& net) { return usb_device_kind(d, net).value_or("refused"); };

    {   // allow_list_serial_chips: native ESP32 USB-Serial/JTAG and the common USB-serial bridges.
        CHECK(kind(dev(0x303A, 0x1001, {{0x02, 0x02, 0x00}, {0x0A, 0x00, 0x00}, {0xFF, 0xFF, 0x01}}, 0xEF), none) == "serial");
        CHECK(kind(dev(0x10C4, 0xEA60, {{0xFF, 0x00, 0x00}}), none) == "serial");
        CHECK(kind(dev(0x1A86, 0x7523, {{0xFF, 0x01, 0x02}}), none) == "serial");
        CHECK(kind(dev(0x1A86, 0x55D3, {{0x02, 0x02, 0x01}, {0x0A, 0x00, 0x00}}, 0x02), none) == "serial");
        CHECK(kind(dev(0x0403, 0x6001, {{0xFF, 0xFF, 0xFF}}), none) == "serial");
        CHECK(kind(dev(0x067B, 0x2303, {{0xFF, 0x00, 0x00}}), none) == "serial");
        // Other Silicon Labs products are not CP210x serial bridges: offered as generic devices (U-1).
        CHECK(kind(dev(0x10C4, 0x8A2A, {{0xFF, 0x00, 0x00}}), none) == "other");
    }
    {   // cdc_acm_by_interface: any CDC-ACM device, by device class or by interface.
        CHECK(kind(dev(0x2E8A, 0x000A, {{0x02, 0x02, 0x00}, {0x0A, 0x00, 0x00}}, 0xEF), none) == "serial");
        CHECK(kind(dev(0x1234, 0x5678, {}, 0x02), none) == "serial");
        CHECK(kind(dev(0x1234, 0x5678, {{0xFF, 0x00, 0x00}}), none) == "other");   // unknown vendor class: generic (U-1)
    }
    {   // apple_and_bluetooth_kept: the inherited kinds; Bluetooth now also by interface.
        CHECK(kind(dev(0x05AC, 0x12A8, {{0x06, 0x01, 0x01}, {0xFF, 0xFE, 0x02}}), none) == "apple");
        CHECK(kind(dev(0x0A12, 0x0001, {{0xE0, 0x01, 0x01}}, 0xE0), none) == "bluetooth");
        CHECK(kind(dev(0x0B05, 0x190E, {{0xE0, 0x01, 0x01}, {0xFF, 0xFF, 0xFF}}), none) == "bluetooth");
    }
    {   // host_wifi_rtl8851bu_refused: the host's Wi-Fi + Bluetooth combo is never offered while
        // Windows uses it as a network adapter, though its interface 0 is Bluetooth.
        const auto rtl = dev(0x0BDA, 0xB851, {{0xE0, 0x01, 0x01}, {0xE0, 0x01, 0x01}, {0xFF, 0xFF, 0xFF}});
        const std::set<uint32_t> net = {usb_vid_pid(0x0BDA, 0xB851)};
        CHECK(kind(rtl, net) == "refused");
        // Even an allow-listed vendor is refused when Windows networks through it.
        CHECK(kind(dev(0x303A, 0x1001, {{0x02, 0x02, 0x00}}), {usb_vid_pid(0x303A, 0x1001)}) == "refused");
        CHECK(kind(dev(0x05AC, 0x12A8, {}), {usb_vid_pid(0x05AC, 0x12A8)}) == "refused");
    }
    {   // network_interfaces_refused: CDC ECM/NCM/EEM/MBIM and RNDIS, whatever else the device has.
        for (int sub : {0x06, 0x07, 0x0A, 0x0C, 0x0D, 0x0E})
            CHECK(kind(dev(0x303A, 0x4001, {{0x02, 0x02, 0x00}, {0x02, static_cast<uint8_t>(sub), 0x00}}), none) == "refused");
        CHECK(kind(dev(0x1A86, 0x0001, {{0xE0, 0x01, 0x03}}), none) == "refused");
        CHECK(kind(dev(0x0403, 0x0001, {{0xEF, 0x04, 0x01}}), none) == "refused");
        CHECK(kind(dev(0x05AC, 0x12A8, {{0x02, 0x0D, 0x00}}), none) == "refused");
    }
    {   // hubs_input_storage_refused
        CHECK(kind(dev(0x05AC, 0x1006, {{0x09, 0x00, 0x00}}, 0x09), none) == "refused");
        CHECK(kind(dev(0x05AC, 0x0267, {{0x03, 0x01, 0x01}}), none) == "refused");   // a USB keyboard
        CHECK(kind(dev(0x0403, 0x0002, {{0x03, 0x01, 0x02}}), none) == "refused");   // a boot mouse
        CHECK(kind(dev(0x1A86, 0x0003, {{0x08, 0x06, 0x50}}), none) == "refused");   // a disk
    }
    {   // generic_devices_offered (U-1): any device no refusal matches, named by its first known interface class.
        // Logitech C920e (UVC camera + audio, IAD composite): a camera.
        const auto c920 = dev(0x046D, 0x08B6, {{0x0E, 0x01, 0x00}, {0x0E, 0x02, 0x00}, {0x01, 0x01, 0x00}, {0x01, 0x02, 0x00}}, 0xEF);
        CHECK(kind(c920, none) == "camera" && usb_class_refusal(c920, none).empty());
        CHECK(kind(dev(0x0D8C, 0x0014, {{0x01, 0x01, 0x00}, {0x01, 0x02, 0x00}}), none) == "audio");
        CHECK(kind(dev(0x0A5C, 0x5832, {{0x0B, 0x00, 0x00}}), none) == "smart card");
        CHECK(kind(dev(0x04B8, 0x0005, {{0x07, 0x01, 0x02}}), none) == "printer");
        CHECK(kind(dev(0x1234, 0x0001, {{0xFF, 0x00, 0x00}, {0xFE, 0x01, 0x01}}), none) == "other");
    }
    {   // storage_drivers_refused (review I1): a vendor-class card reader the host drives as a disk.
        for (const char* drv : {"usb-storage", "uas", "ums-realtek"}) {
            const auto reader = dev(0x0BDA, 0x0129, {{0xFF, 0xFF, 0xFF, drv}}, 0xFF);
            CHECK(kind(reader, none) == "refused" && usb_class_refusal(reader, none) == "it is a disk or other storage device");
        }
        CHECK(kind(dev(0x0BDA, 0x0129, {{0xFF, 0xFF, 0xFF, "rtsx_usb"}}, 0xFF), none) == "other");   // another driver: not storage
        // review M8: a vendor-class device with a HID interface is refused too.
        CHECK(usb_refusal(dev(0x1234, 0x0009, {{0x03, 0x00, 0x00}}, 0xFF), {}, none, {}) == "it is a keyboard, mouse or other input device");
    }
    {   // composite_refusals_win (U-1): one refused interface refuses the whole device, with a reason.
        const auto cam_disk = dev(0x046D, 0x0001, {{0x0E, 0x01, 0x00}, {0x08, 0x06, 0x50}}, 0xEF);
        CHECK(kind(cam_disk, none) == "refused" && usb_class_refusal(cam_disk, none) == "it is a disk or other storage device");
        const auto cam_kbd = dev(0x046D, 0x0002, {{0x0E, 0x01, 0x00}, {0x03, 0x01, 0x01}}, 0xEF);
        CHECK(kind(cam_kbd, none) == "refused" && usb_class_refusal(cam_kbd, none) == "it is a keyboard, mouse or other input device");
        const auto hub = dev(0x05E3, 0x0610, {{0x09, 0x00, 0x00}}, 0x09);
        CHECK(kind(hub, none) == "refused" && usb_class_refusal(hub, none) == "it is a USB hub");
        CHECK(usb_class_refusal(dev(0x1234, 0x0003, {{0x02, 0x0D, 0x00}}), none) == "it is a network adapter");
        CHECK(usb_class_refusal(dev(0x0BDA, 0xB851, {{0xFF, 0xFF, 0xFF}}), {usb_vid_pid(0x0BDA, 0xB851)}) == "this computer uses it for its network");
    }
    // network_adapter_ids (beta.1) deleted with usb_id_of_network_adapter: it parsed Windows device
    // instance IDs. Linux finds the host network adapters in sysfs (quince_usb_sysfs_tests).
    {   // port_path: QEMU's hostport format.
        const uint8_t p[] = {1, 4, 2};
        CHECK(usb_port_path(p, 3) == "1.4.2");
        CHECK(usb_port_path(p, 1) == "1");
        CHECK(usb_port_path(p, 0).empty() && usb_port_path(p, -5).empty());   // libusb error
        const uint8_t deep[] = {100, 100, 100, 100, 100};
        CHECK(usb_port_path(deep, 5).empty());   // longer than QEMU's 15-character buffer
    }
    {   // attach_follows_reenumeration: with a port, no hostaddr; the id ignores the address.
        UsbDevice esp{1, 7, 0x1001, 0x303A, "serial", "4"};
        const auto cmd = nlohmann::json::parse(usb_host_add_command(esp));
        const auto& a = cmd["arguments"];
        CHECK(cmd["execute"] == "device_add" && a["driver"] == "usb-host" && a["bus"] == "xhci.0");
        CHECK(a["hostbus"] == 1 && a["hostport"] == "4" && !a.contains("hostaddr"));
        CHECK(a["vendorid"] == 0x303A && a["productid"] == 0x1001);
        CHECK(a["id"] == "wsmusb_1_p4_4097");
        UsbDevice after_reset = esp; after_reset.address = 9;
        CHECK(usb_device_id(after_reset) == usb_device_id(esp));
        UsbDevice no_port = esp; no_port.port.clear();
        const auto cmd2 = nlohmann::json::parse(usb_host_add_command(no_port));
        CHECK(cmd2["arguments"]["hostaddr"] == 7 && !cmd2["arguments"].contains("hostport"));
        CHECK(cmd2["arguments"]["id"] == "wsmusb_1_7_4097");
        CHECK(usb_device_id(no_port) == "1-7-4097");
    }
    std::cout << "wsmac_usb_filter_tests passed\n";
    return 0;
}
