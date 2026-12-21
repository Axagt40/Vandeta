#include "USBHIDDS4.h"

#if CONFIG_TINYUSB_HID_ENABLED

#include "ds4_ps4_profile.h"
#include <tusb.h>

#include <string.h>
#include <strings.h>

const Ds4ButtonName kDs4Buttons[] = {
    {"cross",    PAD_BUTTON_SOUTH },
    {"circle",   PAD_BUTTON_EAST  },
    {"triangle", PAD_BUTTON_NORTH },
    {"square",   PAD_BUTTON_WEST  },
    {"l1",       PAD_BUTTON_L1    },
    {"r1",       PAD_BUTTON_R1    },
    {"l2",       PAD_BUTTON_L2    },
    {"r2",       PAD_BUTTON_R2    },
    {"share",    PAD_BUTTON_SHARE },
    {"options",  PAD_BUTTON_OPTION},
    {"ps",       PAD_BUTTON_PS    },
    {"l3",       PAD_BUTTON_L3    },
    {"r3",       PAD_BUTTON_R3    },
    {"tpad",     PAD_BUTTON_TPAD  },
};
const uint8_t kDs4ButtonCount = (uint8_t)(sizeof(kDs4Buttons) / sizeof(kDs4Buttons[0]));

const Ds4HatName kDs4Hats[] = {
    {"up",     PAD_HAT_UP   },
    {"down",   PAD_HAT_DOWN },
    {"left",   PAD_HAT_LEFT },
    {"right",  PAD_HAT_RIGHT},
    {"center", PAD_HAT_CENTER},
};
const uint8_t kDs4HatCount = (uint8_t)(sizeof(kDs4Hats) / sizeof(kDs4Hats[0]));

int8_t ds4ButtonBit(const char *name) {
    if (!name) return -1;
    for (uint8_t i = 0; i < kDs4ButtonCount; i++) {
        if (strcasecmp(name, kDs4Buttons[i].name) == 0) return (int8_t)kDs4Buttons[i].bit;
    }
    return -1;
}

int8_t ds4HatCode(const char *name) {
    if (!name) return -1;
    for (uint8_t i = 0; i < kDs4HatCount; i++) {
        if (strcasecmp(name, kDs4Hats[i].name) == 0) return (int8_t)kDs4Hats[i].hat;
    }
    return -1;
}

uint8_t ds4HatValue(uint8_t hat) {
    return hat == PAD_HAT_CENTER ? 0x08 : (uint8_t)(hat - 1);
}

Ds4Report::Ds4Report() {
    memset(report, 0, sizeof(report));
    report[0] = 0x80; // left stick X, centred
    report[1] = 0x80;
    report[2] = 0x80;
    report[3] = 0x80;
    report[4] = 0x08; // D-pad released
    report[11] = 0x11; // battery: wired, charged
    report[23] = 0x20; // accelerometer Z rest value
    // Touchpad contact bytes (report bytes 35 and 39): bit 7 set means no
    // finger. Left at 0 the PS4 reads a finger held down at (0,0), switches
    // its on-screen keyboard to free touchpad-pointer mode and ignores the
    // d-pad.
    report[34] = 0x80;
    report[38] = 0x80;
}

