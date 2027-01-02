#include "core/dual_boot.h"

#include "core/dev/build_info.h"
#include "core/display.h"
#include <esp_heap_caps.h>
#include <esp_ota_ops.h>
#include <esp_partition.h>
#include <esp_system.h>
#include <globals.h>
#include <string.h>
#include "core/mykeyboard.h"
#include "core/sd_functions.h"
#include <Preferences.h>
#include <esp_app_format.h>

namespace {

static const char kMetaMagic[] = "VNDIMG1\n";

static const esp_partition_t *slotPartition(int index) {
    if (index < 0 || index > 1) return nullptr;
    const esp_partition_subtype_t subtype =
        (index == 0) ? ESP_PARTITION_SUBTYPE_APP_OTA_0 : ESP_PARTITION_SUBTYPE_APP_OTA_1;
    return esp_partition_find_first(ESP_PARTITION_TYPE_APP, subtype, nullptr);
}

static int slotIndexFromPartition(const esp_partition_t *part) {
    if (!part) return -1;
    if (part->subtype == ESP_PARTITION_SUBTYPE_APP_OTA_0) return 0;
    if (part->subtype == ESP_PARTITION_SUBTYPE_APP_OTA_1) return 1;
    for (int i = 0; i < 2; i++) {
        const esp_partition_t *p = slotPartition(i);
        if (p && p->address == part->address) return i;
    }
    return -1;
}

static bool slotHasImage(const esp_partition_t *part) {
    if (!part) return false;
    esp_app_desc_t desc = {};
    return esp_ota_get_partition_description(part, &desc) == ESP_OK;
}

static String metaValue(const char *meta, const char *key) {
    if (!meta || !key) return String();
    const char *p = strstr(meta, key);
    if (!p) return String();
    p += strlen(key);
    const char *e = p;
    while (*e != '\0' && *e != '\n' && *e != '\r') e++;
    String out;
    out.reserve((size_t)(e - p));
    for (const char *q = p; q < e; q++) out += *q;
    return out;
}

static void parseMeta(const char *meta, String &version, String &build) {
    if (!meta) return;
    version = metaValue(meta, "version=");
    build = metaValue(meta, "build=");
}

// User-assigned slot names, kept in NVS so they persist across reboots and work
// for any firmware a user installs (not just Vandeta builds).
static String slotName(int index) {
    Preferences p;
    if (!p.begin("dualboot", true)) return String();
    String n = p.getString(index == 0 ? "name0" : "name1", "");
    p.end();
    return n;
}

static void setSlotName(int index, const String &name) {
    Preferences p;
    if (!p.begin("dualboot", false)) return;
    p.putString(index == 0 ? "name0" : "name1", name);
    p.end();
}

// Cap the VNDIMG1 scan so an unnamed, non-Vandeta slot (no tag to find) does not
// stall the menu reading megabytes of flash. Named slots skip the scan entirely.
static const size_t kScanCap = 0x200000; // 2 MB

// Per-slot cache so the scan runs once per boot, not on every redraw.
static bool s_scanned[2] = {false, false};
static String s_version[2];
static String s_build[2];

// Find the VNDIMG1 block embedded in the image's read-only data by
// build_info.cpp, so a slot that is not running can still report its build.
static bool scanSlotMeta(const esp_partition_t *part, String &version, String &build) {
    if (!part) return false;
    const size_t magicLen = sizeof(kMetaMagic) - 1;
    const size_t chunk = 4096;
    // Keep the read destination aligned and in internal RAM: esp_partition_read
    // (SPI flash read path) does not accept an unaligned or PSRAM destination.
    // 8 bytes of padding in front hold the tail of the previous chunk so a
    // marker split across a 4 KB boundary is still found.
    const size_t pad = 8;
    uint8_t *buf = (uint8_t *)heap_caps_malloc(pad + chunk, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!buf) buf = (uint8_t *)heap_caps_malloc(pad + chunk, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!buf) return false;
    uint8_t *scan = buf + pad;
    uint8_t tail[8] = {0};

    const size_t scanEnd = part->size < kScanCap ? part->size : kScanCap;
    size_t carry = 0;
    bool found = false;
    for (size_t pos = 0; pos < scanEnd && !found; pos += chunk) {
        size_t n = scanEnd - pos;
        if (n > chunk) n = chunk;
        if (esp_partition_read(part, pos, scan, n) != ESP_OK) break;
        if (carry) memcpy(scan - carry, tail, carry);
        const size_t total = carry + n;
        uint8_t *win = scan - carry;
        for (size_t i = 0; i + magicLen <= total; i++) {
            if (memcmp(win + i, kMetaMagic, magicLen) != 0) continue;
            const size_t at = pos - carry + i;
            // This scanner's own kMetaMagic literal also matches "VNDIMG1\n"
            // but has nothing after it. Only accept a candidate that parses
            // real version/build values; keep scanning for the real block.
            char meta[256];
            size_t mlen = sizeof(meta) - 1;
            if (at + mlen > part->size) mlen = part->size - at;
            if (mlen < magicLen) continue;
            if (esp_partition_read(part, at, meta, mlen) != ESP_OK) continue;
            meta[mlen] = '\0';
            String v, b;
            parseMeta(meta, v, b);
            if (v.length() == 0 && b.length() == 0) continue;
            version = v;
            build = b;
            found = true;
            break;
        }
        if (!found && n >= magicLen - 1) {
            carry = magicLen - 1;
            memcpy(tail, scan + n - carry, carry);
        }
    }
    heap_caps_free(buf);
    return found;
}

static String slotMenuLabel(const DualBootSlotInfo &s) {
    // Slots are shown 1-indexed (Slot 1 / Slot 2) - humans don't count from 0.
    String label = "Slot " + String(s.index + 1) + ": ";
    if (!s.exists) {
        label += "missing";
        return label;
    }
    if (!s.valid) {
        label += "<empty>";
    } else {
        String nm = slotName(s.index);
        if (nm.length() > 0) label += nm;
        else if (s.version.length() > 0) label += s.version;
        else if (s.build.length() > 0) label += s.build;
        else label += "App " + String(s.index + 1); // unknown firmware, no tag/name
    }
    // Show the slot's capacity so you know what will fit before installing.
    label += " (" + String(s.size / 1048576.0, 1) + "MB)";
    // Mark the slot a software-restart would boot (cold boot always = home).
    if (s.next) label += " *";
    return label;
}

} // namespace

