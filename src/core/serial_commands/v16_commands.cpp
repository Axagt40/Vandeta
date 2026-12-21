#include "v16_commands.h"
#include "modules/NRF24/nrf_mousejack.h"
#include "modules/ble/ble_capture.h"
#include "modules/v16/v16.h"
#include <globals.h>

static String v16Hex(const uint8_t *data, size_t len) {
    static const char *h = "0123456789ABCDEF";
    String out;
    for (size_t i = 0; i < len; i++) {
        out += h[(data[i] >> 4) & 0xF];
        out += h[data[i] & 0xF];
    }
    return out;
}

static uint32_t v16SessionCallback(cmd *c) {
    Command cmd(c);
    String sub = cmd.getArgument(0).getValue();
    String a = cmd.getArgument(1).getValue();
    sub.trim();
    sub.toLowerCase();
    a.trim();
    if (sub == "start") {
        bool ok = v16SessionStart(a.length() ? a.c_str() : "run");
        return ok;
    }
    if (sub == "stop") {
        String path;
        bool ok = v16SessionStop(path);
        return ok;
    }
    if (sub == "bundle") {
        String dir, sum, err;
        bool ok = v16SessionBundle(dir, sum, err);
        if (!ok) {
            serialDevice->println("session bundle ok=0 error=" + err);
            return false;
        }
        serialDevice->println(sum);
        return true;
    }
    if (sub == "status" || sub.length() == 0) {
        serialDevice->println("session " + v16SessionStatus());
        return true;
    }
    serialDevice->println("usage: session start [label] | stop | bundle | status");
    return false;
}

static uint32_t v16PosCallback(cmd *c) {
    Command cmd(c);
    String sub = cmd.getArgument(0).getValue();
    String a = cmd.getArgument(1).getValue();
    String b = cmd.getArgument(2).getValue();
    String d = cmd.getArgument(3).getValue();
    sub.trim();
    sub.toLowerCase();
    a.trim();
    b.trim();
    d.trim();
    if (sub == "manual") {
        if (!a.length() || !b.length()) {
            serialDevice->println("usage: pos manual <lat> <lon> [alt]");
            return false;
        }
        double alt = d.length() ? d.toFloat() : 0.0;
        return v16PosManual(a.toFloat(), b.toFloat(), alt);
    }
    if (sub == "feed") {
        if (a.length()) {
            // `pos feed $GPGGA,...` (no spaces in an NMEA sentence)
            bool gotFix = false;
            bool ok = v16PosParseNmea(a.c_str(), &gotFix);
            serialDevice->println(
                String("pos feed ok=") + (ok ? 1 : 0) + " fix=" + (gotFix ? 1 : 0) + " source=" +
                (gotFix ? "nmea" : "none")
            );
            return gotFix;
        }
        String sum, err;
        bool ok = v16PosFeed(8000, sum, err);
        if (!ok) serialDevice->println("pos feed ok=0 error=" + err);
        return ok;
    }
    if (sub == "i2c") {
        if (a.equalsIgnoreCase("on") || a == "1") return v16PosI2c(true);
        if (a.equalsIgnoreCase("off") || a == "0") return v16PosI2c(false);
        serialDevice->println("usage: pos i2c on|off");
        return false;
    }
    if (sub == "status" || sub.length() == 0) {
        String s;
        v16PosStatus(s);
        serialDevice->println(s);
        return true;
    }
    serialDevice->println("usage: pos manual <lat> <lon> [alt] | feed [nmea] | i2c on|off | status");
    return false;
}

static void v16PrintTargets() {
    int n = mjGetTargetCount();
    for (int i = 0; i < n; i++) {
        uint8_t addr[5] = {0};
        uint8_t ch = 0;
        MjDeviceType tp = MJ_DEVICE_UNKNOWN;
        if (!mjGetTarget(i, addr, &ch, &tp)) continue;
        serialDevice->println(
            String("TARGET idx=") + String(i) + " type=" + String((int)tp) + " ch=" + String((int)ch) +
            " addr=" + v16Hex(addr, 5)
        );
    }
}

static uint8_t v16MediaUsage(const String &name) {
    String n = name;
    n.toLowerCase();
    if (n == "mute") return 0xE2;
    if (n == "volup" || n == "volumeup" || n == "vol+") return 0xE9;
    if (n == "voldown" || n == "volumedown" || n == "vol-") return 0xEA;
    if (n == "play" || n == "playpause") return 0xCD;
    if (n == "next" || n == "tracknext") return 0xB5;
    if (n == "prev" || n == "previous") return 0xB6;
    if (n == "home") return 0x223;
    return 0;
}

