#include "debug_commands.h"
#include "core/dev/build_info.h"

#include "core/radio_mem.h"
#include "core/sd_functions.h"
#include "core/usb_debug/usbdebug.h"
#include "core/display.h" // activeMenuOptions()
#include "core/massStorage.h"
#include "core/utils.h"    // getOptionsJSON()
#include "core/packet_view.h" // pktPcap* - live PCAP over USB
#include "esp_heap_caps.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <globals.h>

#if !defined(LITE_VERSION) && !defined(DISABLE_INTERPRETER)
#include "modules/bjs_interpreter/interpreter.h"
#endif
#include "modules/ble/flipper_link.h" // `flipper rpc <hex>`: drive the app's RPC handler

/*********************************************************************
**  Developer Options CLI verbs (the renamed USB Debugging page)
**
**  These extend the stock Bruce serial CLI (src/core/serial_commands/)
**  rather than replacing it: file operations, JS execution, device
**  control and system queries keep using the existing commands, which the
**  debug layer only decorates (relative paths, history, batching).
*********************************************************************/

static bool requireDebug() {
    if (UsbDebug::enabled()) return true;
    serialDevice->println("Developer Options are OFF. Enable them in Config > System Config > Developer Options");
    serialDevice->println("(or 'usbdebug on' - the setting is persisted).");
    return false;
}

// Re-join the arguments from `from` on, so `queue js /x.js` keeps its path.
static String joinArgs(cmd *c, int from = 0) {
    Command cmd(c);
    String out;
    int n = cmd.countArgs();
    for (int i = from; i < n; i++) {
        if (out.length() > 0) out += " ";
        out += cmd.getArgument(i).getValue();
    }
    return out;
}

 // --------------------------------------------------------------------------
// usbdebug <on|off|status|dev on|dev off|proto text|proto binary|reset>
 // --------------------------------------------------------------------------
static uint32_t usbDebugCallback(cmd *c) {
    Command cmd(c);
    String action = cmd.getArgument(0).getValue();
    action.trim();
    action.toLowerCase();

    if (action == "on" || action == "1" || action == "enable") {
        // One switch now covers the console and the speed profile. The two
        // persisted keys stay together so the UI toggle and this verb cannot
        // disagree (see ConfigMenu::usbDebugMenu).
        bruceConfig.setUsbDebug(1);
        bruceConfig.setUsbDebugDevMode(1);
        UsbDebug::applyDevMode(true);
        serialDevice->println("Developer Mode: ON (persisted, active immediately)");
        serialDevice->println("verbs: " + String(UsbDebug::verbList()));
        return true;
    }
    if (action == "off" || action == "0" || action == "disable") {
        bruceConfig.setUsbDebug(0);
        bruceConfig.setUsbDebugDevMode(0);
        UsbDebug::applyDevMode(false);
        serialDevice->println("Developer Mode: OFF");
        return true;
    }
    if (action == "dev") {
        // Alias, not a second switch: the speed profile is part of Developer
        // Mode now, so `usbdebug dev` drives the same combined flag instead of
        // leaving the console on and the profile off.
        String v = cmd.getArgument(1).getValue();
        v.trim();
        v.toLowerCase();
        bool on = !(v == "off" || v == "0" || v == "false");
        bruceConfig.setUsbDebug(on ? 1 : 0);
        bruceConfig.setUsbDebugDevMode(on ? 1 : 0);
        UsbDebug::applyDevMode(on);
        serialDevice->println(on ? "Developer Mode: ON" : "Developer Mode: OFF");
        return true;
    }
    if (action == "proto") {
        String v = cmd.getArgument(1).getValue();
        v.trim();
        v.toLowerCase();
        if (v == "binary") {
            UsbDebug::setBinaryMode(true);
            return true;
        }
        if (v == "text") {
            UsbDebug::setBinaryMode(false);
            return true;
        }
        serialDevice->println("usage: usbdebug proto text|binary");
        return false;
    }
    if (action == "reset") {
        UsbDebug::clearQueue();
        UsbDebug::clearWatches();
        serialDevice->println("Debug session state cleared (queue + watches)");
        return true;
    }

    // status (default)
    serialDevice->println("Developer Mode: " + String(UsbDebug::enabled() ? "ON" : "OFF"));
    serialDevice->println("  speed profile  : " + String(UsbDebug::devMode() ? "ON" : "OFF"));
    serialDevice->println("  protocol       : " + String(UsbDebug::binaryMode() ? "binary" : "text"));
    serialDevice->println("  preferred proto: " + String(bruceConfig.usbDebugBinary ? "binary" : "text"));
    serialDevice->println("  queue          : " + String(UsbDebug::batchBusy() ? "running" : "idle"));
    serialDevice->println("  error stream   : " + String(UsbDebug::errorStream() ? "ON" : "OFF"));
    serialDevice->println("  cwd            : " + UsbDebug::cwd());
    serialDevice->println("  threads        : console=serialcmds  ui=main loop  interpreter=js task");
    return true;
}

 // --------------------------------------------------------------------------
// cd / pwd
 // --------------------------------------------------------------------------
static uint32_t cdCallback(cmd *c) {
    if (!requireDebug()) return false;
    Command cmd(c);
    String path = cmd.getArgument(0).getValue();
    path.trim();
    if (path.length() == 0) path = "/";
    if (UsbDebug::changeDir(path)) {
        serialDevice->println(UsbDebug::cwd());
        return true;
    }
    serialDevice->println("cd: no such directory: " + path);
    return false;
}

static uint32_t pwdCallback(cmd *c) {
    if (!requireDebug()) return false;
    serialDevice->println(UsbDebug::cwd());
    return true;
}

 // --------------------------------------------------------------------------
// queue / batch
 // --------------------------------------------------------------------------
static uint32_t queueCallback(cmd *c) {
    if (!requireDebug()) return false;
    String line = joinArgs(c);
    line.trim();
    if (line.length() == 0) {
        serialDevice->println("usage: queue <command> [args]");
        return false;
    }
    UsbDebug::queueCommand(line);
    serialDevice->println("queued: " + line);
    return true;
}

static uint32_t batchCallback(cmd *c) {
    if (!requireDebug()) return false;
    Command cmd(c);
    String action = cmd.getArgument(0).getValue();
    action.trim();
    action.toLowerCase();

    if (action == "on") {
        UsbDebug::setBatchMode(true);
        serialDevice->println("batch mode ON (queued commands drain one per tick)");
        return true;
    }
    if (action == "off") {
        UsbDebug::setBatchMode(false);
        UsbDebug::clearQueue();
        serialDevice->println("batch mode OFF, queue cleared");
        return true;
    }
    if (action == "clear") {
        UsbDebug::clearQueue();
        serialDevice->println("queue cleared");
        return true;
    }
    if (action == "run" || action == "start") {
        UsbDebug::setBatchMode(true);
        serialDevice->println("batch draining...");
        return true;
    }
    serialDevice->println("batch: " + String(UsbDebug::batchMode() ? "running" : "idle"));
    return true;
}

 // --------------------------------------------------------------------------
// history / complete
 // --------------------------------------------------------------------------
