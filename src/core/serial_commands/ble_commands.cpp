#include "ble_commands.h"
#include "modules/ble/ble_spam.h"
#include "modules/ble/ble_capture.h"
#include "modules/v16/v16.h"
#include <globals.h>

// BLE spam from the console without the mquickjs interpreter.
//
// The JS binding (`ble.spam()`) works but drags the ~19 KB interpreter in, and
// on this board that is what pushed the advertising-data allocation over the
// DMA-capable internal limit. The UI path has the memory but needs a hand on the
// device. This verb drives the same headless loop directly:
//
//   ble spam start <mode|index> [device|preset] [seconds]
//   ble spam stop
//   ble spam status
//   ble modes
//
// `start` returns immediately: the loop runs on its own task, so `stop` can be
// typed while the spam is on the air.

static bool bleParseMode(const String &token, uint8_t &out) {
    int count = headlessBleSpamModeCount();
    if (!token.length()) {
        out = 0;
        return count > 0;
    }
    for (int i = 0; i < count; i++) {
        if (token.equalsIgnoreCase(headlessBleSpamModeName(i))) {
            out = (uint8_t)i;
            return true;
        }
    }
    // SimpleCLI splits on spaces, so a multi-word label cannot be one argument.
    // Accept a distinguishing word instead: `beacon` -> "BLE Beacon Spam".
    String needle = token;
    needle.toLowerCase();
    for (int i = 0; i < count; i++) {
        String label = headlessBleSpamModeName(i);
        label.toLowerCase();
        if (needle.length() && label.indexOf(needle) >= 0) {
            out = (uint8_t)i;
            return true;
        }
    }
    if (isDigit(token[0])) {
        int idx = token.toInt();
        if (idx >= 0 && idx < count) {
            out = (uint8_t)idx;
            return true;
        }
    }
    return false;
}

static int bleParseDevice(const String &token, uint8_t attackIndex) {
    int count = headlessBleSpamDeviceCount(attackIndex);
    if (!token.length()) return 0;
    for (int i = 0; i < count; i++) {
        if (token.equalsIgnoreCase(headlessBleSpamDeviceName(attackIndex, i))) return i;
    }
    if (isDigit(token[0])) {
        int idx = token.toInt();
        if (idx >= 0 && idx < count) return idx;
    }
    return -1;
}

static void blePrintModes() {
    int count = headlessBleSpamModeCount();
    for (int i = 0; i < count; i++) {
        serialDevice->println(String(i) + " " + headlessBleSpamModeName(i));
    }
    serialDevice->println(String("ble modes count=") + String(count));
}

static void blePrintSpamStatus() {
    serialDevice->println(
        String("ble spam running=") + (headlessBleSpamActive() ? "1" : "0") + " sent=" +
        String((uint32_t)headlessBleSpamLastSent())
    );
}

uint32_t bleCallback(cmd *c) {
    Command cmd(c);
    String area = cmd.getArgument(0).getValue();
    String action = cmd.getArgument(1).getValue();
    String modeArg = cmd.getArgument(2).getValue();
    String deviceArg = cmd.getArgument(3).getValue();
    String secondsArg = cmd.getArgument(4).getValue();
    area.trim();
    area.toLowerCase();
    action.trim();
    action.toLowerCase();
    modeArg.trim();
    deviceArg.trim();
    secondsArg.trim();

    if (area == "modes") {
        blePrintModes();
        return true;
    }
    if (area.length() == 0 || area == "status") {
        blePrintSpamStatus();
        return true;
    }
    if (area == "capture") {
        uint32_t sec = action.length() ? (uint32_t)action.toInt() : 5;
        if (sec < 1) sec = 1;
        if (sec > 30) sec = 30;
        int n = bleCaptureRun(sec * 1000UL);
        serialDevice->println(String("RESULT ble capture ok=1 count=") + String(n));
        return n > 0;
    }
    if (area == "clone") {
        int idx = action.length() ? action.toInt() : 0;
        bool rot = modeArg.equalsIgnoreCase("rot") || modeArg == "1" || modeArg.equalsIgnoreCase("rotate");
        uint32_t sec = deviceArg.length() ? (uint32_t)deviceArg.toInt() : 8;
        if (sec < 1) sec = 1;
        if (sec > 60) sec = 60;
        if (bleCaptureCount() == 0) {
            serialDevice->println("ble clone capturing 4s first...");
            bleCaptureRun(4000);
        }
        String sum, err;
        bool ok = v16BleClone(idx, rot, sec * 1000UL, sum, err);
        serialDevice->println(ok ? sum : ("RESULT ble clone ok=0 error=" + err));
        return ok;
    }
    if (area != "spam") {
        serialDevice->println("usage: ble spam ... | capture [sec] | clone <index> [rot] [sec] | status");
        return false;
    }

    if (action == "status" || action.length() == 0) {
        blePrintSpamStatus();
        return true;
    }

    if (action == "stop") {
        headlessBleSpamStop();
        serialDevice->println(String("ble spam stop ok=1 running=") + (headlessBleSpamActive() ? "1" : "0"));
        return true;
    }

    if (action == "start") {
        uint8_t attack = 0;
        if (!bleParseMode(modeArg, attack)) {
            blePrintModes();
            serialDevice->println("ble spam start ok=0 error=unknown mode");
            return false;
        }
        int device = bleParseDevice(deviceArg, attack);
        if (device < 0) {
            serialDevice->println("ble spam start ok=0 error=unknown preset");
            return false;
        }
        uint32_t seconds = 30;
        if (secondsArg.length()) {
            long v = secondsArg.toInt();
            seconds = (v > 0) ? (uint32_t)v : 30;
            if (seconds > 300) seconds = 300;
        }
        bool ok = headlessBleSpamStart(attack, device, seconds * 1000);
        serialDevice->println(
            String("ble spam start ok=") + (ok ? "1" : "0") + " mode=" +
            headlessBleSpamModeName(attack) + " device=" + headlessBleSpamDeviceName(attack, device) +
            " seconds=" + String(seconds) + (ok ? "" : " error=already running or task refused")
        );
        return ok;
    }

    serialDevice->println("usage: ble spam start <mode|index> [device|preset] [seconds] | stop | status");
    return false;
}

void createBleCommands(SimpleCLI *cli) {
    Command ble = cli->addCommand("ble", bleCallback);
    ble.addPosArg("area", "");
    ble.addPosArg("action", "");
    ble.addPosArg("mode", "");
    ble.addPosArg("device", "");
    ble.addPosArg("seconds", "");
}
