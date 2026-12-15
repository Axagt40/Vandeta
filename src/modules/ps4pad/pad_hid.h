#pragma once

// A gamepad HID device built on the project's own USB HID fork.
//
// <USBHIDGamepad.h> from the Arduino core would drag the framework's USBHID.cpp
// into the link next to Bad_Usb_Lib's copy of the same file, and every TinyUSB
// HID callback would be defined twice. Same class, same descriptor, but built on
// the fork so only one implementation is linked.
#include "../../../lib/Bad_Usb_Lib/USBHID.h"

#if defined(CONFIG_TINYUSB_HID_ENABLED)

#include "class/hid/hid_device.h"

// Standard gamepad button names, from the Linux input event codes.
#define PAD_BUTTON_A      0
#define PAD_BUTTON_B      1
#define PAD_BUTTON_C      2
#define PAD_BUTTON_X      3
#define PAD_BUTTON_Y      4
#define PAD_BUTTON_Z      5
#define PAD_BUTTON_TL     6
#define PAD_BUTTON_TR     7
#define PAD_BUTTON_TL2    8
#define PAD_BUTTON_TR2    9
#define PAD_BUTTON_SELECT 10
#define PAD_BUTTON_START  11
#define PAD_BUTTON_MODE   12
#define PAD_BUTTON_THUMBL 13
#define PAD_BUTTON_THUMBR 14

#define PAD_BUTTON_SOUTH PAD_BUTTON_A
#define PAD_BUTTON_EAST  PAD_BUTTON_B
#define PAD_BUTTON_NORTH PAD_BUTTON_X
#define PAD_BUTTON_WEST  PAD_BUTTON_Y

#define PAD_HAT_CENTER     0
#define PAD_HAT_UP         1
#define PAD_HAT_UP_RIGHT   2
#define PAD_HAT_RIGHT      3
#define PAD_HAT_DOWN_RIGHT 4
#define PAD_HAT_DOWN       5
#define PAD_HAT_DOWN_LEFT  6
#define PAD_HAT_LEFT       7
#define PAD_HAT_UP_LEFT    8

static const uint8_t kPadReportDescriptor[] = {
    TUD_HID_REPORT_DESC_GAMEPAD(HID_REPORT_ID(HID_REPORT_ID_GAMEPAD))
};

class PadGamepad : public USBHIDDevice {
public:
    PadGamepad() {
        static bool initialized = false;
        if (!initialized) {
            initialized = true;
            hid.addDevice(this, sizeof(kPadReportDescriptor));
        }
    }

    void begin() { hid.begin(); }

    // Hat first, then the button bits, because that is all this pad ever sets;
    // the sticks stay centred at 0.
    bool send(uint8_t hat, uint32_t buttons) {
        hid_gamepad_report_t report = {};
        report.hat = hat;
        report.buttons = buttons;
        return hid.SendReport(HID_REPORT_ID_GAMEPAD, &report, sizeof(report));
    }

    uint16_t _onGetDescriptor(uint8_t *dst) override {
        memcpy(dst, kPadReportDescriptor, sizeof(kPadReportDescriptor));
        return sizeof(kPadReportDescriptor);
    }

private:
    USBHID hid;
};

#endif // CONFIG_TINYUSB_HID_ENABLED