static uint32_t historyCallback(cmd *c) {
    if (!requireDebug()) return false;
    Command cmd(c);
    String arg = cmd.getArgument(0).getValue();
    arg.trim();
    if (arg == "clear") {
        serialDevice->println("History cleared (use 'settings usbDebug 0' to fully reset)");
        return true;
    }
    size_t limit = arg.length() ? (size_t)arg.toInt() : 0;
    UsbDebug::printHistory(limit);
    return true;
}

static uint32_t completeCallback(cmd *c) {
    if (!requireDebug()) return false;
    Command cmd(c);
    String prefix = cmd.getArgument(0).getValue();
    prefix.trim();
    String hit = UsbDebug::complete(prefix);
    if (hit.length() == 0) serialDevice->println("complete: no match for '" + prefix + "'");
    else serialDevice->println(hit);
    return true;
}

 // --------------------------------------------------------------------------
// hotreload / liveupdate
 // --------------------------------------------------------------------------
static uint32_t hotReloadCallback(cmd *c) {
    if (!requireDebug()) return false;
    Command cmd(c);
    String action = cmd.getArgument(0).getValue();
    String path = cmd.getArgument(1).getValue();
    action.trim();
    action.toLowerCase();
    path.trim();

    if (action == "on") {
        UsbDebug::setHotReload(true);
        serialDevice->println("hot reload ON");
        return true;
    }
    if (action == "off") {
        UsbDebug::setHotReload(false);
        serialDevice->println("hot reload OFF");
        return true;
    }
    if (action == "add") {
        if (path.length() == 0) {
            serialDevice->println("usage: hotreload add <path.js>");
            return false;
        }
        if (UsbDebug::addWatch(path)) {
            serialDevice->println("watching " + UsbDebug::resolve(path));
            return true;
        }
        serialDevice->println("cannot watch (not found, or 8 files already watched): " + path);
        return false;
    }
    if (action == "remove") {
        serialDevice->println(UsbDebug::removeWatch(path) ? "watch removed" : "not watched: " + path);
        return true;
    }
    if (action == "list" || action.length() == 0) {
        UsbDebug::listWatches();
        return true;
    }
    serialDevice->println("usage: hotreload on|off|add <path>|remove <path>|list");
    return false;
}

static uint32_t liveUpdateCallback(cmd *c) {
    if (!requireDebug()) return false;
    String what = joinArgs(c);
    what.trim();
    if (what.length() == 0) what = "status";
    serialDevice->println(UsbDebug::liveUpdate(what));
    return true;
}

 // --------------------------------------------------------------------------
// errors / log
 // --------------------------------------------------------------------------
static uint32_t errorsCallback(cmd *c) {
    if (!requireDebug()) return false;
    Command cmd(c);
    String action = cmd.getArgument(0).getValue();
    action.trim();
    action.toLowerCase();
    UsbDebug::printErrors(action == "clear");
    return true;
}

static uint32_t logCallback(cmd *c) {
    if (!requireDebug()) return false;
    Command cmd(c);
    String action = cmd.getArgument(0).getValue();
    action.trim();
    action.toLowerCase();
    if (action == "on") {
        UsbDebug::setErrorStream(true);
        return true;
    }
    if (action == "off") {
        UsbDebug::setErrorStream(false);
        return true;
    }
    // Simple, human/AI friendly forms: `log show` dumps the ring, `log clear`
    // empties it. `log on|off` keeps streaming ESP-IDF errors live.
    if (action == "show" || action == "dump" || action == "list") {
        UsbDebug::printErrors(false);
        return true;
    }
    if (action == "clear") {
        UsbDebug::printErrors(true);
        serialDevice->println("log: cleared");
        return true;
    }
    serialDevice->println("log: error stream " + String(UsbDebug::errorStream() ? "ON" : "OFF") + " (log on|off|show|clear)");
    return true;
}

 // --------------------------------------------------------------------------
// usb exit - leave USB storage/HID mode and come back on the serial console
 // --------------------------------------------------------------------------
// Entering Mass Storage or a USB HID personality hands the USB peripheral to
// TinyUSB, which disconnects this console; the board then needs either a
// physical BACK press or a reset to return. This verb is deliberately just a
// restart: it changes nothing in the USB stack, so it cannot regress the
// working HID/MSC code, and any live command channel (the console before the
// OTG takeover, or the WebUI `/cm` bridge while MassStorage/Background WebUI
// is running) can use it to come straight back to USB-Serial-JTAG.
static uint32_t usbExitCallback(cmd *c) {
    if (!requireDebug()) return false;
    Command cmd(c);
    String what = cmd.getArgument(0).getValue();
    what.trim();
    what.toLowerCase();
    if (what.length() && what != "exit" && what != "leave" && what != "storage" && what != "hid") {
        serialDevice->println("usage: usb exit [storage|hid]  - restart out of USB storage/HID mode");
        return false;
    }
#ifdef SOC_USB_OTG_SUPPORTED
    MassStorage::setShouldStop(true);
#endif
    returnToMenu = true;
    EscPress = true;
    serialDevice->println("usb: leaving USB mode and restarting to restore the serial console");
    serialDevice->flush();
    delay(120);
    ESP.restart();
    return true;
}

 // --------------------------------------------------------------------------
// proc / sys
 // --------------------------------------------------------------------------
static uint32_t procCallback(cmd *c) {
    if (!requireDebug()) return false;

    UBaseType_t n = uxTaskGetNumberOfTasks();
    TaskStatus_t *arr = (TaskStatus_t *)malloc(n * sizeof(TaskStatus_t));
    if (!arr) {
        serialDevice->println("proc: out of memory");
        return false;
    }
    uint32_t totalRuntime = 0;
    n = uxTaskGetSystemState(arr, n, &totalRuntime);

    serialDevice->println("Tasks: " + String((uint32_t)n));
    serialDevice->println("  name\tstate\tprio\thwm\tcore");
    for (UBaseType_t i = 0; i < n; i++) {
        String line = "  ";
        line += arr[i].pcTaskName;
        line += "\t";
        line += String((int)arr[i].eCurrentState);
        line += "\t";
        line += String((uint32_t)arr[i].uxCurrentPriority);
        line += "\t";
        line += String((uint32_t)arr[i].usStackHighWaterMark);
        line += "\t";
        // tskNO_AFFINITY (0x7FFFFFFF) used to print as 2147483647; call it what
        // it is so the column stays readable.
        if (arr[i].xCoreID == tskNO_AFFINITY) line += "any";
        else line += String((int)arr[i].xCoreID);
        serialDevice->println(line);
    }
    free(arr);

    serialDevice->println(
        "interpreter_state=" + String((int)interpreter_state) +
        "  wizard/hypervisor: none (no RTOS process control exposed)"
    );
    serialDevice->println("batch running=" + String(UsbDebug::batchBusy() ? "yes" : "no"));
    return true;
}

