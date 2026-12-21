/*
 * wifihid - WiFi HID: gamepad (DS4 profile), keyboard and mouse over USB,
 * commanded over WiFi.
 *
 * One entry, one server, one HID device. The active personality supplies its
 * own report and configuration descriptors (ds4_ps4_profile.h for DS4, and a
 * compact keyboard or mouse descriptor otherwise), and a `mode` command
 * switches the report stream, identity (VID/PID/strings) and descriptors on
 * the fly by detaching and re-attaching the USB device, so the host re-reads
 * them without a reboot.
 *
 * DS4 mode presents the profile the PS4 accepts: Razer 1532:0401 identity, a
 * single HID interface with a 481-byte report descriptor and the non-zero
 * calibration, controller, pairing and version feature reports. The report
 * 0x01 payload is streamed every ~4 ms while in DS4 mode because the console
 * expects a steady stream, not one report per command. Authentication feature
 * reports F0-F2 are left unanswered/stalled, like the no-key third-party pads
 * the console accepts at startup. The device descriptor has a zero device
 * class, unlike the framework's default MISC/IAD identity.
 *
 * Protocol (one command per line, one reply per command)
 * -----------------------------------------------------
 *   WIFIHID 1                 greeting, sent once when a client connects
 *   mode                      report the active personality
 *   mode ds4|keyboard|mouse   switch personality on the fly (re-enumerates USB)
 *   usbreset [ms]             detach USB, wait (default 2500 ms), re-attach and
 *                             register the DS4 again (no physical replug)
 *   keys                      what the current personality accepts
 *   usb                       USB mount state and recent feature report log
 *   reboot                    reboot the board (returns to USB serial)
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
#include "device/usbd_pvt.h"

#include "../../../lib/Bad_Usb_Lib/USBHID.h"
#include "../../../lib/Bad_Usb_Lib/USBHIDDS4.h"
#include "../../../lib/Bad_Usb_Lib/USBHIDDescriptors.h"
#include "../../../lib/Bad_Usb_Lib/ds4_ps4_profile.h"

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
static const size_t kCombinedDescriptorLen = 1024;

enum WifiHidMode : uint8_t { MODE_DS4 = 0, MODE_KEYBOARD = 1, MODE_MOUSE = 2 };

static WifiHidMode g_mode = MODE_DS4;
static volatile bool g_rebootRequested = false;

static void applyIdentity(WifiHidMode mode) {
    if (mode == MODE_DS4) {
        usbHidUseDs4Identity();
    } else if (mode == MODE_KEYBOARD) {
        usbHidUseSimpleIdentity(
            0x303A, 0x8001, "Vandeta", "Wifi HID Keyboard", "", (uint16_t)sizeof(kKeyboardReportDescriptor)
        );
    } else {
        usbHidUseSimpleIdentity(
            0x303A, 0x8002, "Vandeta", "Wifi HID Mouse", "", (uint16_t)sizeof(kMouseReportDescriptor)
        );
    }
}

// TinyUSB fails SET_CONFIGURATION when it meets an interface class with no
// driver, so the audio interfaces only exist to satisfy the console's
// descriptor check; this application driver consumes and ignores them.
static void audioSkipInit(void) {}
static bool audioSkipDeinit(void) { return true; }
static void audioSkipReset(uint8_t rhport) { (void)rhport; }
static uint16_t audioSkipOpen(uint8_t rhport, tusb_desc_interface_t const *desc_itf, uint16_t max_len) {
    (void)rhport;
    if (!desc_itf || desc_itf->bInterfaceClass != TUSB_CLASS_AUDIO) return 0;
    const uint8_t *p = (const uint8_t *)desc_itf;
    uint16_t used = 0;
    while (used < max_len) {
        uint8_t len = p[0];
        if (len < 2) break;
        if (used > 0 && p[1] == TUSB_DESC_INTERFACE) break;
        if ((uint16_t)used + len > max_len) break;
        used = (uint16_t)(used + len);
        p += len;
    }
    return used >= 9 ? used : 0;
}
static bool audioSkipControl(uint8_t rhport, uint8_t stage, tusb_control_request_t const *request) {
    if (stage != CONTROL_STAGE_SETUP) return true;
    if (request->bRequest == TUSB_REQ_SET_INTERFACE) return tud_control_status(rhport, request);
    if (request->bRequest == TUSB_REQ_GET_INTERFACE) {
        uint8_t alt = 0;
        return tud_control_xfer(rhport, request, &alt, 1);
    }
    return false;
}
static bool audioSkipXfer(uint8_t rhport, uint8_t ep_addr, xfer_result_t result, uint32_t xferred_bytes) {
    (void)rhport; (void)ep_addr; (void)result; (void)xferred_bytes;
    return true;
}
static const usbd_class_driver_t kAudioSkipDriver = {
    "audio-skip", audioSkipInit, audioSkipDeinit, audioSkipReset, audioSkipOpen,
    audioSkipControl, audioSkipXfer, NULL, NULL
};
extern "C" usbd_class_driver_t const *usbd_app_driver_get_cb(uint8_t *driver_count) {
    *driver_count = 1;
    return &kAudioSkipDriver;
}


namespace {

// ---------------------------------------------------------------- USB device

struct UsbEvent {
    uint8_t kind;
    uint8_t id;
    uint16_t len;
};
static UsbEvent g_usbEvents[16];
static volatile uint8_t g_usbEventCount = 0;

static void usbLog(uint8_t kind, uint8_t id, uint16_t len) {
    uint8_t slot = (uint8_t)(g_usbEventCount & 15);
    g_usbEvents[slot] = {kind, id, len};
    g_usbEventCount = (uint8_t)(g_usbEventCount + 1);
}

class WifiHidDevice : public USBHIDDevice {
public:
    WifiHidDevice() {
        static bool initialized = false;
        if (!initialized) {
            initialized = true;
            hid.addDevice(this, kCombinedDescriptorLen);
        }
    }

    void begin() { hid.begin(); }

    bool sendDs4(uint8_t hat, uint32_t buttons) {
        ds4.build(hat, buttons);
        // Report-complete only fires after the host polls the interrupt IN
        // endpoint (Linux/PS4 poll every few ms); 6 ms raced the poll and made
        // SendReport() report failure even though the report was delivered.
        return hid.SendReport(WIFIHID_RID_DS4, ds4.data(), ds4.size(), 30);
    }

    bool sendKeyboard(uint8_t modifier, uint8_t key1) {
        uint8_t r[8] = {modifier, 0, key1, 0, 0, 0, 0, 0};
        return hid.SendReport(WIFIHID_RID_KEYBOARD, r, sizeof(r), 30);
    }

    bool sendMouse(uint8_t buttons, int8_t x, int8_t y, int8_t wheel, int8_t pan = 0) {
        uint8_t r[5] = {buttons, (uint8_t)x, (uint8_t)y, (uint8_t)wheel, (uint8_t)pan};
        return hid.SendReport(WIFIHID_RID_MOUSE, r, sizeof(r), 30);
    }

    uint16_t _onGetDescriptor(uint8_t *dst) override {
        if (g_mode == MODE_KEYBOARD) {
            memcpy(dst, kKeyboardReportDescriptor, sizeof(kKeyboardReportDescriptor));
            return (uint16_t)sizeof(kKeyboardReportDescriptor);
        }
        if (g_mode == MODE_MOUSE) {
            memcpy(dst, kMouseReportDescriptor, sizeof(kMouseReportDescriptor));
            return (uint16_t)sizeof(kMouseReportDescriptor);
        }
        memcpy(dst, kDs4Ps4ReportDescriptor, sizeof(kDs4Ps4ReportDescriptor));
        return (uint16_t)sizeof(kDs4Ps4ReportDescriptor);
    }

    uint16_t _onGetFeature(uint8_t report_id, uint8_t *buffer, uint16_t len) override {
        uint16_t res = (g_mode == MODE_DS4) ? ds4GetFeatureReport(report_id, buffer, len) : 0xFFFF;
        usbLog('G', report_id, res == 0xFFFF ? 0xFFFF : res);
        // Makes TinyUSB's 1 + returned length wrap to zero, which stalls
        // GET_REPORT the same way the no-auth reference pad does.
        return res;
    }

    void _onSetFeature(uint8_t report_id, const uint8_t *buffer, uint16_t len) override {
        usbLog('S', report_id, len);
        (void)buffer;
    }

    void _onOutput(uint8_t report_id, const uint8_t *buffer, uint16_t len) override {
        usbLog('O', report_id, len);
        (void)buffer;
    }

private:
    USBHID hid;
    Ds4Report ds4;
};

// ---------------------------------------------------------------- state

WifiHidDevice *g_dev = nullptr;
bool g_usbStarted = false;
uint32_t g_buttons = 0;
uint8_t g_hat = PAD_HAT_CENTER;
uint8_t g_mouseButtons = 0;
uint32_t g_lastDs4Ms = 0;
uint32_t g_lastPadWaitMs = 0;
bool g_lastPadWaitOk = false;

String g_addr = "";
String g_client = "no client";
String g_last = "waiting";

const char *modeName(WifiHidMode mode) {
    if (mode == MODE_KEYBOARD) return "keyboard";
    if (mode == MODE_MOUSE) return "mouse";
    return "ds4";
}

const char *modeTitle(WifiHidMode mode) {
    (void)mode;
    return "WIFI HID";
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

int8_t padBit(const String &name) { return ds4ButtonBit(name.c_str()); }

int8_t padHat(const String &name) { return ds4HatCode(name.c_str()); }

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
    tft.setCursor(8, y + 14);
    tft.print("mode: ");
    tft.println(modeName(g_mode));
    tft.setCursor(8, y + 28);
    tft.println(g_client);
    tft.setCursor(8, y + 42);
    tft.println(g_last);
    tft.setCursor(8, y + 62);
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

bool padApply() {
    if (!g_dev) return false;
    bool ok = g_dev->sendDs4(g_hat, g_buttons);
    if (ok) g_lastDs4Ms = millis();
    return ok;
}

// A command must not be acknowledged before its state actually reached the
// host: right after startUsb() the console may still be enumerating, so the
// first report (notably the PS press needed to register the pad) could be
// dropped. Retry until the HID pipe accepts it.
bool padApplyWait(uint32_t timeoutMs) {
    uint32_t start = millis();
    bool ok = false;
    do {
        if (!g_usbStarted) break;
        if (tud_mounted() && padApply()) { ok = true; break; }
        // The 4 ms DS4 stream keeps the IN endpoint busy almost all the time;
        // a 5 ms poll can lock onto the busy phase and miss the short ready
        // window until the timeout. Check every millisecond instead.
        delay(1);
    } while (millis() - start < timeoutMs);
    g_lastPadWaitMs = millis() - start;
    g_lastPadWaitOk = ok;
    return ok;
}

bool sendKeyboardWait(uint8_t mod, uint8_t key, uint32_t timeoutMs = 15000) {
    uint32_t start = millis();
    do {
        if (!g_usbStarted || !g_dev) return false;
        if (tud_mounted() && g_dev->sendKeyboard(mod, key)) return true;
        delay(1);
    } while (millis() - start < timeoutMs);
    return false;
}

bool mouseSendWait(int8_t x, int8_t y, int8_t wheel, uint32_t timeoutMs = 15000) {
    uint32_t start = millis();
    do {
        if (!g_usbStarted || !g_dev) return false;
        if (tud_mounted() && g_dev->sendMouse(g_mouseButtons, x, y, wheel)) return true;
        delay(1);
    } while (millis() - start < timeoutMs);
    return false;
}

// Register the pad with the console: after a (re)connect the PS4 only claims
// the DualShock once it sees the PS button. Used on startup in DS4 mode and
// after switching back from keyboard/mouse.
void registerDs4() {
    if (!g_dev || g_mode != MODE_DS4) return;
    g_buttons = 0;
    g_hat = PAD_HAT_CENTER;
    g_buttons |= (1u << PAD_BUTTON_PS);
    if (!padApplyWait(15000)) {
        g_buttons = 0;
        return;
    }
    pumpDelay(200);
    g_buttons &= ~(1u << PAD_BUTTON_PS);
    padApplyWait(15000);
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
    // Let the final release report complete before dropping the bus: tearing
    // the connection down with an IN transfer still in flight leaves TinyUSB's
    // HID endpoint busy after the next connect, so SendReport fails.
    delay(100);
    g_mode = next;
    if (!g_usbStarted) {
        startUsb();
        if (g_mode == MODE_DS4) registerDs4();
        return;
    }
    applyIdentity(g_mode);
    tinyusb_hid_reload_descriptors();
    tud_disconnect();
    // Give the host time to notice the unplug; a short glitch can make it keep
    // the previous identity and descriptors without re-enumerating.
    uint32_t start = millis();
    while (tud_mounted() && millis() - start < 500) delay(5);
    delay(500);
    tud_connect();
    start = millis();
    while (!tud_mounted() && millis() - start < 3000) delay(5);
    delay(200);
    if (next == MODE_DS4) registerDs4();
}

bool keyboardTap(uint8_t key, uint8_t mod, uint16_t ms) {
    if (!g_dev) return false;
    if (!sendKeyboardWait(mod, key)) return false;
    pumpDelay(ms ? ms : WIFIHID_TAP_MS);
    sendKeyboardWait(0, 0);
    return true;
}

String keyList() {
    if (g_mode == MODE_DS4) {
        String out = "ok mode ds4:";
        for (uint8_t i = 0; i < kDs4ButtonCount; i++) {
            out += " ";
            out += kDs4Buttons[i].name;
        }
        out += " | hat:";
        for (uint8_t i = 0; i < kDs4HatCount; i++) {
            out += " ";
            out += kDs4Hats[i].name;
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
        if (!padApplyWait(5000)) {
            g_hat = PAD_HAT_CENTER;
            return "err pad not ready";
        }
        pumpDelay(WIFIHID_PAD_TAP_MS);
        g_hat = PAD_HAT_CENTER;
        padApplyWait(5000);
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
            if (!padApplyWait(5000)) {
                g_buttons &= ~(1u << bit);
                return "err pad not ready";
            }
            return "ok pad press " + name;
        }
        if (cmd == "release") {
            g_buttons &= ~(1u << bit);
            if (!padApplyWait(5000)) return "err pad not ready";
            return "ok pad release " + name;
        }
        long ms = arg.length() ? arg.toInt() : 400;
        if (ms < 1) ms = 1;
        if (ms > WIFIHID_MAX_DELAY) ms = WIFIHID_MAX_DELAY;
        g_buttons |= (1u << bit);
        if (!padApplyWait(5000)) {
            g_buttons &= ~(1u << bit);
            return "err pad not ready";
        }
        pumpDelay((uint16_t)ms);
        g_buttons &= ~(1u << bit);
        padApplyWait(5000);
        return "ok pad hold " + name + " " + String(ms);
    }
    int8_t bit = padBit(cmd);
    if (bit >= 0) {
        g_buttons |= (1u << bit);
        if (!padApplyWait(5000)) {
            g_buttons &= ~(1u << bit);
            return "err pad not ready";
        }
        // The PS press that registers the pad with the console needs a little
        // longer than a normal UI tap.
        pumpDelay(bit == PAD_BUTTON_PS ? 200 : WIFIHID_PAD_TAP_MS);
        g_buttons &= ~(1u << bit);
        padApplyWait(5000);
        return "ok pad tap " + cmd;
    }
    int8_t hat = padHat(cmd);
    if (hat >= 0) {
        g_hat = (uint8_t)hat;
        if (!padApplyWait(5000)) {
            g_hat = PAD_HAT_CENTER;
            return "err pad not ready";
        }
        pumpDelay(WIFIHID_PAD_TAP_MS);
        g_hat = PAD_HAT_CENTER;
        padApplyWait(5000);
        return "ok pad hat " + cmd;
    }
    return "err unknown pad command " + cmd;
}

String handleMouseCommand(const String &sub, const String &args) {
    if (sub == "releaseall") {
        g_mouseButtons = 0;
        if (!mouseSendWait(0, 0, 0)) return "err mouse not ready";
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
        if (!mouseSendWait((int8_t)dx, (int8_t)dy, (int8_t)wheel)) return "err mouse not ready";
        return "ok mouse move " + String(dx) + " " + String(dy) + " " + String(wheel);
    }
    if (sub == "click") {
        uint8_t mask = args.length() ? mouseMask(args) : 0x01;
        if (!mask) return "err unknown button " + args;
        if (!mouseSendWait((uint8_t)(g_mouseButtons | mask), 0, 0, 0)) return "err mouse not ready";
        pumpDelay(30);
        mouseSendWait(g_mouseButtons, 0, 0, 0);
        return "ok mouse click " + String(mouseButtonName(args.length() ? args : String("left")));
    }
    if (sub == "down" || sub == "up") {
        uint8_t mask = mouseMask(args);
        if (!mask) return "err unknown button " + args;
        if (sub == "down") g_mouseButtons |= mask;
        else g_mouseButtons &= (uint8_t)~mask;
        if (!mouseSendWait(0, 0, 0)) return "err mouse not ready";
        return "ok mouse " + sub + " " + String(mouseButtonName(args));
    }
    if (sub == "scroll") {
        long wheel = args.toInt();
        if (wheel < -127) wheel = -127;
        if (wheel > 127) wheel = 127;
        if (!mouseSendWait(0, 0, (int8_t)wheel)) return "err mouse not ready";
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
            if (!sendKeyboardWait(mod, key)) return "err keyboard not ready";
            pumpDelay(12);
            sendKeyboardWait(0, 0);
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
            if (!keyboardTap(key, mod, (uint16_t)ms)) return "err keyboard not ready";
            return "ok hold " + name + " " + String(ms);
        }
        if (!k) return "err unknown key " + name;
        long ms = arg.length() ? arg.toInt() : 400;
        if (ms < 1) ms = 1;
        if (ms > WIFIHID_MAX_DELAY) ms = WIFIHID_MAX_DELAY;
        if (!sendKeyboardWait(k->mod, k->key)) return "err keyboard not ready";
        pumpDelay((uint16_t)ms);
        sendKeyboardWait(0, 0);
        return "ok hold " + name + " " + String(ms);
    }
    String name = (cmd == "key" || cmd == "tap") ? rest : cmd;
    const KeyName *k = findKey(name);
    uint8_t key = 0, mod = 0;
    if (!k && name.length() == 1 && asciiToKey(name.charAt(0), key, mod)) {
        if (!keyboardTap(key, mod, WIFIHID_TAP_MS)) return "err keyboard not ready";
        return "ok tap " + name;
    }
    if (!k) return "err unknown key " + name;
    if (!keyboardTap(k->key, k->mod, WIFIHID_TAP_MS)) return "err keyboard not ready";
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
    if (cmd == "reboot") {
        g_rebootRequested = true;
        return "ok reboot";
    }
    if (cmd == "usb") {
        String out = String("ok usb mounted=") + (tud_mounted() ? "1" : "0") +
                     " ready=" + (tud_ready() ? "1" : "0") +
                     " susp=" + (tud_suspended() ? "1" : "0") +
                     " hid=" + (tud_hid_n_ready(0) ? "1" : "0") +
                     " wait=" + String((unsigned long)g_lastPadWaitMs) +
                     (g_lastPadWaitOk ? "ok" : "fail") +
                     " events=" + String((unsigned long)g_usbEventCount);
        uint8_t count = g_usbEventCount > 16 ? 16 : g_usbEventCount;
        uint8_t first = (uint8_t)(g_usbEventCount - count);
        for (uint8_t i = 0; i < count; i++) {
            const UsbEvent &ev = g_usbEvents[(first + i) & 15];
            out += " ";
            out += (char)ev.kind;
            out += ":";
            out += String(ev.id, HEX);
            out += "(";
            out += String((unsigned long)ev.len);
            out += ")";
        }
        return out;
    }
    if (cmd == "exit") return "ok bye";

    if (cmd == "delay") {
        long ms = rest.toInt();
        if (ms < 0) ms = 0;
        if (ms > WIFIHID_MAX_DELAY) ms = WIFIHID_MAX_DELAY;
        pumpDelay((uint32_t)ms);
        return "ok delay " + String(ms);
    }

    if (cmd == "usbreset" || cmd == "reconnect") {
        if (!g_usbStarted || !g_dev) return "err usb not started";
        long ms = rest.length() ? rest.toInt() : 2500;
        if (ms < 300) ms = 300;
        if (ms > 8000) ms = 8000;
        g_buttons = 0;
        g_hat = PAD_HAT_CENTER;
        releaseActive();
        // Let the release report land, then drop the D+ pull-up so the host
        // sees a real unplug for long enough to forget the old session.
        delay(120);
        tud_disconnect();
        uint32_t start = millis();
        while (tud_mounted() && millis() - start < 1200) delay(5);
        delay((uint32_t)ms);
        applyIdentity(g_mode);
        // Do NOT reload the HID report descriptor here: the mode has not
        // changed, and freeing it makes TinyUSB rebuild/reparse it during the
        // console's GET_DESCRIPTOR(report) request, which the PS4 times out on
        // (usb_hid_attach: Get Report Descriptor failed) so the pad is never
        // polled again. Only switchMode() needs the reload.
        tud_connect();
        start = millis();
        while (!tud_mounted() && millis() - start < 4000) delay(5);
        delay(250);
        if (g_mode == MODE_DS4) registerDs4();
        status(g_client, "usbreset done");
        return String("ok usbreset mounted=") + (tud_mounted() ? "1" : "0") +
               " ms=" + String(ms);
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
    registerDs4();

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
            if (g_rebootRequested) {
                client.stop();
                server.end();
                delay(150);
                ESP.restart();
                return;
            }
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
