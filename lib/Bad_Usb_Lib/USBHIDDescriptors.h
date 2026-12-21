#pragma once

#include <stdint.h>
#include <Arduino.h>

#if CONFIG_TINYUSB_HID_ENABLED

// USB descriptor provider shared by BadUSB and Wifi HID.
//
// TinyUSB only has one set of device/configuration/string callbacks, so they
// live here instead of inside one module. Call one of the setters before
// USB.begin() (or before tud_disconnect/connect when switching a live mode):
//
//   usbHidUseDs4Identity()        - the PS4-accepted DS4 identity + profile
//   usbHidUseSimpleIdentity(...)  - a custom VID/PID with the frame's simple
//                                   single-interface HID configuration
//   usbHidUseFrameworkIdentity()  - keep the USB object's configured identity
//                                   and use the report descriptor length the
//                                   USBHID layer has registered

void usbHidUseDs4Identity(void);

void usbHidUseSimpleIdentity(
    uint16_t vid, uint16_t pid, const char *manufacturer, const char *product, const char *serial,
    uint16_t reportDescriptorLen, uint8_t interfaceProtocol = 0
);

void usbHidUseFrameworkIdentity(uint8_t interfaceProtocol = 0);

uint16_t usbHidCurrentReportDescriptorLen(void);

#endif // CONFIG_TINYUSB_HID_ENABLED