static uint32_t sysCallback(cmd *c) {
    if (!requireDebug()) return false;
    serialDevice->println("chip        : " + String(ESP.getChipModel()) + " rev " + String(ESP.getChipRevision()));
    serialDevice->println("cores       : " + String(ESP.getChipCores()) + " @ " + String(getCpuFrequencyMhz()) + " MHz");
    serialDevice->println("flash       : " + String((uint32_t)ESP.getFlashChipSize()) + " bytes");
    serialDevice->println("sdk         : " + String(ESP.getSdkVersion()));
    serialDevice->println("heap free   : " + String((uint32_t)ESP.getFreeHeap()) + " / " + String((uint32_t)ESP.getHeapSize()));
    serialDevice->println(
        "internal    : " + String((uint32_t)heap_caps_get_free_size(MALLOC_CAP_INTERNAL)) +
        " largest=" + String((uint32_t)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL))
    );
    if (psramFound()) {
        serialDevice->println(
            "psram free  : " + String((uint32_t)ESP.getFreePsram()) + " / " + String((uint32_t)ESP.getPsramSize())
        );
    }
    serialDevice->println("reset reason: " + String((uint32_t)esp_reset_reason()));
    serialDevice->println("uptime      : " + String(millis() / 1000) + "s");
    serialDevice->println("device      : " + String(DEVICE_NAME));
    serialDevice->println("version     : " + String(vndVersion()));
    serialDevice->println("debug mode  : " + String(UsbDebug::enabled() ? "ON" : "OFF"));
    serialDevice->println("cwd         : " + UsbDebug::cwd());
    return true;
}

 // --------------------------------------------------------------------------
// mem - memory monitoring / reporting
 // --------------------------------------------------------------------------
// One place that answers "is there enough RAM for the next radio?" without a
// debugger. Internal DRAM (not PSRAM) is the scarce resource on this board.
// Wi-Fi is gated by the largest contiguous internal/DMA block alone; BLE needs
// that too, but the binding constraint is the TOTAL free internal DRAM (its
// controller/host/HCI buffers add up to ~56 KB measured, see radio_mem.h).
static uint32_t memCallback(cmd *c) {
    if (!requireDebug()) return false;

    size_t dmaFree = heap_caps_get_free_size(MALLOC_CAP_DMA);
    size_t dmaLargest = heap_caps_get_largest_free_block(MALLOC_CAP_DMA);
    size_t internalFree = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    size_t internalLargest = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);
    size_t psramFree = psramFound() ? ESP.getFreePsram() : 0;
    size_t psramLargest = psramFound() ? ESP.getMaxAllocPsram() : 0;

    serialDevice->println("heap free      : " + String((uint32_t)ESP.getFreeHeap()) + " / " + String((uint32_t)ESP.getHeapSize()));
    serialDevice->println("heap min ever  : " + String((uint32_t)ESP.getMinFreeHeap()));
    serialDevice->println("internal free  : " + String((uint32_t)internalFree) + " largest=" + String((uint32_t)internalLargest));
    serialDevice->println("dma free       : " + String((uint32_t)dmaFree) + " largest=" + String((uint32_t)dmaLargest));
    serialDevice->println("psram free     : " + String((uint32_t)psramFree) + " largest=" + String((uint32_t)psramLargest));
    serialDevice->println(
        "radio wifi ok  : " + String(radioHasMemForWifi() ? "yes" : "no") + " (needs " +
        String((uint32_t)RADIO_WIFI_MIN_DMA_BLOCK) + "B contiguous DMA)"
    );
    serialDevice->println(
        "radio ble ok   : " +
        String(
            (internalFree >= RADIO_BLE_MIN_INTERNAL_FREE && dmaLargest >= RADIO_BLE_MIN_DMA_BLOCK) ? "yes" : "no"
        ) +
        " (guard for a NEW bring-up: needs " + String((uint32_t)(RADIO_BLE_MIN_INTERNAL_FREE / 1024)) +
        "KB free internal + " + String((uint32_t)(RADIO_BLE_MIN_DMA_BLOCK / 1024)) +
        "KB contiguous DMA, releases WiFi if short; SKIPPED when the stack is already up, so 'no' here is normal "
        "while BLE is running)"
    );
    return true;
}

static uint32_t protoCallback(cmd *c) {
    if (!requireDebug()) return false;
    Command cmd(c);
    String v = cmd.getArgument(0).getValue();
    v.trim();
    v.toLowerCase();
    if (v == "binary") {
        UsbDebug::setBinaryMode(true);
        return true;
    }
    if (v == "text") {
        UsbDebug::setBinaryMode(false);
        return true;
    }
    serialDevice->println(
        "proto text   - line based CLI (default, always restored at boot)\n"
        "proto binary - framed A5 5A type len payload crc16"
    );
    return true;
}

 // --------------------------------------------------------------------------
// pcap <start [channel]|stop|status> - live 802.11 capture out of the framed port
//
 // The on-screen Packet Monitor exports a.pcap to the card once the capture is
// over. This is the same capture, streamed: while it runs, every frame leaves
// the device as a framed record (FR_PCAP_DATA) instead of being written to a
// file, so `usb_debug.py pcap -o cap.pcap` can pipe the radio straight into
// Wireshark. The data path needs the binary protocol; in text mode the verb
// still starts and stops the capture so it can be driven by hand.
 // --------------------------------------------------------------------------
static uint32_t pcapCallback(cmd *c) {
    if (!requireDebug()) return false;
    Command cmd(c);
    String action = cmd.getArgument(0).getValue();
    action.trim();
    action.toLowerCase();

    if (action == "start") {
        String chs = cmd.getArgument(1).getValue();
        chs.trim();
        int ch = chs.length() ? chs.toInt() : 0;
        if (ch < 0 || ch > 14) {
            serialDevice->println("pcap: channel must be 1-14");
            return false;
        }
        if (!pktPcapStart((uint8_t)ch)) {
            serialDevice->println("pcap: WiFi bring-up failed (see the [PktMon] line above)");
            return false;
        }
        serialDevice->println("pcap: capturing on channel " + String(ch ? ch : 1) + ", snap " + String(PKT_PCAP_SNAP) + " B");
        serialDevice->println("pcap: records go out as frames - host: usb_debug.py pcap -o cap.pcap");
        return true;
    }
    if (action == "stop") {
        uint32_t seen = pktPcapSeen();
        pktPcapStop();
        serialDevice->println("pcap: stopped, " + String(seen) + " frame(s) captured");
        return true;
    }
    serialDevice->println(
        String("pcap: ") + (pktPcapStreaming() ? "ON" : "OFF") + ", seen=" + String(pktPcapSeen()) + "\n" +
        "pcap start [channel] - bring WiFi up in promiscuous mode and stream frames\n" +
        "pcap stop            - stop the capture and release the driver\n" +
        "pcap status          - this line"
    );
    return true;
}

 // --------------------------------------------------------------------------
// ui - real-time device control: drive the UI and read back where you are
 // --------------------------------------------------------------------------
// This replaces the old blind loop of `nav` + `option`, whose feedback was
// unreliable: `nav` dumped the options immediately after injecting a keypress,
// i.e. before the main loop had processed it, so the readback was the screen you
// were LEAVING (which is why a host "had to restart to see where it was").
//
// `ui` injects the key, waits for the UI to settle, then prints where you
// actually are: the menu title, every option with the highlighted row marked, and
// a machine-readable `UISTATE <json>` line. Every verb lives in this Developer
// Options layer, so it is inert while the setting is off, and none of it needs a
// reboot between commands - the port is opened once and keys are pulsed live.
// Read the menu that is actually on screen, not the global `options` vector: many
 // menus (Config, WiFi, QR code, BLE,...) build a LOCAL vector that shadows the
