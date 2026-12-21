#pragma once

#include "Bad_Usb_Lib.h"
#include "USBHID.h"
#include "ds4_buttons.h"

#if CONFIG_TINYUSB_HID_ENABLED

#include <stdint.h>

#define DS4_REPORT_ID  0x01
#define DS4_REPORT_LEN 63

struct Ds4ButtonName {
    const char *name;
    uint8_t bit;
};

struct Ds4HatName {
    const char *name;
    uint8_t hat;
};

extern const Ds4ButtonName kDs4Buttons[];
extern const uint8_t kDs4ButtonCount;
extern const Ds4HatName kDs4Hats[];
extern const uint8_t kDs4HatCount;

// Lookup returns -1 for an unknown name.
int8_t ds4ButtonBit(const char *name);
int8_t ds4HatCode(const char *name);

// The D-pad byte the console expects (0 = up ... 8 = released).
uint8_t ds4HatValue(uint8_t hat);

// Stateful 63-byte report builder shared by BadUSB and Wifi HID.
class Ds4Report {
public:
    Ds4Report();
    void build(uint8_t hat, uint32_t buttons);
    const uint8_t *data() const { return report; }
    uint16_t size() const { return DS4_REPORT_LEN; }

private:
    uint8_t report[DS4_REPORT_LEN];
    uint8_t counter = 0;
    uint16_t timestamp = 0;
};

// Feature reports used by the PS4 profile. Returns 0xFFFF for an unknown id so
// TinyUSB stalls the request the same way the reference pad does.
uint16_t ds4GetFeatureReport(uint8_t report_id, uint8_t *buffer, uint16_t len);

// A standalone DS4 USB HID device built on the project's USBHID core. BadUSB
// uses it directly; Wifi HID reuses Ds4Report/ds4GetFeatureReport inside its
// mode-switching device.
class USBHIDDS4 : public USBHIDDevice, public HIDInterface {
public:
    USBHIDDS4();
    void begin(const uint8_t *layout = nullptr) override;
    void end(void) override {}
    bool isConnected() override;
    void releaseAll(void) override;

    bool send(uint8_t hat, uint32_t buttons);
    uint8_t currentHat() const { return hat; }
    uint32_t currentButtons() const { return buttons; }

    uint16_t _onGetDescriptor(uint8_t *dst) override;
    uint16_t _onGetFeature(uint8_t report_id, uint8_t *buffer, uint16_t len) override;
    void _onSetFeature(uint8_t report_id, const uint8_t *buffer, uint16_t len) override;
    void _onOutput(uint8_t report_id, const uint8_t *buffer, uint16_t len) override;

private:
    USBHID hid;
    Ds4Report ds4;
    uint8_t hat = PAD_HAT_CENTER;
    uint32_t buttons = 0;
};

#endif // CONFIG_TINYUSB_HID_ENABLED