int dualBootRunningSlot() { return slotIndexFromPartition(esp_ota_get_running_partition()); }

int dualBootNextSlot() { return slotIndexFromPartition(esp_ota_get_boot_partition()); }

bool dualBootSlotInfo(int index, DualBootSlotInfo &out) {
    out = DualBootSlotInfo();
    out.index = index;
    if (index < 0 || index > 1) return false;
    out.label = (index == 0) ? "app0" : "app1";
    const esp_partition_t *part = slotPartition(index);
    if (!part) return true;
    out.exists = true;
    out.address = part->address;
    out.size = part->size;

    const esp_partition_t *runningPart = esp_ota_get_running_partition();
    const esp_partition_t *bootPart = esp_ota_get_boot_partition();
    out.running = runningPart && runningPart->address == part->address;
    out.next = bootPart && bootPart->address == part->address;

    esp_app_desc_t desc = {};
    const bool valid = esp_ota_get_partition_description(part, &desc) == ESP_OK;
    out.valid = valid;
    if (!valid) return true;

    if (out.running) {
        parseMeta(vndImageMeta(), out.version, out.build);
    } else if (slotName(index).length() == 0) {
        // Only hunt for the VNDIMG1 version when the slot has no user name to
        // show. A named slot displays its name, so the flash scan is skipped.
        if (!s_scanned[index]) {
            s_scanned[index] = true;
            s_version[index] = "";
            s_build[index] = "";
            scanSlotMeta(part, s_version[index], s_build[index]);
        }
        out.version = s_version[index];
        out.build = s_build[index];
    }
    // Fallback for images built before the VNDIMG1 tag existed: the generic
    // Arduino app descriptor is not useful, but a custom project name is.
    if (out.version.length() == 0 && out.build.length() == 0 && desc.project_name[0] != '\0' &&
        strcmp(desc.project_name, "arduino-lib-builder") != 0) {
        out.version = String(desc.version);
    }
    return true;
}