static uint32_t v16Nrf24Callback(cmd *c) {
    Command cmd(c);
    String area = cmd.getArgument(0).getValue();
    String action = cmd.getArgument(1).getValue();
    String a = cmd.getArgument(2).getValue();
    String b = cmd.getArgument(3).getValue();
    String c3 = cmd.getArgument(4).getValue();
    String d = cmd.getArgument(5).getValue();
    String e = cmd.getArgument(6).getValue();
    String f = cmd.getArgument(7).getValue();
    String g = cmd.getArgument(8).getValue();
    area.trim();
    area.toLowerCase();
    action.trim();
    action.toLowerCase();
    a.trim();
    b.trim();
    if (area == "jack") {
        if (action == "list" || action.length() == 0) {
            mjListProtocols();
            v16PrintTargets();
            serialDevice->println(
                String("RESULT nrf24 jack list protocols=") + String(MJ_PROTOCOL_COUNT) + " targets=" +
                String(mjGetTargetCount())
            );
            return true;
        }
        if (action == "scan") {
            uint32_t sec = a.length() ? (uint32_t)a.toInt() : 30;
            if (sec < 1) sec = 1;
            if (sec > 120) sec = 120;
            serialDevice->println("nrf24 jack scan listening " + String((unsigned long)sec) + "s...");
            int n = mjScanHeadless(sec * 1000UL);
            v16PrintTargets();
            serialDevice->println(
                String("RESULT nrf24 jack scan found=") + String(n < 0 ? 0 : n) + " error=" +
                (n < 0 ? "NRF24 not connected" : "none")
            );
            return n > 0;
        }
        if (action == "send") {
            // join the text tokens so both quoted and unquoted text work
            String text = b;
            String parts[6] = {c3, d, e, f, g, ""};
            for (int i = 0; i < 6; i++) {
                if (!parts[i].length()) continue;
                text += " " + parts[i];
            }
            text.replace("\"", "");
            text.trim();
            if (!a.length() || !text.length()) {
                serialDevice->println("usage: nrf24 jack send <proto> \"<text>\"");
                return false;
            }
            bool ok = mjSendTextHeadless(a.c_str(), text.c_str());
            serialDevice->println(
                String("RESULT nrf24 jack send ok=") + (ok ? 1 : 0) + " proto=" + a +
                (ok ? "" : " error=no scanned target for protocol or NRF24 absent")
            );
            return ok;
        }
        if (action == "key") {
            if (!a.length() || !b.length()) {
                serialDevice->println("usage: nrf24 jack key <proto> <hid_hex> [modifier_hex]");
                return false;
            }
            uint8_t key = (uint8_t)strtol(b.c_str(), nullptr, 16);
            uint8_t mod = c3.length() ? (uint8_t)strtol(c3.c_str(), nullptr, 16) : 0;
            bool ok = mjSendKeyHeadless(a.c_str(), key, mod);
            serialDevice->println(
                String("RESULT nrf24 jack key ok=") + (ok ? 1 : 0) + " proto=" + a + " key=" + String(key)
            );
            return ok;
        }
        if (action == "media") {
            if (!a.length() || !b.length()) {
                serialDevice->println("usage: nrf24 jack media <proto> <mute|volup|voldown|play|next|prev>");
                return false;
            }
            uint8_t usage = v16MediaUsage(b);
            if (!usage) {
                serialDevice->println("unknown media key: " + b);
                return false;
            }
            bool ok = mjSendMediaHeadless(a.c_str(), usage);
            serialDevice->println(
                String("RESULT nrf24 jack media ok=") + (ok ? 1 : 0) + " proto=" + a + " key=" + b
            );
            return ok;
        }
        serialDevice->println("usage: nrf24 jack scan [sec] | send <proto> \"<text>\" | key <proto> <hex> | media <proto> <key> | list");
        return false;
    }
    if (area == "water") {
        uint32_t sec = action.length() ? (uint32_t)action.toInt() : 10;
        if (sec < 1) sec = 1;
        if (sec > 300) sec = 300;
        int frames = v16NrfWaterfall(sec, false);
        return frames > 0;
    }
    if (area == "prox") {
        String addr = action;
        uint32_t sec = a.length() ? (uint32_t)a.toInt() : 15;
        String sum;
        bool ok = v16NrfProx(addr.c_str(), sec, sum);
        if (!ok) serialDevice->println(sum);
        return ok;
    }
    serialDevice->println("usage: nrf24 jack ... | water [sec] | prox <addr> [sec]");
    return false;
}

void createV16Commands(SimpleCLI *cli) {
    Command sessCmd = cli->addCommand("session", v16SessionCallback);
    sessCmd.addPosArg("sub", "status");
    sessCmd.addPosArg("label", "");

    Command posCmd = cli->addCommand("pos", v16PosCallback);
    posCmd.addPosArg("sub", "status");
    posCmd.addPosArg("a", "");
    posCmd.addPosArg("b", "");
    posCmd.addPosArg("c", "");

    Command nrfCmd = cli->addCommand("nrf24", v16Nrf24Callback);
    nrfCmd.addPosArg("area", "");
    nrfCmd.addPosArg("action", "");
    nrfCmd.addPosArg("a", "");
    nrfCmd.addPosArg("b", "");
    nrfCmd.addPosArg("c", "");
    nrfCmd.addPosArg("d", "");
    nrfCmd.addPosArg("e", "");
    nrfCmd.addPosArg("f", "");
    nrfCmd.addPosArg("g", "");
}