// global, and loopOptions publishes whichever one it is rendering via
// activeMenuOptions(). Reading the global here was why `ui`/`move`/`press`
// reported a stale or empty screen.
static int uiActiveIndex() {
    std::vector<Option> &opts = activeMenuOptions();
    int i = 0;
    for (auto &opt : opts) {
        if (opt.hovered) return i;
        i++;
    }
    return -1;
}

static void printUiState() {
    std::vector<Option> &opts = activeMenuOptions();
    int active = uiActiveIndex();
    int i = 0;
    const char *kind = menuOptionType == 0 ? "main" : (menuOptionType == 1 ? "sub" : "regular");
    serialDevice->println(
        "[UI] " + menuOptionLabel + " [" + String(kind) + "] " + String((uint32_t)opts.size()) +
        " option(s), active=" + String(active)
    );
    i = 0;
    for (auto &opt : opts) {
        serialDevice->println(String("  ") + (opt.hovered ? ">" : " ") + String(i) + " - " + opt.label);
        i++;
    }
    serialDevice->println("UISTATE " + getOptionsJSON());
}

// Four scalars describe where the UI is. Comparing them is cheap and is enough
// to tell "the key was applied" from "the press was swallowed".
struct UiSnapshot {
    String label;
    size_t count;
    uint8_t type;
    int active;
};

static void snapshotUi(UiSnapshot &s) {
    s.label = menuOptionLabel;
    s.count = activeMenuOptions().size();
    s.type = menuOptionType;
    s.active = uiActiveIndex();
}

static bool sameUi(const UiSnapshot &a, const UiSnapshot &b) {
    return a.label == b.label && a.count == b.count && a.type == b.type && a.active == b.active;
}

// Wait until the screen has changed AND then held still for a moment, then
// report whether it moved at all.
//
// The old version gave the device a fixed 900 ms and broke on the FIRST change,
// which is why a scripted row count could be off by one: an entry that spends a
// second on its radio init (RF, IR) is still on the parent menu when the dump is
// taken, so the next `move` is aimed at the wrong list. Waiting for a change and
// then a quiet 250 ms covers both a fast row move and a slow page transition.
// A command that never changes anything still costs the full window - that is
// the honest signal that the press did not reach the menu.
static bool settleUi(uint32_t ms = 2600) {
    UiSnapshot first, last;
    snapshotUi(first);
    last = first;
    bool changed = false;
    uint32_t start = millis();
    uint32_t lastChange = start;
    while (millis() - start < ms) {
        vTaskDelay(pdMS_TO_TICKS(20));
        UiSnapshot now;
        snapshotUi(now);
        if (!sameUi(now, last)) {
            last = now;
            changed = true;
            lastChange = millis();
            continue;
        }
        if (changed && millis() - lastChange >= 250) break; // settled
    }
    return changed;
}

static void settleAndDump(uint32_t ms = 2600) {
    settleUi(ms);
    vTaskDelay(pdMS_TO_TICKS(60)); // let the repaint finish
    printUiState();
}

// One command must be exactly ONE keypress. The main loop consumes the flag in
// check() (clearing it), so wait for that instead of pulsing for a fixed window -
// pulsing made a single `ui down` scroll the menu two or three rows. The timeout
// only exists so a UI busy inside a blocking screen cannot hang the console, and
// the flag is cleared afterwards so no phantom press is left behind.
// Returns true when a screen consumed the press (the flag was taken), false
// when it timed out unread. injectMoveKey() needs that: the UI can act on the
// step within the wait, i.e. before its "did anything change?" baseline is
// snapped, and the retry then moved the menu a second row.
static bool injectKey(volatile bool *flag) {
    queueSyntheticPress(*flag);
    AnyKeyPress = true;
    SerialCmdPress = true;
    uint32_t start = millis();
    while (*flag && millis() - start < 250) vTaskDelay(pdMS_TO_TICKS(5));
    bool consumed = !*flag;
    // A press no screen read is dropped together with the rotary step it queued
    // on an encoder board; otherwise the next menu would consume the leftover.
    retractSyntheticPress(*flag);
    return consumed;
}

// Inject one movement key and report whether the UI actually acted on it.
//
// The input task (main.cpp, taskInputHandler) clears the press flags itself once
// they are older than ~75 ms, so a key aimed at a page that is still redrawing
// can be dropped instead of queued - the old fixed sleep then dumped the same
// screen and the next command moved from the wrong row, which is what "scripted
// move down drifts" looked like. A press that produced no change is re-sent
// once; only a menu with nothing to move to (a single row) stays inert.
static bool injectMoveKey(volatile bool *flag) {
    // Consumed: the key reached the screen, so never resend it - the change was
    // already made before settleUi() took its baseline (measured as a two-row
    // jump from one `move prev` about one run in three).
    if (injectKey(flag)) {
        settleUi();
        return true;
    }
    if (settleUi()) return true;
    injectKey(flag);
    return settleUi();
}

 // -- live screen watcher ---------------------------------------------------
// `ui watch on` makes the firmware push the screen to the console whenever it
// changes, so a host gets instant feedback while the menus are driven by the
// device's own buttons or by `ui` - no polling, no reboot. Driven from
// UsbDebug::loop() (the 10 ms serial pump), so it needs no task of its own.
static bool s_uiWatch = false;
static uint32_t s_uiWatchTick = 0;
static String s_uiWatchLabel;
static uint8_t s_uiWatchType = 0xFF;
static size_t s_uiWatchCount = (size_t)-1;
static int s_uiWatchActive = -2;

// Cheap by design: four scalar comparisons per tick, no allocation, and the
// (relatively expensive) screen dump only when something actually changed. Four
// fields are enough to notice navigation - a different menu (title/type), a
// changed row count, or a moved highlight.
void debugUiWatchOff() { s_uiWatch = false; }

void debugPollUiWatch() {
    // Hard gate: never emit while the setting is off, even if the watcher was
    // left armed by a console that has since been disabled.
    if (!UsbDebug::enabled()) {
        s_uiWatch = false;
        return;
    }
    if (!s_uiWatch) return;
    uint32_t now = millis();
    if (now - s_uiWatchTick < 120) return; // ~8 checks/second at most
    s_uiWatchTick = now;
    size_t count = activeMenuOptions().size();
    int active = uiActiveIndex();
    if (menuOptionLabel == s_uiWatchLabel && menuOptionType == s_uiWatchType && count == s_uiWatchCount &&
        active == s_uiWatchActive)
        return;
    s_uiWatchLabel = menuOptionLabel;
    s_uiWatchType = menuOptionType;
    s_uiWatchCount = count;
    s_uiWatchActive = active;
    printUiState();
}

