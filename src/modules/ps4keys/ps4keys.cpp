/*
 * ps4keys - drive the PS4 UI from the laptop while the cable stays in the PS4.
 *
 * Why this exists
 * ---------------
 * The T-Embed CC1101 has exactly one USB-C port. Plugged into the PS4 it is a
 * USB HID keyboard (that is the whole point), and in that mode the USB CDC
 * console that the laptop talks to is gone - `badusb run_from_file` still works,
 * but only for a script the device already has on its card. Driving the console
 * interactively therefore needs a second channel, and the only one left is WiFi.
 *
 * So: this module puts the board into USB HID keyboard mode and then serves a
 * tiny line protocol on TCP, one key token per line. The PC side
 * (build-ps4jb/ps4keys.py) sends tokens; the PS4 sees a keyboard typing.
 *
 * Protocol (one command per line, one reply per command)
 * -----------------------------------------------------
 *   PS4KEYS 1                 greeting, sent once when a client connects
 *   up | down | left | right | enter | esc | space | backspace | tab
 *                             tap that key (a bare key name is a tap)
 *   tap <key>                 same, explicit
 *   hold <key> <ms>           press, wait, release
 *   text <anything>           type the rest of the line as characters
 *   delay <ms>                wait (max 10000)
 *   keys                      list the accepted key names
 *   ping                      -> pong
 *   exit                      close this connection
 * Every command answers `ok ...` or `err <reason>`, so a caller can wait for
 * each step instead of guessing with sleeps.
 *
 * Safety
 * ------
 * Nothing here touches the PS4 except HID reports: no payload, no network
 * request to the console, no state kept between runs. The PS4 sees a keyboard
 * being used; the device stops the server and releases every key on BACK.
 */
#include "ps4keys.h"

#include "core/display.h"
#include "core/mykeyboard.h"
#include "core/wifi/wifi_common.h"
#include "globals.h"
#include "modules/badusb_ble/ducky_typer.h"

#if !defined(LITE_VERSION) && defined(USB_as_HID)

#include <WiFi.h>

#define PS4KEYS_PORT 8099
#define PS4KEYS_HID_SETTLE_MS 1500 // time for the PS4 to enumerate the keyboard
#define PS4KEYS_TAP_MS 45
#define PS4KEYS_MAX_DELAY 10000

namespace {

struct KeyName {
    const char *name;
    uint8_t code;
};

// Names on the left are what the PC sends; the right side is what the PS4 sees.
// cross/circle are aliases because PS4 prompts are written in those terms.
const KeyName kKeys[] = {
    {"up",        KEY_UP_ARROW   },
    {"down",      KEY_DOWN_ARROW },
    {"left",      KEY_LEFT_ARROW },
    {"right",     KEY_RIGHT_ARROW},
    {"enter",     KEY_RETURN     },
    {"cross",     KEY_RETURN     },
    {"x",         KEY_RETURN     },
    {"esc",       KEY_ESC        },
    {"circle",    KEY_ESC        },
    {"o",         KEY_ESC        },
    {"space",     KEY_SPACE      },
    {"backspace", KEYBACKSPACE   },
    {"tab",       KEYTAB         },
};

uint8_t keyCode(const String &name) {
    for (const auto &k : kKeys) {
        if (name.equalsIgnoreCase(k.name)) return k.code;
    }
    return 0;
}

String keyList() {
    String out = "";
    for (const auto &k : kKeys) {
        if (out.length()) out += " ";
        out += k.name;
    }
    return out;
}

// ---- screen -------------------------------------------------------------

String g_addr = "";
String g_client = "no client";
String g_last = "waiting";

void drawScreen() {
    drawMainBorderWithTitle("PS4 KEYS");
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
    tft.println("BACK stops the server");
}

void status(const String &client, const String &last) {
    g_client = client;
    g_last = last;
    drawScreen();
}

// ---- HID ----------------------------------------------------------------

void tapKey(uint8_t code, uint16_t ms) {
    if (!hid_usb) return;
    hid_usb->press(code);
    delay(ms ? ms : PS4KEYS_TAP_MS);
    hid_usb->release(code);
    hid_usb->releaseAll();
}

// ---- protocol -----------------------------------------------------------

// Returns the reply line for one command (never empty).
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

    if (cmd == "keys") return "ok " + keyList();

    if (cmd == "exit") return "ok bye";

    if (cmd == "delay") {
        long ms = rest.toInt();
        if (ms < 0) ms = 0;
        if (ms > PS4KEYS_MAX_DELAY) ms = PS4KEYS_MAX_DELAY;
        delay(ms);
        return "ok delay " + String(ms);
    }

    if (cmd == "text") {
        if (!hid_usb) return "err hid not ready";
        hid_usb->print(rest);
        return "ok text " + String(rest.length()) + " chars";
    }

    if (cmd == "hold") {
        String name = rest;
        String arg = "";
        int sp2 = rest.indexOf(' ');
        if (sp2 > 0) {
            name = rest.substring(0, sp2);
            arg = rest.substring(sp2 + 1);
            arg.trim();
        }
        uint8_t code = keyCode(name);
        if (!code) return "err unknown key " + name;
        long ms = arg.length() ? arg.toInt() : 400;
        if (ms < 1) ms = 1;
        if (ms > PS4KEYS_MAX_DELAY) ms = PS4KEYS_MAX_DELAY;
        tapKey(code, (uint16_t)ms);
        return "ok hold " + name + " " + String(ms);
    }

    // "tap <key>" and a bare "<key>" both tap
    String name = (cmd == "tap") ? rest : cmd;
    uint8_t code = keyCode(name);
    if (!code) return "err unknown command " + line;
    tapKey(code, PS4KEYS_TAP_MS);
    return "ok tap " + name;
}

} // namespace

void ps4keys_setup() {
    drawMainBorderWithTitle("PS4 KEYS");
    tft.setTextColor(TFT_WHITE, bruceConfig.bgColor);
    tft.setTextSize(1);
    tft.setCursor(8, 44);
    tft.println("bringing up WiFi...");

    // Reuse whatever the user already configured; only ask if there is nothing.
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

    g_addr = WiFi.localIP().toString() + ":" + String(PS4KEYS_PORT);
    tft.setCursor(8, 44);
    tft.println("arming USB keyboard...");

    // This is the same path the BadUSB menu uses, so the VID/PID/layout from
    // BadUSB > HID Settings apply here too.
    ducky_startKb(hid_usb, false);
    if (!hid_usb) {
        status("hid failed", "USB HID not available");
        delay(1500);
        return;
    }
    // The PS4 needs a moment to enumerate the new device before it accepts keys.
    delay(PS4KEYS_HID_SETTLE_MS);

    WiFiServer server(PS4KEYS_PORT);
    server.begin();
    server.setNoDelay(true);

    WiFiClient client;
    status("no client", "ready on " + g_addr);

    while (!check(EscPress)) {
        if (!client || !client.connected()) {
            if (client) {
                client.stop();
                status("no client", "disconnected");
            }
            WiFiClient incoming = server.accept();
            if (!incoming) {
                delay(30);
                continue;
            }
            client = incoming;
            client.setTimeout(20);
            client.println("PS4KEYS 1");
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

    if (hid_usb) hid_usb->releaseAll();
    client.stop();
    server.end();
}

#else // no USB HID on this build

void ps4keys_setup() {
    drawMainBorderWithTitle("PS4 KEYS");
    tft.setTextColor(TFT_RED, bruceConfig.bgColor);
    tft.setTextSize(1);
    tft.setCursor(8, 48);
    tft.println("needs a USB HID build");
    delay(1500);
}

#endif