bool dualBootSetNextSlot(int index, String &err) {
    const esp_partition_t *part = slotPartition(index);
    if (!part) {
        err = "slot " + String(index) + " not found";
        return false;
    }
    if (!slotHasImage(part)) {
        err = "slot " + String(index) + " has no firmware";
        return false;
    }
    const esp_err_t e = esp_ota_set_boot_partition(part);
    if (e != ESP_OK) {
        err = String("set boot partition failed: ") + esp_err_to_name(e);
        return false;
    }
    err = "";
    return true;
}

String dualBootStatusText() {
    String out;
    const int run = dualBootRunningSlot();
    const int next = dualBootNextSlot();
    out += "dual: running=slot " + String(run) + " next=slot " + String(next) + "\n";
    for (int i = 0; i < 2; i++) {
        DualBootSlotInfo s;
        dualBootSlotInfo(i, s);
        out += "slot " + String(i) + " " + s.label + ": ";
        if (!s.exists) {
            out += "missing\n";
            continue;
        }
        if (!s.valid) {
            out += "empty";
        } else {
            out += "valid";
            if (s.running) out += " [running]";
            if (s.next) out += " [next]";
            if (s.version.length() > 0) out += " version=\"" + s.version + "\"";
            if (s.build.length() > 0) out += " build=\"" + s.build + "\"";
        }
        char addr[32];
        snprintf(addr, sizeof(addr), " addr=0x%lx size=0x%lx", (unsigned long)s.address, (unsigned long)s.size);
        out += addr;
        out += "\n";
    }
    return out;
}

