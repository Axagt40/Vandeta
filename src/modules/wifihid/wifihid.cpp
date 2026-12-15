/*
 * wifihid - DualShock 4, keyboard and mouse over USB, commanded over WiFi.
 *
 * One entry, one server, one HID interface. The report descriptor carries three
 * top-level collections with distinct report IDs:
 *
 *   0x01  DualShock 4 (Sony's 467-byte descriptor, 63-byte report 0x01)
 *   0x02  USB keyboard (8-byte boot report)
 *   0x03  USB relative mouse (5-byte report)
 *
 * Only CFG_TUD_HID=1 is compiled into this framework, so the personalities
 * cannot be separate HID interfaces. They share the one interrupt endpoint the
 * project's own USBHID fork builds, and a `mode` command switches both the
 * active report stream and the device identity (VID/PID/strings) on the fly by
 * detaching and re-attaching the USB device, so the host re-reads descriptors
 * without a reboot.
 *
 * The DS4 report is streamed every ~4 ms while in DS4 mode: a real pad sends
 * continuously and the console expects a steady stream, not one report per
 * command. The device descriptor deliberately has a zero device class (a
 * genuine DS4 and the working third-party PS4 pad both do), unlike the
 * framework's default MISC/IAD identity.
 *
 * Protocol (one command per line, one reply per command)
 * -----------------------------------------------------
 *   WIFIHID 1                 greeting, sent once when a client connects
 *   mode                      report the active personality
 *   mode ds4|keyboard|mouse   switch personality on the fly (re-enumerates USB)
 *   keys                      what the current personality accepts
 *   delay <ms>                wait (max 10000)
 *   ping                      -> pong
 *   exit                      close this connection
 *
 *   DS4:    pad <button> | pad press|release|hold <btn> [ms]
 *           pad hat up|down|left|right|center | pad releaseall
 *   Keyboard: <key> | tap <key> | hold <key> <ms> | text <anything>
 *   Mouse:  move <dx> <dy> [wheel] | click [left|right|middle]
 *           down <btn> | up <btn> | scroll <n> | releaseall
 *           (the same commands are also accepted with a `mouse ` prefix)
 *
 * Safety: HID reports only. No payload, no request to the console, nothing kept
 * between runs, and BACK releases every key/button before the server stops.
 */
#include "wifihid.h"

#include "core/display.h"
#include "core/mykeyboard.h"
#include "core/wifi/wifi_common.h"
#include "globals.h"

#if !defined(LITE_VERSION) && defined(USB_as_HID)

#include <USB.h>
#include <WiFi.h>
#include <tusb.h>

#include "../../../lib/Bad_Usb_Lib/USBHID.h"
#include "../ps4pad/ds4_hid.h"

#define WIFIHID_PORT 8099
#define WIFIHID_HID_SETTLE_MS 1200
#define WIFIHID_TAP_MS 45
#define WIFIHID_PAD_TAP_MS 60
#define WIFIHID_DS4_PERIOD_MS 4
#define WIFIHID_MAX_DELAY 10000

#define WIFIHID_RID_DS4      0x01
#define WIFIHID_RID_KEYBOARD 0x02
#define WIFIHID_RID_MOUSE    0x03

// ---------------------------------------------------------------- descriptors

static const uint8_t kKeyboardReportDescriptor[] = {
    TUD_HID_REPORT_DESC_KEYBOARD(HID_REPORT_ID(WIFIHID_RID_KEYBOARD))
};
static const uint8_t kMouseReportDescriptor[] = {
    TUD_HID_REPORT_DESC_MOUSE(HID_REPORT_ID(WIFIHID_RID_MOUSE))
};
static const size_t kCombinedDescriptorLen =
    sizeof(kDs4ReportDescriptor) + sizeof(kKeyboardReportDescriptor) + sizeof(kMouseReportDescriptor);

// The device descriptor is ours, not the framework's: TinyUSB calls the weak
// tud_descriptor_device_cb() defined below, and overriding it lets the identity
// change on a mode switch without rebuilding the stack. A real DS4 and the
// working third-party PS4 pad both report bDeviceClass 0 (not MISC/IAD).
static tusb_desc_device_t g_usbDesc;
static char g_usbMfg[64];
static char g_usbProduct[64];
static char g_usbSerial[32];

struct Identity {
    uint16_t vid;
    uint16_t pid;
    const char *mfg;
    const char *product;
};

static const Identity kIdentityDs4 = {
    0x054C, 0x05C4, "Sony Computer Entertainment", "Wireless Controller"
};
static const Identity kIdentityKeyboard = {
    0x303A, 0x8001, "Vandeta", "Wifi HID Keyboard"
};
static const Identity kIdentityMouse = {
    0x303A, 0x8002, "Vandeta", "Wifi HID Mouse"
};