static uint32_t uiCallback(cmd *c) {
    if (!requireDebug()) return false;
    Command cmd(c);
    String action = cmd.getArgument(0).getValue();
    String value = cmd.getArgument(1).getValue();
    action.trim();
    action.toLowerCase();
    value.trim();

    // `ui key <name>` is the explicit form of the plain shortcuts.
    if (action == "key" && value.length() > 0) {
        action = value;
        action.toLowerCase();
        value = "";
    }

    if (action == "watch") {
        value.toLowerCase();
        if (value == "off" || value == "0" || value == "false") {
            s_uiWatch = false;
            serialDevice->println("[UIW] watcher off");
            return true;
        }
        if (value == "on" || value == "1" || value == "true") {
            s_uiWatch = true;
            s_uiWatchTick = 0;
            s_uiWatchCount = (size_t)-1; // force one immediate dump
            debugPollUiWatch();
            serialDevice->println("[UIW] watcher on - every screen change is printed");
            return true;
        }
        serialDevice->println(String("[UIW] watcher ") + (s_uiWatch ? "ON" : "OFF") + " (ui watch on|off)");
        printUiState();
        return true;
    }

    if (action.length() == 0 || action == "dump" || action == "where" || action == "show") {
        printUiState();
        return true;
    }
    if (action == "help") {
        serialDevice->println(
            "ui                     - show the current screen (menu + options + active index)\n"
            "ui up|down|left|right  - move the highlight, then show the new screen\n"
            "ui select|enter|ok     - press SELECT, then show the new screen\n"
            "ui back|esc            - press BACK, then show the new screen\n"
            "ui prev|next           - encoder-style left|right, then show the screen\n"
            "ui nextpage|prevpage   - page up/down, then show the new screen\n"
            "ui key <name>          - explicit form of the shortcuts above\n"
            "ui select <n>          - pick row n directly, then show the new screen\n"
            "ui watch on|off        - stream the screen every time it changes (live)"
        );
        return true;
    }

    // Direct row selection: `option <n>` without the stale label.
    if (action == "select" && value.length() > 0) {
        int opt = value.toInt();
        if (opt < 0 || opt >= (int)activeMenuOptions().size()) {
            serialDevice->println("ui: no option " + value + " on this screen");
            printUiState();
            return false;
        }
        forceMenuOption = opt;
        settleAndDump();
        return true;
    }

    volatile bool *flag = nullptr;
    if (action == "up") flag = &UpPress;
    else if (action == "down") flag = &DownPress;
    else if (action == "left" || action == "prev") flag = &PrevPress;
    else if (action == "right" || action == "next") flag = &NextPress;
    else if (action == "select" || action == "sel" || action == "enter" || action == "ok") flag = &SelPress;
    else if (action == "back" || action == "esc") flag = &EscPress;
    else if (action == "nextpage") flag = &NextPagePress;
    else if (action == "prevpage") flag = &PrevPagePress;

    if (flag == nullptr) {
        serialDevice->println("ui: unknown action '" + action + "' - try 'ui help'");
        return false;
    }

    // Movement keys get the retry-on-no-change path (a page that is still
    // opening would otherwise swallow the press); selection and BACK do not,
    // because re-sending a selection could run a row twice.
    const bool isMove = (action == "up" || action == "down" || action == "left" || action == "right" ||
                         action == "prev" || action == "next" || action == "nextpage" ||
                         action == "prevpage");
    if (isMove) {
        injectMoveKey(flag);
        vTaskDelay(pdMS_TO_TICKS(60));
        printUiState();
    } else {
        injectKey(flag);
        settleAndDump();
    }
    return true;
}

 // --------------------------------------------------------------------------
// move <direction> / press <key>
 // --------------------------------------------------------------------------
// The simple, human-and-AI friendly face of `ui`. `move up` changes the
// highlight, `press ok` commits it, and each command prints where the UI is now
// (menu title + every option with the highlighted row marked) so a serial
// terminal always sees immediate feedback instead of a stale screen.
static volatile bool *uiKeyFlagFor(const String &name) {
    if (name == "up") return &UpPress;
    if (name == "down") return &DownPress;
    if (name == "left" || name == "prev") return &PrevPress;
    if (name == "right" || name == "next") return &NextPress;
    if (name == "nextpage" || name == "pagedown") return &NextPagePress;
    if (name == "prevpage" || name == "pageup") return &PrevPagePress;
    if (name == "ok" || name == "select" || name == "sel" || name == "enter" || name == "confirm")
        return &SelPress;
    if (name == "back" || name == "esc" || name == "cancel") return &EscPress;
    return nullptr;
}

static uint32_t moveCallback(cmd *c) {
    if (!requireDebug()) return false;
    Command cmd(c);
    String dir = cmd.getArgument(0).getValue();
    dir.trim();
    dir.toLowerCase();
    volatile bool *flag = uiKeyFlagFor(dir);
    // `move` must not be used to commit; that is `press`.
    if (flag == &SelPress || flag == &EscPress) flag = nullptr;
    if (flag == nullptr) {
        serialDevice->println("move: usage move up|down|left|right|prev|next|nextpage|prevpage");
        return false;
    }
    // The retry inside injectMoveKey() is what keeps a scripted row count exact
    // when the previous command just opened a page that is still initialising.
    injectMoveKey(flag);
    vTaskDelay(pdMS_TO_TICKS(60));
    printUiState();
    return true;
}

static uint32_t pressCallback(cmd *c) {
    if (!requireDebug()) return false;
    Command cmd(c);
    String key = cmd.getArgument(0).getValue();
    key.trim();
    key.toLowerCase();
    if (key.length() == 0) key = "ok"; // `press` on its own means OK
    volatile bool *flag = uiKeyFlagFor(key);
    if (flag == nullptr) {
        serialDevice->println("press: usage press ok|back|up|down|left|right");
        return false;
    }
    injectKey(flag);
    settleAndDump();
    return true;
}

 // --------------------------------------------------------------------------
 // file <read|write|list|delete|stat>...
 // --------------------------------------------------------------------------
