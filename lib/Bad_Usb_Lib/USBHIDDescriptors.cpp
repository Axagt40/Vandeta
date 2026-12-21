#include "USBHIDDescriptors.h"

#if CONFIG_TINYUSB_HID_ENABLED

#include "USBHID.h"
#include "ds4_ps4_profile.h"

#include <USB.h>
#include <tusb.h>

#include <stdio.h>
#include <string.h>

namespace {

enum DescriptorMode : uint8_t {
    DESC_FRAMEWORK = 0,
    DESC_SIMPLE = 1,
    DESC_DS4 = 2,
};

static DescriptorMode s_mode = DESC_FRAMEWORK;
static uint16_t s_vid = 0x303A;
static uint16_t s_pid = 0x4004;
static char s_mfg[64] = "Bruce";
static char s_product[64] = "Bruce BadUSB";
static char s_serial[40] = "";
static bool s_hasSerial = true;
static uint16_t s_reportLen = 0;
static uint8_t s_interfaceProtocol = 0;

// 41-byte configuration: config header, one HID interface, HID descriptor,
// interrupt IN (0x81) and OUT (0x01) endpoints. The report descriptor length
// is patched into bytes 25/26 at runtime.
static uint8_t s_simpleConfig[41] = {
    0x09, 0x02, 0x29, 0x00, 0x01, 0x01, 0x00, 0x80, 0x32,
    0x09, 0x04, 0x00, 0x00, 0x02, 0x03, 0x00, 0x00, 0x00,
    0x09, 0x21, 0x11, 0x01, 0x00, 0x01, 0x22, 0x00, 0x00,
    0x07, 0x05, 0x81, 0x03, 0x40, 0x00, 0x01,
    0x07, 0x05, 0x01, 0x03, 0x40, 0x00, 0x01,
};

// The framework's own config descriptor is private to esp32-hal-tinyusb.c, so
// when no HID device is registered (Mass Storage and other non-HID USB modes)
// this module must answer with the matching single-interface MSC descriptor
// instead of the HID one. Endpoint 1/1 is what the framework's MSC loader
// allocates on a boot where HID was never enabled.
static uint8_t s_mscConfig[9 + TUD_MSC_DESC_LEN] = {
    TUD_CONFIG_DESCRIPTOR(
        1, 1, 5, sizeof(s_mscConfig), TUSB_DESC_CONFIG_ATT_SELF_POWERED, 500
    ),
    TUD_MSC_DESCRIPTOR(0, 4, 1, 0x81, CFG_TUD_ENDPOINT_SIZE),
};

static tusb_desc_device_t s_devDesc;

const char *frameworkManufacturer() { return USB.manufacturerName(); }
const char *frameworkProduct() { return USB.productName(); }

const char *frameworkSerial() {
    const char *s = USB.serialNumber();
    if (!s || !s[0] || strcmp(s, "__MAC__") == 0) {
        static char mac[32];
        uint64_t m = ESP.getEfuseMac();
        snprintf(mac, sizeof(mac), "%04X%08X", (uint32_t)(m >> 32), (uint32_t)m);
        return mac;
    }
    return s;
}

const char *effectiveSerial() {
    if (!s_hasSerial) return nullptr;
    if (s_serial[0] && strcmp(s_serial, "__MAC__") != 0) return s_serial;
    return frameworkSerial();
}

void fillIdentity(DescriptorMode mode) {
    memset(&s_devDesc, 0, sizeof(s_devDesc));
    s_devDesc.bLength = sizeof(tusb_desc_device_t);
    s_devDesc.bDescriptorType = TUSB_DESC_DEVICE;
    s_devDesc.bNumConfigurations = 1;
    s_devDesc.bMaxPacketSize0 = CFG_TUD_ENDPOINT0_SIZE;

    if (mode == DESC_FRAMEWORK) {
        s_devDesc.bcdUSB = USB.usbVersion();
        s_devDesc.bDeviceClass = USB.usbClass();
        s_devDesc.bDeviceSubClass = USB.usbSubClass();
        s_devDesc.bDeviceProtocol = USB.usbProtocol();
        s_devDesc.idVendor = USB.VID();
        s_devDesc.idProduct = USB.PID();
        s_devDesc.bcdDevice = USB.firmwareVersion();
        s_devDesc.iManufacturer = 1;
        s_devDesc.iProduct = 2;
        s_devDesc.iSerialNumber = 3;
        return;
    }

    // Both Wifi HID and the DS4 profile report device class 0, not the
    // framework's MISC/IAD class.
    s_devDesc.bcdUSB = 0x0200;
    s_devDesc.bcdDevice = 0x0100;
    s_devDesc.bDeviceClass = 0;
    s_devDesc.bDeviceSubClass = 0;
    s_devDesc.bDeviceProtocol = 0;
    s_devDesc.iManufacturer = 1;
    s_devDesc.iProduct = 2;
    s_devDesc.iSerialNumber = (mode == DESC_DS4 || !effectiveSerial()) ? 0 : 3;

    if (mode == DESC_DS4) {
        s_devDesc.idVendor = 0x1532;
        s_devDesc.idProduct = 0x0401;
        snprintf(s_mfg, sizeof(s_mfg), "%s", "Unknown");
        snprintf(s_product, sizeof(s_product), "%s", "Arduino Leonardo");
        s_serial[0] = 0;
        return;
    }

    s_devDesc.idVendor = s_vid;
    s_devDesc.idProduct = s_pid;
}

uint8_t const *currentConfigDescriptor() {
    if (s_mode == DESC_DS4) return kDs4Ps4ConfigDescriptor;

    // Framework identity with no USBHID device registered: Mass Storage (or
    // another framework-only USB class). Returning the simple HID template here
    // would replace the MSC config descriptor and make USB.begin() expose a HID
    // device with a zero-length report descriptor instead of the SD card.
    if (s_mode == DESC_FRAMEWORK && usbHidReportDescriptorLength() == 0) {
        return s_mscConfig;
    }

    uint16_t len = (s_mode == DESC_FRAMEWORK) ? usbHidReportDescriptorLength() : s_reportLen;
    s_simpleConfig[25] = (uint8_t)(len & 0xFF);
    s_simpleConfig[26] = (uint8_t)(len >> 8);
    s_simpleConfig[15] = (s_interfaceProtocol != 0) ? HID_SUBCLASS_BOOT : 0;
    s_simpleConfig[16] = s_interfaceProtocol;
    return s_simpleConfig;
}

} // namespace

