#ifndef __CORE_DUAL_BOOT_H__
#define __CORE_DUAL_BOOT_H__

#include <Arduino.h>

// Information about one of the two OTA application slots (app0 / app1).
struct DualBootSlotInfo {
    int index = -1;      // 0 = app0 (ota_0), 1 = app1 (ota_1)
    String label;        // partition label: "app0" / "app1"
    String version;      // "vandeta 1.6" from the image's VNDIMG1 block
    String build;        // build id from the image's VNDIMG1 block
    uint32_t address = 0;
    uint32_t size = 0;
    bool exists = false; // partition is present in the table
    bool valid = false;  // contains an image with a readable app descriptor
    bool running = false;
    bool next = false;   // selected to boot next (otadata)
};

// Slot currently executing, or -1 when the running partition is not app0/app1.
int dualBootRunningSlot();

// Slot selected in otadata to boot next, or -1 when it is not app0/app1.
int dualBootNextSlot();

// Fills @p out for slot 0 or 1. Returns false only for an invalid slot index.
bool dualBootSlotInfo(int index, DualBootSlotInfo &out);

// Marks slot 0/1 as the next boot slot via esp_ota_set_boot_partition().
// Refuses a slot that has no readable application image.
bool dualBootSetNextSlot(int index, String &err);

// Multi-line report for the console `dual` verb.
String dualBootStatusText();

// UI page: pick app0 or app1, show which is running/next, switch and reboot.
void dualBootMenu();

#endif