// A small, predictable file API for a serial terminal: paths resolve against the
// debug working directory, relative names are accepted, and every operation says
// what it did. It wraps the same filesystem helpers the stock commands use.
static uint32_t fileCallback(cmd *c) {
    if (!requireDebug()) return false;
    Command cmd(c);
    String action = cmd.getArgument(0).getValue();
    String path = cmd.getArgument(1).getValue();
    action.trim();
    action.toLowerCase();
    path.trim();

    if (action == "read" || action == "cat") {
        if (path.length() == 0) {
            serialDevice->println("usage: file read <filename>");
            return false;
        }
        FS *fs = nullptr;
        if (!getFsStorage(fs)) {
            serialDevice->println("file: no filesystem available");
            return false;
        }
        path = UsbDebug::resolve(path);
        if (!fs->exists(path)) {
            serialDevice->println("file: not found: " + path);
            return false;
        }
        serialDevice->println(readSmallFile(*fs, path));
        return true;
    }

    if (action == "write") {
        if (path.length() == 0) {
            serialDevice->println("usage: file write <filename> <data>");
            return false;
        }
        // Re-join everything after the path, so the data may contain spaces.
        String data;
        int n = cmd.countArgs();
        for (int i = 2; i < n; i++) {
            if (data.length()) data += " ";
            data += cmd.getArgument(i).getValue();
        }
        FS *fs = nullptr;
        if (!getFsStorage(fs)) {
            serialDevice->println("file: no filesystem available");
            return false;
        }
        path = UsbDebug::resolve(path);
        File f = fs->open(path, FILE_WRITE, true);
        if (!f) {
            serialDevice->println("file: cannot open for writing: " + path);
            return false;
        }
        size_t written = f.write((const uint8_t *)data.c_str(), data.length());
        f.close();
        serialDevice->println("file: wrote " + String((uint32_t)written) + " bytes to " + path);
        return true;
    }

    // Append exists because `file write` replaces the whole file: a payload too
    // long for one console line (the 4 KB HTTPS test page) has to be pushed in
    // pieces, and SimpleCLI splits the data on spaces, so each piece has to be
    // re-joined with the same single spaces.
    if (action == "append" || action == "add") {
        if (path.length() == 0) {
            serialDevice->println("usage: file append <filename> <data>");
            return false;
        }
        String data;
        int n = cmd.countArgs();
        for (int i = 2; i < n; i++) {
            if (data.length()) data += " ";
            data += cmd.getArgument(i).getValue();
        }
        FS *fs = nullptr;
        if (!getFsStorage(fs)) {
            serialDevice->println("file: no filesystem available");
            return false;
        }
        path = UsbDebug::resolve(path);
        File f = fs->open(path, FILE_APPEND, true);
        if (!f) {
            serialDevice->println("file: cannot open for appending: " + path);
            return false;
        }
        size_t written = f.write((const uint8_t *)data.c_str(), data.length());
        size_t total = f.size();
        f.close();
        serialDevice->println(
            "file: appended " + String((uint32_t)written) + " bytes to " + path + " (size=" + String((uint32_t)total) +
            ")"
        );
        return true;
    }

    // Binary-safe write for payloads: `file hwrite <path> <hex>` replaces,
    // `file happend <path> <hex>` appends. The plain `file write` takes its data
    // as consola arguments, and a 4 KB page is far past the five-argument limit;
    // one hex string is a single argument and round-trips any bytes.
    if (action == "hwrite" || action == "happend") {
        if (path.length() == 0) {
            serialDevice->println("usage: file " + action + " <filename> <hex>");
            return false;
        }
        String hex = cmd.getArgument(2).getValue();
        hex.trim();
        if (hex.length() == 0 || (hex.length() % 2) != 0) {
            serialDevice->println("file: hex data must be an even number of digits");
            return false;
        }
        size_t n = hex.length() / 2;
        uint8_t *buf = (uint8_t *)malloc(n);
        if (buf == nullptr) {
            serialDevice->println("file: out of memory for " + String((uint32_t)n) + " bytes");
            return false;
        }
        bool ok = true;
        for (size_t i = 0; i < n && ok; i++) {
            auto nibble = [](char c) -> int {
                if (c >= '0' && c <= '9') return c - '0';
                if (c >= 'a' && c <= 'f') return c - 'a' + 10;
                if (c >= 'A' && c <= 'F') return c - 'A' + 10;
                return -1;
            };
            int hi = nibble(hex[i * 2]), lo = nibble(hex[i * 2 + 1]);
            if (hi < 0 || lo < 0) ok = false;
            else buf[i] = (uint8_t)((hi << 4) | lo);
        }
        if (!ok) {
            free(buf);
            serialDevice->println("file: bad hex digit");
            return false;
        }
        FS *fs = nullptr;
        if (!getFsStorage(fs)) {
            free(buf);
            serialDevice->println("file: no filesystem available");
            return false;
        }
        path = UsbDebug::resolve(path);
        File f = fs->open(path, action == "hwrite" ? FILE_WRITE : FILE_APPEND, true);
        if (!f) {
            free(buf);
            serialDevice->println("file: cannot open for writing: " + path);
            return false;
        }
        size_t written = f.write(buf, n);
        size_t total = f.size();
        f.close();
        free(buf);
        serialDevice->println(
            "file: " + action + " " + String((uint32_t)written) + " bytes to " + path + " (size=" +
            String((uint32_t)total) + ")"
        );
        return true;
    }

    if (action == "list" || action == "ls") {
        FS *fs = nullptr;
        if (!getFsStorage(fs)) {
            serialDevice->println("file: no filesystem available");
            return false;
        }
        if (path.length() == 0) path = UsbDebug::cwd();
        path = UsbDebug::resolve(path);
        if (!fs->exists(path)) {
            serialDevice->println("file: not found: " + path);
            return false;
        }
        File dir = fs->open(path);
        if (!dir) {
            serialDevice->println("file: cannot open: " + path);
            return false;
        }
        int count = 0;
        while (true) {
            bool isDir = false;
            String full = dir.getNextFileName(&isDir);
            if (full.length() == 0) break;
            String name = full.substring(full.lastIndexOf('/') + 1);
            serialDevice->println(String("  ") + name + (isDir ? "/" : "") );
            count++;
        }
        dir.close();
        serialDevice->println("file: " + String(count) + " entries in " + path);
        return true;
    }

    if (action == "delete" || action == "remove" || action == "rm") {
        if (path.length() == 0) {
            serialDevice->println("usage: file delete <filename>");
            return false;
        }
        FS *fs = nullptr;
        if (!getFsStorage(fs)) return false;
        path = UsbDebug::resolve(path);
        if (!fs->exists(path)) {
            serialDevice->println("file: not found: " + path);
            return false;
        }
        serialDevice->println(fs->remove(path) ? "file: deleted " + path : "file: delete failed: " + path);
        return true;
    }

    if (action == "stat") {
        if (path.length() == 0) {
            serialDevice->println("usage: file stat <filename>");
            return false;
        }
        FS *fs = nullptr;
        if (!getFsStorage(fs)) return false;
        path = UsbDebug::resolve(path);
        File f = fs->open(path);
        if (!f) {
            serialDevice->println("file: not found: " + path);
            return false;
        }
        serialDevice->println(
            "file: " + path + " size=" + String((uint32_t)f.size()) + (f.isDirectory() ? " dir" : "")
        );
        f.close();
        return true;
    }

    serialDevice->println("file: usage file read|write|list|delete|stat <filename> [data]");
    return false;
}

 // --------------------------------------------------------------------------
// livepatch <apply|reload|list|status>
 // --------------------------------------------------------------------------
// This board has a single factory app partition, so a running firmware image
// cannot be patched from RAM. What CAN be changed live is the JavaScript layer,
// which is what scripts and modules are. `livepatch apply` writes a module under
// /BruceJS/livepatch/<module>.js and reloads it immediately, `reload` re-runs an
// already stored module, `list` shows them and `status` reports the last one.
#define LIVEPATCH_DIR "/BruceJS/livepatch"
static String s_livepatchLast;

static String livepatchPath(const String &module) {
    String name = module;
    if (!name.endsWith(".js")) name += ".js";
    return String(LIVEPATCH_DIR) + "/" + name;
}