void usbHidUseDs4Identity(void) {
    s_mode = DESC_DS4;
    s_hasSerial = false;
    fillIdentity(DESC_DS4);
}

void usbHidUseSimpleIdentity(
    uint16_t vid, uint16_t pid, const char *manufacturer, const char *product, const char *serial,
    uint16_t reportDescriptorLen, uint8_t interfaceProtocol
) {
    s_mode = DESC_SIMPLE;
    s_vid = vid;
    s_pid = pid;
    snprintf(s_mfg, sizeof(s_mfg), "%s", manufacturer ? manufacturer : "");
    snprintf(s_product, sizeof(s_product), "%s", product ? product : "");
    s_hasSerial = (serial && serial[0]);
    snprintf(s_serial, sizeof(s_serial), "%s", s_hasSerial ? serial : "");
    s_reportLen = reportDescriptorLen;
    s_interfaceProtocol = interfaceProtocol;
    fillIdentity(DESC_SIMPLE);
}

void usbHidUseFrameworkIdentity(uint8_t interfaceProtocol) {
    s_mode = DESC_FRAMEWORK;
    s_interfaceProtocol = interfaceProtocol;
    fillIdentity(DESC_FRAMEWORK);
}

uint16_t usbHidCurrentReportDescriptorLen(void) {
    if (s_mode == DESC_DS4) return (uint16_t)sizeof(kDs4Ps4ReportDescriptor);
    if (s_mode == DESC_SIMPLE) return s_reportLen;
    return usbHidReportDescriptorLength();
}

extern "C" uint8_t const *tud_descriptor_device_cb(void) {
    if (s_mode == DESC_FRAMEWORK) fillIdentity(DESC_FRAMEWORK);
    return (uint8_t const *)&s_devDesc;
}

extern "C" uint8_t const *tud_descriptor_configuration_cb(uint8_t index) {
    (void)index;
    return currentConfigDescriptor();
}

extern "C" uint16_t const *tud_descriptor_string_cb(uint8_t index, uint16_t langid) {
    (void)langid;
    static uint16_t desc[64];
    uint8_t count = 0;

    if (index == 0) {
        desc[1] = 0x0409;
        count = 1;
    } else {
        const char *str = nullptr;
        bool framework = (s_mode == DESC_FRAMEWORK);
        switch (index) {
            case 1: str = framework ? frameworkManufacturer() : s_mfg; break;
            case 2: str = framework ? frameworkProduct() : s_product; break;
            case 3: str = framework ? frameworkSerial() : effectiveSerial(); break;
            // The framework's descriptors point at these two strings, so they
            // keep answering even though we took over the string callback.
            case 4:
                str = (s_mode == DESC_FRAMEWORK && usbHidReportDescriptorLength() == 0)
                          ? "TinyUSB MSC"
                          : "TinyUSB HID";
                break;
            case 5: str = "TinyUSB Device"; break;
            default: return nullptr;
        }
        if (!str) return nullptr;
        count = (uint8_t)strlen(str);
        if (count > 62) count = 62;
        for (uint8_t i = 0; i < count; i++) desc[1 + i] = (uint8_t)str[i];
    }

    desc[0] = (uint16_t)((TUSB_DESC_STRING << 8) | (2 * count + 2));
    return desc;
}

#endif // CONFIG_TINYUSB_HID_ENABLED