namespace {

// Yes/No confirmation. Defaults to "No" so a mis-tap never destroys a slot.
static bool confirmYesNo(const String &question) {
    std::vector<Option> opts = {
        {"No", []() {}},
        {"Yes", []() {}},
    };
    const int pick = loopOptions(opts, MENU_TYPE_SUBMENU, question.c_str());
    return pick == 1;
}

// Rename a slot via the on-screen keyboard; empty input clears the name.
static void renameSlot(int index) {
    String current = slotName(index);
    String name = keyboard(current, 24, "Name Slot " + String(index + 1));
    name.trim();
    setSlotName(index, name);
    if (name.length() > 0) displaySuccess("Named: " + name, true);
    else displayInfo("Name cleared", true);
}

// Boot the firmware in a slot: point otadata at it and software-restart, which
// the launcher gate honours. A cold boot always returns to the home firmware.
static void bootSlot(int index) {
    String err;
    if (!dualBootSetNextSlot(index, err)) {
        displayError(err, true);
        return;
    }
    displaySuccess("Booting Slot " + String(index + 1) + " ...", false);
    delay(1200);
    ESP.restart();
}

static const uint16_t kChipEsp32S3 = 0x0009;

// Exact byte length of the ESP32 image starting at `off`, or 0 if there is no
// valid image there. Walking the segment table means we copy only the image and
// never the trailing data of a merged (full-flash) .bin.
static size_t espImageLen(File &f, size_t off, size_t total, uint16_t &chip) {
    uint8_t h[24];
    if (off + sizeof(h) > total || !f.seek(off) || f.read(h, sizeof(h)) != (int)sizeof(h)) return 0;
    if (h[0] != 0xE9) return 0;
    const uint8_t segs = h[1];
    if (segs == 0 || segs > 16) return 0;
    chip = (uint16_t)h[12] | ((uint16_t)h[13] << 8);
    const bool hashed = h[23] == 1;

    size_t pos = sizeof(h);
    for (uint8_t i = 0; i < segs; ++i) {
        uint8_t s[8];
        if (!f.seek(off + pos) || f.read(s, sizeof(s)) != (int)sizeof(s)) return 0;
        const uint32_t len = (uint32_t)s[4] | ((uint32_t)s[5] << 8) | ((uint32_t)s[6] << 16) |
                             ((uint32_t)s[7] << 24);
        if (len > 16u * 1024 * 1024) return 0;
        pos += 8 + len;
        if (off + pos > total) return 0;
    }
    pos = ((pos + 16) & ~(size_t)15); // 1-byte checksum padded to a 16-byte boundary
    if (hashed) pos += 32;            // appended SHA-256
    return (off + pos <= total) ? pos : 0;
}

// Install a firmware .bin from the SD card into a slot. Accepts either a full
// flash image (app at 0x10000) or a bare app image, writing only the app.
static bool installToSlot(int index, String &errOut) {
    if (!sdcardMounted) {
        errOut = "No SD card";
        return false;
    }
    const esp_partition_t *slot = slotPartition(index);
    if (!slot) {
        errOut = "Slot not found";
        return false;
    }
    String path = loopSD(SD, true, "bin", "/");
    if (path.isEmpty()) {
        errOut = ""; // user cancelled - no error popup
        return false;
    }
    File f = SD.open(path);
    if (!f) {
        errOut = "Cannot open file";
        return false;
    }
    const size_t total = f.size();
    // Try 0x10000 first: a full flash image also has a valid (bootloader) image
    // at offset 0, but we want the app.
    const size_t candidates[] = {0x10000, 0, 0x20000};
    size_t appOff = 0, appSize = 0;
    uint16_t chip = 0;
    for (size_t c : candidates) {
        uint16_t ch = 0;
        const size_t len = espImageLen(f, c, total, ch);
        if (!len) continue;
        if (!appSize || (chip != kChipEsp32S3 && ch == kChipEsp32S3)) {
            appOff = c;
            appSize = len;
            chip = ch;
        }
        if (chip == kChipEsp32S3) break;
    }
    if (!appSize) {
        f.close();
        errOut = "Not an ESP32 firmware";
        return false;
    }
    if (chip != kChipEsp32S3) {
        f.close();
        errOut = "Wrong chip (not ESP32-S3)";
        return false;
    }
    if (appSize > slot->size) {
        f.close();
        errOut = "Too big: " + String((unsigned)(appSize / 1024)) + "KB > slot " +
                 String((unsigned)(slot->size / 1024)) + "KB";
        return false;
    }
    if (!f.seek(appOff)) {
        f.close();
        errOut = "Cannot read file";
        return false;
    }

    // From here the slot's old contents are gone: every exit leaves it either
    // holding the new image or holding nothing that looks bootable.
    esp_ota_handle_t h;
    if (esp_ota_begin(slot, appSize, &h) != ESP_OK) {
        f.close();
        errOut = "Cannot erase slot";
        return false;
    }
    static uint8_t buf[4096];
    size_t done = 0;
    bool ok = true;
    while (done < appSize) {
        const size_t want = (sizeof(buf) < appSize - done) ? sizeof(buf) : (appSize - done);
        const int n = f.read(buf, want);
        if (n <= 0) {
            ok = false;
            break;
        }
        if (esp_ota_write(h, buf, (size_t)n) != ESP_OK) {
            ok = false;
            break;
        }
        done += (size_t)n;
        progressHandler((int)done, appSize, "Installing...");
        yield();
    }
    f.close();
    if (!ok) {
        esp_ota_abort(h);
        setSlotName(index, "");
        errOut = "Read/write error";
        return false;
    }
    if (esp_ota_end(h) != ESP_OK) {
        setSlotName(index, "");
        errOut = "Image rejected (corrupt?)";
        return false;
    }
    // Default the slot name to the file's base name so it is identifiable.
    String base = path.substring(path.lastIndexOf('/') + 1);
    if (base.endsWith(".bin")) base = base.substring(0, base.length() - 4);
    if (base.length() > 24) base = base.substring(0, 24);
    setSlotName(index, base);
    s_scanned[index] = false; // re-read version next time the menu is drawn
    return true;
}

// Erase a slot: wipe the image header so it no longer reads as firmware, and
// drop its stored name. Fast (one flash block), unlike a full-partition erase.
static void eraseSlot(int index) {
    const esp_partition_t *slot = slotPartition(index);
    if (!slot) {
        displayError("Slot not found", true);
        return;
    }
    uint32_t block = slot->erase_size ? slot->erase_size : 4096;
    if (block > slot->size) block = slot->size;
    esp_partition_erase_range(slot, 0, block);
    setSlotName(index, "");
    s_scanned[index] = false;
    displaySuccess("Slot " + String(index + 1) + " erased", true);
}

// Actions for one slot: Boot, Install/Replace (SD), Rename, Erase.
static void slotActionMenu(int index) {
    while (true) {
        DualBootSlotInfo s;
        dualBootSlotInfo(index, s);
        const bool hasFw = s.exists && s.valid;
        String title = "Slot " + String(index + 1);
        String nm = slotName(index);
        if (nm.length() > 0) title += ": " + nm;

        // Build options with a parallel action-code table so indices stay correct
        // whether or not the slot currently holds firmware.
        std::vector<Option> opts;
        std::vector<int> act;
        if (hasFw) {
            opts.push_back({"Boot this firmware", []() {}});
            act.push_back(0);
            opts.push_back({"Replace from SD", []() {}});
            act.push_back(1);
        } else {
            opts.push_back({"Install from SD", []() {}});
            act.push_back(1);
        }
        opts.push_back({"Rename slot", []() {}});
        act.push_back(2);
        if (hasFw) {
            opts.push_back({"Erase slot", []() {}});
            act.push_back(3);
        }
        opts.push_back({"Back", []() {}});
        act.push_back(4);

        const int pick = loopOptions(opts, MENU_TYPE_SUBMENU, title.c_str());
        if (pick < 0 || pick >= (int)act.size()) return;

        switch (act[pick]) {
            case 0: bootSlot(index); return;
            case 1: {
                // Replacing a filled slot wipes it first - confirm that.
                if (hasFw && !confirmYesNo("Replace Slot " + String(index + 1) + "?")) continue;
                String err;
                if (installToSlot(index, err)) {
                    displaySuccess("Installed into Slot " + String(index + 1), true);
                } else if (err.length() > 0) {
                    displayError(err, true);
                }
                continue;
            }
            case 2: renameSlot(index); continue;
            case 3:
                if (confirmYesNo("Erase Slot " + String(index + 1) + "?")) eraseSlot(index);
                continue;
            default: return; // Back
        }
    }
}

} // namespace

void dualBootMenu() {
    int last = 0;
    while (true) {
        DualBootSlotInfo slots[2];
        dualBootSlotInfo(0, slots[0]);
        dualBootSlotInfo(1, slots[1]);
        std::vector<Option> opts = {
            {"Vandeta (home)",         []() {}},
            {slotMenuLabel(slots[0]),  []() {}},
            {slotMenuLabel(slots[1]),  []() {}},
            {"Back",                   []() {}},
        };
        const int pick = loopOptions(opts, MENU_TYPE_SUBMENU, "Dual Boot", last);
        if (pick < 0) return;
        last = pick;
        if (pick == 0) {
            displayInfo(
                "Vandeta is the home firmware.\nPower-cycle to return here.\n* = slot a soft-reboot boots.",
                true
            );
            continue;
        }
        if (pick == 1 || pick == 2) {
            slotActionMenu(pick - 1);
            continue;
        }
        return; // Back
    }
}