static uint32_t livepatchCallback(cmd *c) {
    if (!requireDebug()) return false;
    Command cmd(c);
    String action = cmd.getArgument(0).getValue();
    String module = cmd.getArgument(1).getValue();
    action.trim();
    action.toLowerCase();
    module.trim();

    if (action == "apply") {
        if (module.length() == 0) {
            serialDevice->println("usage: livepatch apply <module> <code>");
            return false;
        }
        // Re-join the code so it may contain spaces.
        String code;
        int n = cmd.countArgs();
        for (int i = 2; i < n; i++) {
            if (code.length()) code += " ";
            code += cmd.getArgument(i).getValue();
        }
        FS *fs = nullptr;
        if (!getFsStorage(fs)) {
            serialDevice->println("livepatch: no filesystem available");
            return false;
        }
        if (!fs->exists(LIVEPATCH_DIR)) fs->mkdir(LIVEPATCH_DIR);
        String path = livepatchPath(module);
        File f = fs->open(path, FILE_WRITE, true);
        if (!f) {
            serialDevice->println("livepatch: cannot write " + path);
            return false;
        }
        size_t written = f.write((const uint8_t *)code.c_str(), code.length());
        f.close();
        s_livepatchLast = module;
        serialDevice->println("livepatch: applied '" + module + "' (" + String((uint32_t)written) + " bytes)");
#if !defined(LITE_VERSION) && !defined(DISABLE_INTERPRETER)
        run_bjs_script_headless(*fs, path);
        serialDevice->println("livepatch: '" + module + "' reloaded");
#endif
        return true;
    }

    if (action == "reload") {
        if (module.length() == 0) module = s_livepatchLast;
        if (module.length() == 0) {
            serialDevice->println("usage: livepatch reload <module>");
            return false;
        }
        FS *fs = nullptr;
        if (!getFsStorage(fs)) return false;
        String path = livepatchPath(module);
        if (!fs->exists(path)) {
            serialDevice->println("livepatch: no such module '" + module + "' (" + path + ")");
            return false;
        }
        s_livepatchLast = module;
#if !defined(LITE_VERSION) && !defined(DISABLE_INTERPRETER)
        run_bjs_script_headless(*fs, path);
        serialDevice->println("livepatch: '" + module + "' reloaded");
#else
        serialDevice->println("livepatch: interpreter unavailable");
#endif
        return true;
    }

    if (action == "list") {
        FS *fs = nullptr;
        if (!getFsStorage(fs)) return false;
        if (!fs->exists(LIVEPATCH_DIR)) {
            serialDevice->println("livepatch: no patches (run 'livepatch apply <module> <code>')");
            return true;
        }
        File dir = fs->open(LIVEPATCH_DIR);
        int count = 0;
        while (true) {
            bool isDir = false;
            String full = dir.getNextFileName(&isDir);
            if (full.length() == 0) break;
            serialDevice->println("  " + full.substring(full.lastIndexOf('/') + 1));
            count++;
        }
        dir.close();
        serialDevice->println("livepatch: " + String(count) + " patch(es)");
        return true;
    }

    // status (default)
    serialDevice->println("livepatch: dir=" + String(LIVEPATCH_DIR));
    serialDevice->println(
        "  last module : " + (s_livepatchLast.length() ? s_livepatchLast : String("(none this session)"))
    );
    serialDevice->println("  interpreter : " + String(interpreter_state > 0 ? "running" : "idle"));
    serialDevice->println("  note        : live firmware patching is impossible on this board (single factory");
    serialDevice->println("                partition); livepatch changes the JavaScript layer only.");
    return true;
}

 // --------------------------------------------------------------------------
// liveboot <enable|disable|status>
 // --------------------------------------------------------------------------
// Reuses Bruce's existing startup-app mechanism rather than adding a second boot
// path: enabling liveboot selects the "JS Interpreter" startup app and points it
// at the script, so the same code that already runs app-at-boot runs this.
static uint32_t livebootCallback(cmd *c) {
    if (!requireDebug()) return false;
    Command cmd(c);
    String action = cmd.getArgument(0).getValue();
    String script = cmd.getArgument(1).getValue();
    action.trim();
    action.toLowerCase();
    script.trim();

    if (action == "enable" || action == "on") {
        if (script.length() == 0) {
            // Reuse the configured script if there is one, so `liveboot enable`
            // alone re-arms the previous selection.
            script = bruceConfig.startupAppJSInterpreterFile;
        }
        if (script.length() == 0) {
            serialDevice->println("usage: liveboot enable <script.js>");
            return false;
        }
        if (!script.startsWith("/")) script = "/" + script;
        bruceConfig.setStartupAppJSInterpreterFile(script);
        bruceConfig.setStartupApp("JS Interpreter");
        serialDevice->println("liveboot: enabled - '" + script + "' will run at boot");
        return true;
    }

    if (action == "disable" || action == "off") {
        bruceConfig.setStartupApp("");
        serialDevice->println("liveboot: disabled");
        return true;
    }

    // status (default)
    bool enabled = bruceConfig.startupApp == "JS Interpreter" && bruceConfig.startupAppJSInterpreterFile.length() > 0;
    serialDevice->println("liveboot : " + String(enabled ? "ENABLED" : "disabled"));
    serialDevice->println("  startup app : " + (bruceConfig.startupApp.length() ? bruceConfig.startupApp : String("(none)")));
    serialDevice->println(
        "  script      : " +
        (bruceConfig.startupAppJSInterpreterFile.length() ? bruceConfig.startupAppJSInterpreterFile : String("(none)"))
    );
    return true;
}

// --------------------------------------------------------------------------
// flipper rpc <hex> - run one hex-encoded PB.Main request through the handler
// the Android app reaches over BLE, and print the reply as hex. This is the
// console half of the Flipper Link check: it exercises the app's own dispatch,
// encoding and storage answers without a phone in the loop, so a wrong status
// code or a missing field is visible here rather than as a silent "Not Found"
// on the app's screen.
// --------------------------------------------------------------------------
static uint32_t flipperCallback(cmd *c) {
    if (!requireDebug()) return false;
    Command cmd(c);
    String action = cmd.getArgument(0).getValue();
    action.trim();
    action.toLowerCase();

    if (action == "rpc") {
        String hex = cmd.getArgument(1).getValue();
        hex.trim();
        if (hex.length() == 0) {
            serialDevice->println("usage: flipper rpc <hex-encoded PB.Main request>");
            return false;
        }
        serialDevice->println("FLIPPER RPC REPLAY " + flipperRpcProbe(hex));
        return true;
    }

    serialDevice->println(
        "flipper rpc <hex> - replay one PB.Main request and print the reply\n"
        "  e.g. storage_info:  \"\" -> request  e2 01 00 (field 28, empty body)\n"
        "  the reply is the same envelope the app receives over BLE"
    );
    return true;
}