enum WifiHidMode : uint8_t { MODE_DS4 = 0, MODE_KEYBOARD = 1, MODE_MOUSE = 2 };

static void ensureUsbDescriptorBase() {
    if (g_usbDesc.bLength == sizeof(tusb_desc_device_t)) return;
    memset(&g_usbDesc, 0, sizeof(g_usbDesc));
    g_usbDesc.bLength = sizeof(tusb_desc_device_t);
    g_usbDesc.bDescriptorType = TUSB_DESC_DEVICE;
    g_usbDesc.bcdUSB = 0x0200;
    g_usbDesc.bDeviceClass = 0;
    g_usbDesc.bDeviceSubClass = 0;
    g_usbDesc.bDeviceProtocol = 0;
    g_usbDesc.bMaxPacketSize0 = 64;
    g_usbDesc.bcdDevice = 0x0100;
    g_usbDesc.iManufacturer = 1;
    g_usbDesc.iProduct = 2;
    g_usbDesc.iSerialNumber = 3;
    g_usbDesc.bNumConfigurations = 1;
    uint64_t mac = ESP.getEfuseMac();
    snprintf(g_usbSerial, sizeof(g_usbSerial), "%04X%08X",
             (uint32_t)(mac >> 32), (uint32_t)mac);
}

static void applyIdentity(WifiHidMode mode) {
    ensureUsbDescriptorBase();
    const Identity *id = &kIdentityDs4;
    if (mode == MODE_KEYBOARD) id = &kIdentityKeyboard;
    else if (mode == MODE_MOUSE) id = &kIdentityMouse;
    g_usbDesc.idVendor = id->vid;
    g_usbDesc.idProduct = id->pid;
    snprintf(g_usbMfg, sizeof(g_usbMfg), "%s", id->mfg);
    snprintf(g_usbProduct, sizeof(g_usbProduct), "%s", id->product);
}

extern "C" uint8_t const *tud_descriptor_device_cb(void) {
    return (uint8_t const *)&g_usbDesc;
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
        switch (index) {
            case 1: str = g_usbMfg; break;
            case 2: str = g_usbProduct; break;
            case 3: str = g_usbSerial; break;
            // The framework's config/interface descriptors point at these two
            // strings, so they have to keep answering even though we took over
            // the string callback.
            case 4: str = "TinyUSB HID"; break;
            case 5: str = "TinyUSB Device"; break;
            default: return nullptr;
        }
        if (!str) return nullptr;
        count = strlen(str);
        if (count > 62) count = 62;
        for (uint8_t i = 0; i < count; i++) desc[1 + i] = (uint8_t)str[i];
    }
    desc[0] = (uint16_t)((TUSB_DESC_STRING << 8) | (2 * count + 2));
    return desc;
}

namespace {

// ---------------------------------------------------------------- USB device

class WifiHidDevice : public USBHIDDevice {
public:
    WifiHidDevice() {
        static bool initialized = false;
        if (!initialized) {
            initialized = true;
            hid.addDevice(this, kCombinedDescriptorLen);
        }
        memset(ds4, 0, sizeof(ds4));
        ds4[0] = 0x80;
        ds4[1] = 0x80;
        ds4[2] = 0x80;
        ds4[3] = 0x80;
        ds4[4] = 0x08; // D-pad released
        ds4[11] = 0x03; // battery: wired, charged
    }

    void begin() { hid.begin(); }

    bool sendDs4(uint8_t hat, uint32_t buttons) {
        uint8_t b5 = ds4Hat(hat);
        if (buttons & (1u << PAD_BUTTON_WEST)) b5 |= 0x10;
        if (buttons & (1u << PAD_BUTTON_SOUTH)) b5 |= 0x20;
        if (buttons & (1u << PAD_BUTTON_EAST)) b5 |= 0x40;
        if (buttons & (1u << PAD_BUTTON_NORTH)) b5 |= 0x80;
        ds4[4] = b5;

        uint8_t b6 = 0;
        if (buttons & (1u << PAD_BUTTON_L1)) b6 |= 0x01;
        if (buttons & (1u << PAD_BUTTON_R1)) b6 |= 0x02;
        if (buttons & (1u << PAD_BUTTON_L2)) b6 |= 0x04;
        if (buttons & (1u << PAD_BUTTON_R2)) b6 |= 0x08;
        if (buttons & (1u << PAD_BUTTON_SHARE)) b6 |= 0x10;
        if (buttons & (1u << PAD_BUTTON_OPTION)) b6 |= 0x20;
        if (buttons & (1u << PAD_BUTTON_L3)) b6 |= 0x40;
        if (buttons & (1u << PAD_BUTTON_R3)) b6 |= 0x80;
        ds4[5] = b6;

        uint8_t b7 = (counter++ & 0x3F) << 2;
        if (buttons & (1u << PAD_BUTTON_PS)) b7 |= 0x01;
        if (buttons & (1u << PAD_BUTTON_TPAD)) b7 |= 0x02;
        ds4[6] = b7;

        ds4[7] = (buttons & (1u << PAD_BUTTON_L2)) ? 0xFF : 0x00;
        ds4[8] = (buttons & (1u << PAD_BUTTON_R2)) ? 0xFF : 0x00;
        ds4[11] = 0x03;
        return hid.SendReport(WIFIHID_RID_DS4, ds4, sizeof(ds4), 6);
    }