void Ds4Report::build(uint8_t hat, uint32_t buttons) {
    uint8_t b5 = ds4HatValue(hat);
    if (buttons & (1u << PAD_BUTTON_WEST)) b5 |= 0x10;
    if (buttons & (1u << PAD_BUTTON_SOUTH)) b5 |= 0x20;
    if (buttons & (1u << PAD_BUTTON_EAST)) b5 |= 0x40;
    if (buttons & (1u << PAD_BUTTON_NORTH)) b5 |= 0x80;
    report[4] = b5;

    uint8_t b6 = 0;
    if (buttons & (1u << PAD_BUTTON_L1)) b6 |= 0x01;
    if (buttons & (1u << PAD_BUTTON_R1)) b6 |= 0x02;
    if (buttons & (1u << PAD_BUTTON_L2)) b6 |= 0x04;
    if (buttons & (1u << PAD_BUTTON_R2)) b6 |= 0x08;
    if (buttons & (1u << PAD_BUTTON_SHARE)) b6 |= 0x10;
    if (buttons & (1u << PAD_BUTTON_OPTION)) b6 |= 0x20;
    if (buttons & (1u << PAD_BUTTON_L3)) b6 |= 0x40;
    if (buttons & (1u << PAD_BUTTON_R3)) b6 |= 0x80;
    report[5] = b6;

    uint8_t b7 = (counter++ & 0x3F) << 2;
    if (buttons & (1u << PAD_BUTTON_PS)) b7 |= 0x01;
    if (buttons & (1u << PAD_BUTTON_TPAD)) b7 |= 0x02;
    report[6] = b7;

    report[7] = (buttons & (1u << PAD_BUTTON_L2)) ? 0xFF : 0x00;
    report[8] = (buttons & (1u << PAD_BUTTON_R2)) ? 0xFF : 0x00;
    timestamp++;
    report[9] = (uint8_t)(timestamp & 0xFF);
    report[10] = (uint8_t)(timestamp >> 8);
    report[11] = 0x11;
    report[22] = 0x00;
    report[23] = 0x20;
}

uint16_t ds4GetFeatureReport(uint8_t report_id, uint8_t *buffer, uint16_t len) {
    const uint8_t *src = nullptr;
    uint16_t srcLen = 0;
    switch (report_id) {
        case 0x02: src = kDs4Feat0x02; srcLen = sizeof(kDs4Feat0x02); break;
        case 0x03: src = kDs4Feat0x03; srcLen = sizeof(kDs4Feat0x03); break;
        case 0x12: src = kDs4Feat0x12; srcLen = sizeof(kDs4Feat0x12); break;
        case 0xA3: src = kDs4Feat0xA3; srcLen = sizeof(kDs4Feat0xA3); break;
        case 0xF3: src = kDs4FeatF3; srcLen = sizeof(kDs4FeatF3); break;
        default: break;
    }
    if (!src) return 0xFFFF;
    if (srcLen > len) srcLen = len;
    memcpy(buffer, src, srcLen);
    return srcLen;
}

USBHIDDS4::USBHIDDS4() : hid(HID_ITF_PROTOCOL_NONE) {
    static bool initialized = false;
    if (!initialized) {
        initialized = true;
        hid.addDevice(this, sizeof(kDs4Ps4ReportDescriptor));
    }
}

void USBHIDDS4::begin(const uint8_t *layout) {
    (void)layout;
    hid.begin();
    releaseAll();
}

bool USBHIDDS4::isConnected() { return tud_mounted(); }

void USBHIDDS4::releaseAll(void) {
    hat = PAD_HAT_CENTER;
    buttons = 0;
    if (hid.ready()) { send(hat, buttons); }
}

bool USBHIDDS4::send(uint8_t newHat, uint32_t newButtons) {
    hat = newHat;
    buttons = newButtons;
    ds4.build(hat, buttons);
    return hid.SendReport(DS4_REPORT_ID, ds4.data(), ds4.size(), 30);
}

uint16_t USBHIDDS4::_onGetDescriptor(uint8_t *dst) {
    memcpy(dst, kDs4Ps4ReportDescriptor, sizeof(kDs4Ps4ReportDescriptor));
    return (uint16_t)sizeof(kDs4Ps4ReportDescriptor);
}

uint16_t USBHIDDS4::_onGetFeature(uint8_t report_id, uint8_t *buffer, uint16_t len) {
    return ds4GetFeatureReport(report_id, buffer, len);
}

void USBHIDDS4::_onSetFeature(uint8_t report_id, const uint8_t *buffer, uint16_t len) {
    (void)report_id;
    (void)buffer;
    (void)len;
}

void USBHIDDS4::_onOutput(uint8_t report_id, const uint8_t *buffer, uint16_t len) {
    (void)report_id;
    (void)buffer;
    (void)len;
}

#endif // CONFIG_TINYUSB_HID_ENABLED