// -- selftest: walk every root page and report what each one costs ------------
// Task 4 item 4. The 2026-11-30 menu sweep (15/15 root pages, 8 APs, no crash)
// was a host script driving `ui`; this is the same walk inside the firmware, so
// a regression is one command and one log instead of a harness.
//
// For every root row: remember its label, select it by index, wait for the page
// to settle, record the title, row count, screen type and the internal/DMA free
// heap, then press BACK until the root menu is back. A page that does not return
// is one `back=FAIL` and the walk goes on; a row that runs an action without
// changing the screen (a prompt that was cancelled, a refused radio init) is
// `no-change`, not a failure. A crash is visible as the log simply stopping,
// which is why the summary line is printed even when rows had to be skipped.
static uint32_t selftestCallback(cmd *c) {
    if (!requireDebug()) return false;
    Command cmd(c);
    String mode = cmd.getArgument(0).getValue();
    mode.trim();
    mode.toLowerCase();
    const bool quick = (mode == "quick"); // shorter settle, for a repeated run
    const uint32_t settleMs = quick ? 1500 : 3000;
    const uint32_t closeMs = quick ? 2000 : 3000;

    // Start from the root menu: the walk is indexed by root row, so a page left
    // open by an earlier command would otherwise be walked instead.
    int guard = 0;
    while (menuOptionType != 0 && guard++ < 8) {
        injectKey(&EscPress);
        settleUi(closeMs);
    }
    if (menuOptionType != 0) {
        serialDevice->println(
            "[ST] ABORT: no root menu (screen=\"" + menuOptionLabel + "\" type=" + String(menuOptionType) + ")"
        );
        return false;
    }

    // Root is identified by label *and* type: some pages (Clock) draw
    // themselves and never touch the menu variables, so a type-only test would
    // report "still on the root menu" while the clock owns the screen.
    const String rootLabel = menuOptionLabel;
    auto atRoot = [&rootLabel]() { return menuOptionType == 0 && menuOptionLabel == rootLabel; };

    std::vector<String> labels;
    for (auto &opt : activeMenuOptions()) labels.push_back(opt.label);
    const size_t rows = labels.size();
    const size_t internalStart = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    const size_t dmaStart = heap_caps_get_free_size(MALLOC_CAP_DMA);
    serialDevice->println(
        "[ST] start root=\"" + rootLabel + "\" rows=" + String((uint32_t)rows) +
        " internal=" + String((uint32_t)internalStart) + " dma=" + String((uint32_t)dmaStart) +
        (quick ? " mode=quick" : "")
    );

    size_t opened = 0, nochange = 0, fails = 0;
    for (size_t i = 0; i < rows; i++) {
        const String rowLabel = labels[i];
        forceMenuOption = (int)i;
        const bool moved = settleUi(settleMs + 3000);
        vTaskDelay(pdMS_TO_TICKS(120)); // let the first repaint and any init log land
        const String title = menuOptionLabel;
        const size_t count = activeMenuOptions().size();
        const uint8_t type = menuOptionType;
        const bool published = !(type == 0 && title == rootLabel);
        const size_t internal = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
        const size_t dma = heap_caps_get_free_size(MALLOC_CAP_DMA);

        // Always press BACK, even when the menu variables did not move. A page
        // that publishes nothing (Clock) is indistinguishable from an action
        // row by those variables alone, and leaving it open made the next two
        // rows measure the clock instead of themselves - a false PASS, seen on
        // this board. BACK at the root menu is a no-op (measured), so doing it
        // unconditionally is safe.
        injectKey(&EscPress);
        settleUi(closeMs);
        bool backOk = atRoot();
        int backs = 0;
        while (!backOk && backs++ < 4) { // a submenu with a dialog on top needs two
            injectKey(&EscPress);
            settleUi(closeMs);
            backOk = atRoot();
        }
        if (!backOk) fails++;
        else if (moved) opened++;
        else nochange++;
        const int delta = (int)internal - (int)internalStart;
        serialDevice->println(
            "[ST] " + String((uint32_t)i) + " \"" + rowLabel + "\" -> \"" + title + "\" kind=" +
            String(!published ? "silent" : (type == 1 ? "sub" : "page")) + " rows=" + String((uint32_t)count) +
            " internal=" + String((uint32_t)internal) + " dma=" + String((uint32_t)dma) +
            " dmem=" + String(delta) + " back=" + (backOk ? "ok" : "FAIL")
        );
        if (!backOk) {
            // Not at the root any more, so the remaining indexes mean nothing:
            // try harder to get out, and stop the walk rather than measure the
            // wrong page over and over.
            int escape = 0;
            while (!atRoot() && escape++ < 8) {
                injectKey(&EscPress);
                settleUi(closeMs);
            }
            if (!atRoot()) {
                serialDevice->println("[ST] ABORT: stuck on \"" + menuOptionLabel + "\" - BACK does not return");
                break;
            }
        }
    }

    const size_t internalEnd = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    const size_t dmaEnd = heap_caps_get_free_size(MALLOC_CAP_DMA);
    const bool pass = (fails == 0 && atRoot());
    serialDevice->println(
        "[ST] done rows=" + String((uint32_t)rows) + " opened=" + String((uint32_t)opened) +
        " nochange=" + String((uint32_t)nochange) + " fails=" + String((uint32_t)fails) +
        " internal=" + String((uint32_t)internalStart) + "->" + String((uint32_t)internalEnd) +
        " dma=" + String((uint32_t)dmaStart) + "->" + String((uint32_t)dmaEnd) +
        " RESULT: " + (pass ? "PASS" : "FAIL")
    );
    return pass;
}

void createDebugCommands(SimpleCLI *cli) {
    Command usbDebug = cli->addCommand("usbdebug,usb_dbg,dbg", usbDebugCallback);
    usbDebug.addPosArg("action", "status");
    usbDebug.addPosArg("value", "");

    Command cd = cli->addCommand("cd", cdCallback);
    cd.addPosArg("path", "/");

    cli->addCommand("pwd", pwdCallback);

    cli->addBoundlessCmd("queue,q", queueCallback);

    Command batch = cli->addCommand("batch", batchCallback);
    batch.addPosArg("action", "status");

    Command history = cli->addCommand("history,hist", historyCallback);
    history.addPosArg("limit", "");

    Command complete = cli->addCommand("complete,comp", completeCallback);
    complete.addPosArg("prefix", "");

    Command hot = cli->addCommand("hotreload,hot", hotReloadCallback);
    hot.addPosArg("action", "list");
    hot.addPosArg("path", "");

    cli->addBoundlessCmd("liveupdate,live", liveUpdateCallback);

    Command errors = cli->addCommand("errors,errs", errorsCallback);
    errors.addPosArg("action", "");

    Command log = cli->addCommand("log", logCallback);
    log.addPosArg("action", "");

    cli->addCommand("proc,tasks,ps", procCallback);
    cli->addCommand("sys,devinfo", sysCallback);
    cli->addCommand("mem,meminfo,ram", memCallback);

    Command proto = cli->addCommand("proto", protoCallback);
    proto.addPosArg("mode", "");

    Command pcap = cli->addCommand("pcap", pcapCallback);
    pcap.addPosArg("action", "status");
    pcap.addPosArg("channel", "");

    Command usbExit = cli->addCommand("usb", usbExitCallback);
    usbExit.addPosArg("action", "exit");

    Command ui = cli->addCommand("ui,screen,where,uiinfo", uiCallback);
    ui.addPosArg("action", "dump");
    ui.addPosArg("value", "");

    // Simple, human/AI friendly command set (short verbs, one clear action each).
    Command move = cli->addCommand("move", moveCallback);
    move.addPosArg("direction", "");

    Command press = cli->addCommand("press", pressCallback);
    press.addPosArg("key", "ok");

    Command file = cli->addCommand("file", fileCallback);
    file.addPosArg("action", "");
    file.addPosArg("path", "");
    file.addPosArg("data", "");
    file.addPosArg("data2", "");
    file.addPosArg("data3", "");
    file.addPosArg("data4", "");

    Command livepatch = cli->addCommand("livepatch,lpatch", livepatchCallback);
    livepatch.addPosArg("action", "status");
    livepatch.addPosArg("module", "");
    livepatch.addPosArg("code", "");
    livepatch.addPosArg("code2", "");
    livepatch.addPosArg("code3", "");
    livepatch.addPosArg("code4", "");

    Command liveboot = cli->addCommand("liveboot,lboot", livebootCallback);
    liveboot.addPosArg("action", "status");
    liveboot.addPosArg("script", "");

    Command flipper = cli->addCommand("flipper", flipperCallback);
    flipper.addPosArg("action", "");
    flipper.addPosArg("hex", "");

    Command selftest = cli->addCommand("selftest,st", selftestCallback);
    selftest.addPosArg("mode", ""); // "quick" for a shorter settle between pages
}