    bool sendKeyboard(uint8_t modifier, uint8_t key1) {
        uint8_t r[8] = {modifier, 0, key1, 0, 0, 0, 0, 0};
        return hid.SendReport(WIFIHID_RID_KEYBOARD, r, sizeof(r), 10);
    }

    bool sendMouse(uint8_t buttons, int8_t x, int8_t y, int8_t wheel, int8_t pan = 0) {
        uint8_t r[5] = {buttons, (uint8_t)x, (uint8_t)y, (uint8_t)wheel, (uint8_t)pan};
        return hid.SendReport(WIFIHID_RID_MOUSE, r, sizeof(r), 10);
    }

    uint16_t _onGetDescriptor(uint8_t *dst) override {
        size_t off = 0;
        memcpy(dst + off, kDs4ReportDescriptor, sizeof(kDs4ReportDescriptor));
        off += sizeof(kDs4ReportDescriptor);
        memcpy(dst + off, kKeyboardReportDescriptor, sizeof(kKeyboardReportDescriptor));
        off += sizeof(kKeyboardReportDescriptor);
        memcpy(dst + off, kMouseReportDescriptor, sizeof(kMouseReportDescriptor));
        off += sizeof(kMouseReportDescriptor);
        return (uint16_t)off;
    }

    uint16_t _onGetFeature(uint8_t report_id, uint8_t *buffer, uint16_t len) override {
        uint16_t want = len;
        switch (report_id) {
            case 0x02: want = 37; break;
            case 0xA3: want = 49; break;
            case 0x12: want = 16; break;
            case 0x03: want = 48; break;
            default: break;
        }
        if (want > len) want = len;
        memset(buffer, 0, want);
        return want;
    }

    void _onSetFeature(uint8_t report_id, const uint8_t *buffer, uint16_t len) override {
        (void)report_id;
        (void)buffer;
        (void)len;
    }

    void _onOutput(uint8_t report_id, const uint8_t *buffer, uint16_t len) override {
        (void)report_id;
        (void)buffer;
        (void)len;
    }

private:
    static uint8_t ds4Hat(uint8_t hat) {
        return hat == PAD_HAT_CENTER ? 0x08 : (uint8_t)(hat - 1);
    }

