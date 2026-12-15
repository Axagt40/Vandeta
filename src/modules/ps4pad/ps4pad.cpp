/*
 * ps4pad - drive the PS4 with a USB HID gamepad, controlled from the laptop.
 *
 * The keyboard bridge (ps4keys) cannot reach two places: the user-select / PIN
 * screen and any running game, because a keyboard has no PS button and the login
 * screen ignores keyboards outright. A gamepad solves both by construction - if
 * the console accepts it.
 *
 * That "if" is the open question this module exists to answer. The PS4 accepts
 * HID keyboards because they are standard; controllers are expected to be DS4s,
 * and Sony's pads answer an authentication challenge. A plain HID gamepad may be
 * ignored, in which case the module says so and the route is a real controller.
 */
#include "ps4pad.h"

#include "core/display.h"
#include "core/mykeyboard.h"
#include "core/wifi/wifi_common.h"
#include "globals.h"

#if !defined(LITE_VERSION) && defined(USB_as_HID)

#include "ds4_hid.h"

#include <USB.h>
#include <WiFi.h>

#define PS4PAD_PORT 8098
#define PS4PAD_HID_SETTLE_MS 1500
#define PS4PAD_TAP_MS 60
#define PS4PAD_MAX_DELAY 10000

namespace {

struct PadButton {
    const char *name;
    uint8_t code;
};

// PS4 names on the left, standard gamepad codes on the right.
const PadButton kButtons[] = {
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

Ds4Pad *pad = nullptr;
uint32_t g_buttons = 0;
uint8_t g_hat = PAD_HAT_CENTER;

int8_t buttonCode(const String &name) {
    for (const auto &b : kButtons) {
        if (name.equalsIgnoreCase(b.name)) return (int8_t)b.code;
    }
    return -1;
}

int8_t hatCode(const String &name) {
    for (const auto &h : kHats) {
        if (name.equalsIgnoreCase(h.name)) return (int8_t)h.hat;
    }
    return -1;
}

String keyList() {
    String out = "";
    for (const auto &b : kButtons) {
        if (out.length()) out += " ";
        out += b.name;
    }
    out += " | hat:";
    for (const auto &h : kHats) {
        out += " ";
        out += h.name;
    }
    return out;
}

// Push the current button/hat state to the console. Every command ends here, so
// what the console sees is always exactly what g_buttons and g_hat say.
void apply() {
    if (!pad) return;
    pad->send(g_hat, g_buttons);
}

void releaseAll() {
    g_buttons = 0;
    g_hat = PAD_HAT_CENTER;
    apply();
}

String g_addr = "";
String g_client = "no client";
String g_last = "waiting";

void drawScreen() {
    drawMainBorderWithTitle("PS4 PAD");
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
        if (ms > PS4PAD_MAX_DELAY) ms = PS4PAD_MAX_DELAY;
        delay(ms);
        return "ok delay " + String(ms);
    }

    if (cmd == "releaseall") {
        releaseAll();
        return "ok releaseall";
    }

    if (cmd == "hat") {
        int8_t hat = hatCode(rest);
        if (hat < 0) return "err unknown hat " + rest;
        g_hat = (uint8_t)hat;
        apply();
        delay(PS4PAD_TAP_MS);
        g_hat = PAD_HAT_CENTER;
        apply();
        return "ok hat " + rest;
    }

    if (cmd == "press" || cmd == "release" || cmd == "hold") {
        String name = rest;
        String arg = "";
        int sp2 = rest.indexOf(' ');
        if (sp2 > 0) {
            name = rest.substring(0, sp2);
            arg = rest.substring(sp2 + 1);
            arg.trim();
        }
        int8_t code = buttonCode(name);
        if (code < 0) return "err unknown button " + name;
        if (cmd == "press") {
            g_buttons |= (1u << code);
            apply();
            return "ok press " + name;
        }
        if (cmd == "release") {
            g_buttons &= ~(1u << code);
            apply();
            return "ok release " + name;
        }
        long ms = arg.length() ? arg.toInt() : 400;
        if (ms < 1) ms = 1;
        if (ms > PS4PAD_MAX_DELAY) ms = PS4PAD_MAX_DELAY;
        g_buttons |= (1u << code);
        apply();
        delay((uint16_t)ms);
        g_buttons &= ~(1u << code);
        apply();
        return "ok hold " + name + " " + String(ms);
    }

    // A bare name is a tap: a button if it is one, otherwise a dpad direction.
    int8_t code = buttonCode(cmd);
    if (code >= 0) {
        g_buttons |= (1u << code);
        apply();
        delay(PS4PAD_TAP_MS);
        g_buttons &= ~(1u << code);
        apply();
        return "ok tap " + cmd;
    }
    int8_t hat = hatCode(cmd);
    if (hat >= 0) {
        g_hat = (uint8_t)hat;
        apply();
        delay(PS4PAD_TAP_MS);
        g_hat = PAD_HAT_CENTER;
        apply();
        return "ok tap " + cmd;
    }
    return "err unknown command " + line;
}

} // namespace

void ps4pad_setup() {
    drawMainBorderWithTitle("PS4 PAD");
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

    g_addr = WiFi.localIP().toString() + ":" + String(PS4PAD_PORT);
    tft.setCursor(8, 44);
    tft.println("arming USB gamepad...");

    // Descriptors are built once, inside begin(), so the pad must exist before
    // it: the core refuses to add a device after TinyUSB has started.
    pad = new Ds4Pad();
    pad->begin();
    delay(PS4PAD_HID_SETTLE_MS);

    WiFiServer server(PS4PAD_PORT);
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
            client.println("PS4PAD 1");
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

    releaseAll();
    client.stop();
    server.end();
}

#else // no USB HID on this build

void ps4pad_setup() {
    drawMainBorderWithTitle("PS4 PAD");
    tft.setTextColor(TFT_RED, bruceConfig.bgColor);
    tft.setTextSize(1);
    tft.setCursor(8, 48);
    tft.println("needs a USB HID build");
    delay(1500);
}

#endif
