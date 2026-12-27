#include "core/dual_boot.h"

#include "core/dev/build_info.h"
#include "core/display.h"
#include <esp_heap_caps.h>
#include <esp_ota_ops.h>
#include <esp_partition.h>
#include <esp_system.h>
#include <globals.h>
#include <string.h>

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

// Per-slot cache so the 5 MB scan runs once per boot, not on every redraw.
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

    size_t carry = 0;
    bool found = false;
    for (size_t pos = 0; pos < part->size && !found; pos += chunk) {
        size_t n = part->size - pos;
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
    String label = "Slot " + String(s.index) + ": ";
    if (!s.exists) {
        label += "missing";
        return label;
    }
    if (!s.valid) {
        label += "empty";
        return label;
    }
    if (s.version.length() > 0) {
        label += s.version;
    } else if (s.build.length() > 0) {
        label += s.build;
    } else {
        label += "firmware";
    }
    if (s.running) label += " [running]";
    else if (s.next) label += " [next]";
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
    } else {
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

void dualBootMenu() {
    int last = 0;
    while (true) {
        DualBootSlotInfo slots[2];
        dualBootSlotInfo(0, slots[0]);
        dualBootSlotInfo(1, slots[1]);
        std::vector<Option> opts = {
            {slotMenuLabel(slots[0]), []() {}},
            {slotMenuLabel(slots[1]), []() {}},
            {"Back", []() {}},
        };
        const int pick = loopOptions(opts, MENU_TYPE_SUBMENU, "Dual Boot", last);
        if (pick < 0 || pick > 1) return;
        last = pick;
        const DualBootSlotInfo &info = slots[pick];
        if (!info.exists || !info.valid) {
            displayError("Slot " + String(pick) + " has no firmware", true);
            continue;
        }
        String err;
        if (info.running) {
            // Selecting the running slot also cancels a pending switch to the
            // other one (otadata follows the selection).
            if (!info.next) {
                if (!dualBootSetNextSlot(pick, err)) {
                    displayError(err, true);
                    continue;
                }
                displayInfo("Switch cancelled - slot " + String(pick) + " stays active", true);
            } else {
                displayInfo("Slot " + String(pick) + " is already running", true);
            }
            continue;
        }
        if (!dualBootSetNextSlot(pick, err)) {
            displayError(err, true);
            continue;
        }
        displaySuccess("Booting slot " + String(pick) + " ...", false);
        delay(1200);
        ESP.restart();
    }
}