    USBHID hid;
    uint8_t ds4[DS4_REPORT_LEN];
    uint8_t counter = 0;
};

// ---------------------------------------------------------------- state

WifiHidDevice *g_dev = nullptr;
WifiHidMode g_mode = MODE_DS4;
bool g_usbStarted = false;
uint32_t g_buttons = 0;
uint8_t g_hat = PAD_HAT_CENTER;
uint8_t g_mouseButtons = 0;
uint32_t g_lastDs4Ms = 0;

String g_addr = "";
String g_client = "no client";
String g_last = "waiting";

const char *modeName(WifiHidMode mode) {
    if (mode == MODE_KEYBOARD) return "keyboard";
    if (mode == MODE_MOUSE) return "mouse";
    return "ds4";
}

const char *modeTitle(WifiHidMode mode) {
    if (mode == MODE_KEYBOARD) return "WIFI HID - KEYS";
    if (mode == MODE_MOUSE) return "WIFI HID - MOUSE";
    return "WIFI HID - DS4";
}

void ds4Tick();

void pumpDelay(uint32_t ms) {
    uint32_t start = millis();
    while (millis() - start < ms) {
        ds4Tick();
        delay(1);
    }
}

void ds4Tick() {
    if (!g_usbStarted || g_mode != MODE_DS4 || !g_dev) return;
    if (!tud_mounted()) return;
    uint32_t now = millis();
    if (now - g_lastDs4Ms < WIFIHID_DS4_PERIOD_MS) return;
    g_lastDs4Ms = now;
    g_dev->sendDs4(g_hat, g_buttons);
}

// ---------------------------------------------------------------- DS4 buttons

struct PadName {
    const char *name;
    uint8_t bit;
};

const PadName kPadButtons[] = {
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

struct HatName {
    const char *name;
    uint8_t hat;
};

const HatName kHats[] = {
    {"up",     PAD_HAT_UP   },
    {"down",   PAD_HAT_DOWN },
    {"left",   PAD_HAT_LEFT },
    {"right",  PAD_HAT_RIGHT},
    {"center", PAD_HAT_CENTER},
};

int8_t padBit(const String &name) {
    for (const auto &b : kPadButtons) {
        if (name.equalsIgnoreCase(b.name)) return (int8_t)b.bit;
    }
    return -1;
}

int8_t padHat(const String &name) {
    for (const auto &h : kHats) {
        if (name.equalsIgnoreCase(h.name)) return (int8_t)h.hat;
    }
    return -1;
}

// ---------------------------------------------------------------- keyboard

struct KeyName {
    const char *name;
    uint8_t key;
    uint8_t mod;
};

const KeyName kKeys[] = {
    {"up",        HID_KEY_ARROW_UP,    0},
    {"down",      HID_KEY_ARROW_DOWN,  0},
    {"left",      HID_KEY_ARROW_LEFT,  0},
    {"right",     HID_KEY_ARROW_RIGHT, 0},
    {"enter",     HID_KEY_ENTER,       0},
    {"cross",     HID_KEY_ENTER,       0},
    {"esc",       HID_KEY_ESCAPE,      0},
    {"circle",    HID_KEY_ESCAPE,      0},
    {"space",     HID_KEY_SPACE,       0},
    {"backspace", HID_KEY_BACKSPACE,   0},
    {"tab",       HID_KEY_TAB,         0},
    {"delete",    HID_KEY_DELETE,      0},
    {"insert",    HID_KEY_INSERT,      0},
    {"home",      HID_KEY_HOME,        0},
    {"end",       HID_KEY_END,         0},
    {"pageup",    HID_KEY_PAGE_UP,     0},
    {"pagedown",  HID_KEY_PAGE_DOWN,   0},
    {"ctrl",      0,                   0x01},
    {"shift",     0,                   0x02},
    {"alt",       0,                   0x04},
    {"gui",       0,                   0x08},
};

const KeyName *findKey(const String &name) {
    for (const auto &k : kKeys) {
        if (name.equalsIgnoreCase(k.name)) return &k;
    }
    return nullptr;
}

bool asciiToKey(char c, uint8_t &key, uint8_t &mod) {
    mod = 0;
    if (c >= 'a' && c <= 'z') {
        key = (uint8_t)(HID_KEY_A + (c - 'a'));
        return true;
    }
    if (c >= 'A' && c <= 'Z') {
        key = (uint8_t)(HID_KEY_A + (c - 'A'));
        mod = 0x02;
        return true;
    }
    if (c >= '1' && c <= '9') {
        key = (uint8_t)(HID_KEY_1 + (c - '1'));
        return true;
    }
    switch (c) {
        case '0': key = HID_KEY_0; return true;
        case ' ': key = HID_KEY_SPACE; return true;
        case '\n':
        case '\r': key = HID_KEY_ENTER; return true;
        case '\t': key = HID_KEY_TAB; return true;
        case '\b': key = HID_KEY_BACKSPACE; return true;
        case '-': key = HID_KEY_MINUS; return true;
        case '_': key = HID_KEY_MINUS; mod = 0x02; return true;
        case '=': key = HID_KEY_EQUAL; return true;
        case '+': key = HID_KEY_EQUAL; mod = 0x02; return true;
        case '[': key = HID_KEY_BRACKET_LEFT; return true;
        case '{': key = HID_KEY_BRACKET_LEFT; mod = 0x02; return true;
        case ']': key = HID_KEY_BRACKET_RIGHT; return true;
        case '}': key = HID_KEY_BRACKET_RIGHT; mod = 0x02; return true;
        case '\\': key = HID_KEY_BACKSLASH; return true;
        case '|': key = HID_KEY_BACKSLASH; mod = 0x02; return true;
        case ';': key = HID_KEY_SEMICOLON; return true;
        case ':': key = HID_KEY_SEMICOLON; mod = 0x02; return true;
        case '\'': key = HID_KEY_APOSTROPHE; return true;
        case '"': key = HID_KEY_APOSTROPHE; mod = 0x02; return true;
        case '`': key = HID_KEY_GRAVE; return true;
        case '~': key = HID_KEY_GRAVE; mod = 0x02; return true;
        case ',': key = HID_KEY_COMMA; return true;
        case '<': key = HID_KEY_COMMA; mod = 0x02; return true;
        case '.': key = HID_KEY_PERIOD; return true;
        case '>': key = HID_KEY_PERIOD; mod = 0x02; return true;
        case '/': key = HID_KEY_SLASH; return true;
        case '?': key = HID_KEY_SLASH; mod = 0x02; return true;
        case '!': key = HID_KEY_1; mod = 0x02; return true;
        case '@': key = HID_KEY_2; mod = 0x02; return true;
        case '#': key = HID_KEY_3; mod = 0x02; return true;
        case '$': key = HID_KEY_4; mod = 0x02; return true;
        case '%': key = HID_KEY_5; mod = 0x02; return true;
        case '^': key = HID_KEY_6; mod = 0x02; return true;
        case '&': key = HID_KEY_7; mod = 0x02; return true;
        case '*': key = HID_KEY_8; mod = 0x02; return true;
        case '(': key = HID_KEY_9; mod = 0x02; return true;
        case ')': key = HID_KEY_0; mod = 0x02; return true;
        default: return false;
    }
}

// ---------------------------------------------------------------- mouse

struct MouseButton {
    const char *name;
    uint8_t mask;
};

const MouseButton kMouseButtons[] = {
    {"left",    0x01},
    {"right",   0x02},
    {"middle",  0x04},
    {"back",    0x08},
    {"forward", 0x10},
};

uint8_t mouseMask(const String &name) {
    for (const auto &b : kMouseButtons) {
        if (name.equalsIgnoreCase(b.name)) return b.mask;
    }
    return 0;
}

const char *mouseButtonName(const String &name) {
    for (const auto &b : kMouseButtons) {
        if (name.equalsIgnoreCase(b.name)) return b.name;
    }
    return "left";
}

// ---------------------------------------------------------------- screen

void drawScreen() {
    drawMainBorderWithTitle(modeTitle(g_mode));
    tft.setTextColor(TFT_WHITE, bruceConfig.bgColor);
    tft.setTextSize(1);
    int y = 40;
    tft.setCursor(8, y);
    tft.println("listening " + g_addr);
    tft.setCursor(8, y + 18);
    tft.println(g_client);
    tft.setCursor(8, y + 36);
    tft.println(g_last);
    tft.setCursor(8, y + 60);
    tft.setTextColor(TFT_DARKGREY, bruceConfig.bgColor);
    tft.println("mode ds4|keyboard|mouse");
    tft.setCursor(8, y + 74);
    tft.println("BACK stops the server");
}

void status(const String &client, const String &last) {
    g_client = client;
    g_last = last;
    drawScreen();
}

// ---------------------------------------------------------------- actions

void padApply() {
    if (!g_dev) return;
    g_dev->sendDs4(g_hat, g_buttons);
    g_lastDs4Ms = millis();
}

void releaseActive() {
    if (!g_dev) return;
    if (g_mode == MODE_DS4) {
        g_buttons = 0;
        g_hat = PAD_HAT_CENTER;
        padApply();
    } else if (g_mode == MODE_KEYBOARD) {
        g_dev->sendKeyboard(0, 0);
    } else if (g_mode == MODE_MOUSE) {
        g_mouseButtons = 0;
        g_dev->sendMouse(0, 0, 0, 0);
    }
}

void startUsb() {
    applyIdentity(g_mode);
    // Keep the framework's own state in line too; the overridden callbacks are
    // what the host actually receives.
    USB.usbClass(0);
    USB.usbSubClass(0);
    USB.usbProtocol(0);
    g_dev = new WifiHidDevice();
    g_dev->begin();
    USB.begin();
    g_usbStarted = true;
    uint32_t start = millis();
    while (!tud_mounted() && millis() - start < WIFIHID_HID_SETTLE_MS) delay(5);
}

void switchMode(WifiHidMode next) {
    if (next == g_mode && g_usbStarted) return;
    releaseActive();
    g_mode = next;
    if (!g_usbStarted) {
        startUsb();
        return;
    }
    applyIdentity(g_mode);
    tud_disconnect();
    delay(80);
    tud_connect();
    uint32_t start = millis();
    while (!tud_mounted() && millis() - start < 1500) delay(5);
}

void keyboardTap(uint8_t key, uint8_t mod, uint16_t ms) {
    if (!g_dev) return;
    g_dev->sendKeyboard(mod, key);
    pumpDelay(ms ? ms : WIFIHID_TAP_MS);
    g_dev->sendKeyboard(0, 0);
}

void mouseSend(int8_t x, int8_t y, int8_t wheel) {
    if (!g_dev) return;
    g_dev->sendMouse(g_mouseButtons, x, y, wheel);
}

String keyList() {
    if (g_mode == MODE_DS4) {
        String out = "ok mode ds4:";
        for (const auto &b : kPadButtons) {
            out += " ";
            out += b.name;
        }
        out += " | hat:";
        for (const auto &h : kHats) {
            out += " ";
            out += h.name;
        }
        out += " | modes: ds4 keyboard mouse";
        return out;
    }
    if (g_mode == MODE_MOUSE) {
        return "ok mode mouse: move dx dy [wheel] | click left|right|middle | "
               "down|up left|right|middle|back|forward | scroll n | releaseall | "
               "modes: ds4 keyboard mouse";
    }
    String out = "ok mode keyboard:";
    for (const auto &k : kKeys) {
        out += " ";
        out += k.name;
    }
    out += " | text <string> | modes: ds4 keyboard mouse";
    return out;
}

// ---------------------------------------------------------------- protocol

String handlePadCommand(const String &cmd, const String &rest) {
    if (cmd == "releaseall") {
        g_buttons = 0;
        g_hat = PAD_HAT_CENTER;
        padApply();
        return "ok pad releaseall";
    }
    if (cmd == "hat") {
        int8_t hat = padHat(rest);
        if (hat < 0) return "err unknown hat " + rest;
        g_hat = (uint8_t)hat;
        padApply();
        pumpDelay(WIFIHID_PAD_TAP_MS);
        g_hat = PAD_HAT_CENTER;
        padApply();
        return "ok pad hat " + rest;
    }
    if (cmd == "press" || cmd == "release" || cmd == "hold") {
        String name = rest;
        String arg = "";
        int sp = rest.indexOf(' ');
        if (sp > 0) {
            name = rest.substring(0, sp);
            arg = rest.substring(sp + 1);
            arg.trim();
        }
        int8_t bit = padBit(name);
        if (bit < 0) return "err unknown button " + name;
        if (cmd == "press") {
            g_buttons |= (1u << bit);
            padApply();
            return "ok pad press " + name;
        }
        if (cmd == "release") {
            g_buttons &= ~(1u << bit);
            padApply();
            return "ok pad release " + name;
        }
        long ms = arg.length() ? arg.toInt() : 400;
        if (ms < 1) ms = 1;
        if (ms > WIFIHID_MAX_DELAY) ms = WIFIHID_MAX_DELAY;
        g_buttons |= (1u << bit);
        padApply();
        pumpDelay((uint16_t)ms);
        g_buttons &= ~(1u << bit);
        padApply();
        return "ok pad hold " + name + " " + String(ms);
    }
    int8_t bit = padBit(cmd);
    if (bit >= 0) {
        g_buttons |= (1u << bit);
        padApply();
        pumpDelay(WIFIHID_PAD_TAP_MS);
        g_buttons &= ~(1u << bit);
        padApply();
        return "ok pad tap " + cmd;
    }
    int8_t hat = padHat(cmd);
    if (hat >= 0) {
        g_hat = (uint8_t)hat;
        padApply();
        pumpDelay(WIFIHID_PAD_TAP_MS);
        g_hat = PAD_HAT_CENTER;
        padApply();
        return "ok pad hat " + cmd;
    }
    return "err unknown pad command " + cmd;
}

String handleMouseCommand(const String &sub, const String &args) {
    if (sub == "releaseall") {
        g_mouseButtons = 0;
        mouseSend(0, 0, 0);
        return "ok mouse releaseall";
    }
    if (sub == "move") {
        String a = args;
        String b = "";
        String c = "";
        int sp1 = a.indexOf(' ');
        if (sp1 > 0) {
            b = a.substring(sp1 + 1);
            a = a.substring(0, sp1);
            b.trim();
            int sp2 = b.indexOf(' ');
            if (sp2 > 0) {
                c = b.substring(sp2 + 1);
                b = b.substring(0, sp2);
                c.trim();
                b.trim();
            }
        }
        if (a.length() == 0 || b.length() == 0) return "err usage: move dx dy [wheel]";
        long dx = a.toInt();
        long dy = b.toInt();
        long wheel = c.length() ? c.toInt() : 0;
        if (dx < -127) dx = -127;
        if (dx > 127) dx = 127;
        if (dy < -127) dy = -127;
        if (dy > 127) dy = 127;
        if (wheel < -127) wheel = -127;
        if (wheel > 127) wheel = 127;
        mouseSend((int8_t)dx, (int8_t)dy, (int8_t)wheel);
        return "ok mouse move " + String(dx) + " " + String(dy) + " " + String(wheel);
    }
    if (sub == "click") {
        uint8_t mask = args.length() ? mouseMask(args) : 0x01;
        if (!mask) return "err unknown button " + args;
        g_dev->sendMouse((uint8_t)(g_mouseButtons | mask), 0, 0, 0);
        pumpDelay(30);
        g_dev->sendMouse(g_mouseButtons, 0, 0, 0);
        return "ok mouse click " + String(mouseButtonName(args.length() ? args : String("left")));
    }
    if (sub == "down" || sub == "up") {
        uint8_t mask = mouseMask(args);
        if (!mask) return "err unknown button " + args;
        if (sub == "down") g_mouseButtons |= mask;
        else g_mouseButtons &= (uint8_t)~mask;
        mouseSend(0, 0, 0);
        return "ok mouse " + sub + " " + String(mouseButtonName(args));
    }
    if (sub == "scroll") {
        long wheel = args.toInt();
        if (wheel < -127) wheel = -127;
        if (wheel > 127) wheel = 127;
        mouseSend(0, 0, (int8_t)wheel);
        return "ok mouse scroll " + String(wheel);
    }
    return "err unknown mouse command " + sub;
}

String handleKeyboardCommand(const String &cmd, const String &rest) {
    if (cmd == "text") {
        if (!g_dev) return "err hid not ready";
        size_t typed = 0;
        for (size_t i = 0; i < rest.length(); i++) {
            uint8_t key = 0, mod = 0;
            if (!asciiToKey(rest.charAt(i), key, mod)) continue;
            g_dev->sendKeyboard(mod, key);
            pumpDelay(12);
            g_dev->sendKeyboard(0, 0);
            delay(8);
            typed++;
        }
        return "ok text " + String((unsigned long)typed) + " chars";
    }
    if (cmd == "hold") {
        String name = rest;
        String arg = "";
        int sp = rest.indexOf(' ');
        if (sp > 0) {
            name = rest.substring(0, sp);
            arg = rest.substring(sp + 1);
            arg.trim();
        }
        const KeyName *k = findKey(name);
        uint8_t key = 0, mod = 0;
        if (!k && name.length() == 1 && asciiToKey(name.charAt(0), key, mod)) {
            long ms = arg.length() ? arg.toInt() : 400;
            if (ms < 1) ms = 1;
            if (ms > WIFIHID_MAX_DELAY) ms = WIFIHID_MAX_DELAY;
            keyboardTap(key, mod, (uint16_t)ms);
            return "ok hold " + name + " " + String(ms);
        }
        if (!k) return "err unknown key " + name;
        long ms = arg.length() ? arg.toInt() : 400;
        if (ms < 1) ms = 1;
        if (ms > WIFIHID_MAX_DELAY) ms = WIFIHID_MAX_DELAY;
        g_dev->sendKeyboard(k->mod, k->key);
        pumpDelay((uint16_t)ms);
        g_dev->sendKeyboard(0, 0);
        return "ok hold " + name + " " + String(ms);
    }
    String name = (cmd == "key" || cmd == "tap") ? rest : cmd;
    const KeyName *k = findKey(name);
    uint8_t key = 0, mod = 0;
    if (!k && name.length() == 1 && asciiToKey(name.charAt(0), key, mod)) {
        keyboardTap(key, mod, WIFIHID_TAP_MS);
        return "ok tap " + name;
    }
    if (!k) return "err unknown key " + name;
    keyboardTap(k->key, k->mod, WIFIHID_TAP_MS);
    return "ok tap " + name;
}

String handleCommand(const String &raw) {
    String line = raw;
    line.trim();
    if (!line.length()) return "ok idle";

    String cmd = line;
    String rest = "";
    int sp = line.indexOf(' ');
    if (sp > 0) {
        cmd = line.substring(0, sp);
        rest = line.substring(sp + 1);
        rest.trim();
    }
    cmd.toLowerCase();

    if (cmd == "ping") return "pong";
    if (cmd == "keys") return keyList();
    if (cmd == "exit") return "ok bye";

    if (cmd == "delay") {
        long ms = rest.toInt();
        if (ms < 0) ms = 0;
        if (ms > WIFIHID_MAX_DELAY) ms = WIFIHID_MAX_DELAY;
        pumpDelay((uint32_t)ms);
        return "ok delay " + String(ms);
    }

    if (cmd == "mode") {
        if (!rest.length()) return String("ok mode ") + modeName(g_mode);
        String want = rest;
        want.toLowerCase();
        WifiHidMode next = g_mode;
        if (want == "ds4" || want == "pad" || want == "ps4") next = MODE_DS4;
        else if (want == "keyboard" || want == "keys" || want == "kb") next = MODE_KEYBOARD;
        else if (want == "mouse") next = MODE_MOUSE;
        else return "err unknown mode " + rest + " (ds4|keyboard|mouse)";
        if (next != g_mode) {
            switchMode(next);
            status(g_client, String("mode ") + modeName(g_mode));
        }
        return String("ok mode ") + modeName(g_mode);
    }

    if (cmd == "releaseall") {
        releaseActive();
        return String("ok releaseall ") + modeName(g_mode);
    }

    if (cmd == "pad") {
        if (g_mode != MODE_DS4) return String("err mode is ") + modeName(g_mode) + " (send: mode ds4)";
        String sub = rest;
        String args = "";
        int sp2 = rest.indexOf(' ');
        if (sp2 > 0) {
            sub = rest.substring(0, sp2);
            args = rest.substring(sp2 + 1);
            args.trim();
        }
        sub.toLowerCase();
        return handlePadCommand(sub, args);
    }

    if (cmd == "mouse") {
        if (g_mode != MODE_MOUSE) return String("err mode is ") + modeName(g_mode) + " (send: mode mouse)";
        String sub = rest;
        String args = "";
        int sp2 = rest.indexOf(' ');
        if (sp2 > 0) {
            sub = rest.substring(0, sp2);
            args = rest.substring(sp2 + 1);
            args.trim();
        }
        sub.toLowerCase();
        return handleMouseCommand(sub, args);
    }

    if (cmd == "move" || cmd == "click" || cmd == "down" || cmd == "up" || cmd == "scroll") {
        if (g_mode != MODE_MOUSE) return String("err mode is ") + modeName(g_mode) + " (send: mode mouse)";
        return handleMouseCommand(cmd, rest);
    }

    if (g_mode != MODE_KEYBOARD) {
        if (g_mode == MODE_DS4) return "err mode is ds4 (use: pad ...)";
        return "err mode is mouse (use: mouse ...)";
    }

    return handleKeyboardCommand(cmd, rest);
}

void wifihid_run() {
    g_mode = MODE_DS4;
    g_buttons = 0;
    g_hat = PAD_HAT_CENTER;
    g_mouseButtons = 0;

    drawMainBorderWithTitle(modeTitle(g_mode));
    tft.setTextColor(TFT_WHITE, bruceConfig.bgColor);
    tft.setTextSize(1);
    tft.setCursor(8, 44);
    tft.println("bringing up WiFi...");

    if (WiFi.status() != WL_CONNECTED) {
        if (!wifiConnecttoKnownNet()) {
            if (!wifiConnectMenu(WIFI_MODE_STA)) {
                status("no wifi", "connect failed - back out");
                delay(1500);
                return;
            }
        }
    }
    if (WiFi.status() != WL_CONNECTED) {
        status("no wifi", "not connected");
        delay(1500);
        return;
    }

    g_addr = WiFi.localIP().toString() + ":" + String(WIFIHID_PORT);
    tft.setCursor(8, 44);
    tft.println("arming USB HID...");

    startUsb();
    if (!g_dev) {
        status("hid failed", "USB HID not available");
        delay(1500);
        return;
    }

    WiFiServer server(WIFIHID_PORT);
    server.begin();
    server.setNoDelay(true);

    WiFiClient client;
    status("no client", "ready on " + g_addr);

    while (!check(EscPress)) {
        ds4Tick();
        if (!client || !client.connected()) {
            if (client) {
                client.stop();
                status("no client", "disconnected");
            }
            WiFiClient incoming = server.accept();
            if (!incoming) {
                delay(5);
                continue;
            }
            client = incoming;
            client.setTimeout(20);
            client.println("WIFIHID 1");
            client.flush();
            status(client.remoteIP().toString(), "client connected");
        }

        while (client.available()) {
            String line = client.readStringUntil('\n');
            if (!line.length()) continue;
            String reply = handleCommand(line);
            client.println(reply);
            client.flush();
            String shown = line;
            shown.trim();
            if (shown.length() > 22) shown = shown.substring(0, 22);
            status(client.remoteIP().toString(), "> " + shown);
            if (reply == "ok bye") {
                client.stop();
                break;
            }
        }
        delay(2);
    }

    releaseActive();
    client.stop();
    server.end();
}

} // namespace

void wifihid_setup() {
    // One entry starts the unified server directly (DS4 is the default mode);
    // the laptop switches to keyboard or mouse with `mode keyboard|mouse`.
    wifihid_run();
}

#else // no USB HID on this build

void wifihid_setup() {
    drawMainBorderWithTitle("WIFI HID");
    tft.setTextColor(TFT_RED, bruceConfig.bgColor);
    tft.setTextSize(1);
    tft.setCursor(8, 48);
    tft.println("needs a USB HID build");
    delay(1500);
}

#endif
