#include "flipper_link.h"
#include "ble_common.h"
#include "core/dev/build_info.h"
#include "core/sd_functions.h" // storage RPCs: md5File(), setupSdCard()
#include "core/dev/flipper_font.h" // 5x7 glyphs for the streamed frame
#include "core/display.h"
#include "core/i18n.h" // menu labels in the streamed frame
#include "core/mykeyboard.h"
#include <NimBLEDevice.h>
#include <esp_heap_caps.h>
#include <nvs_flash.h>
#include <globals.h>
#include <interface.h> // getBattery()
#include <deque>
#include <freertos/semphr.h>
#include <vector>

// The Flipper BLE serial service, as used by the official mobile app and by
// flipperzero-ble: one service, four characteristics. UUIDs are Flipper's, not
// ours - that is the whole point, the app discovers the service, not the name.
#define FL_SVC "8fe5b3d5-2e7f-4a98-2a48-7acc60fe0000"
#define FL_TX "19ed82ae-ed21-4c9d-4145-228e61fe0000"   // board -> client (notify)
#define FL_RX "19ed82ae-ed21-4c9d-4145-228e62fe0000"   // client -> board (write)
#define FL_FLOW "19ed82ae-ed21-4c9d-4145-228e63fe0000" // credit based flow control
#define FL_RPC "19ed82ae-ed21-4c9d-4145-228e64fe0000"  // RPC session state

// The official app (iOS and Android, same constants) does not scan by service
// UUID: FlipperScannerImpl filters every advertisement on
 // address.startsWith("80:E1:26:") || name.startsWith("Flipper")
// so a peripheral called "Vandeta" is invisible there no matter what it
// advertises. The firmware's own BLE name is "Flipper <name>" for exactly this
// reason, which is why the prefix is kept and the model name follows it.
#define FL_ADV_NAME "Flipper Vandeta"

// Flipper Zero puts the serial profile's 16-bit service id in the primary
// advertisement (serial_profile.c: Service_UUID_16 = 0x3080 | hw colour), and
// only exposes the 128-bit serial UUID after connecting. Mirroring both makes
// the board look like a Flipper to service-UUID scanners too.
#define FL_ADV_SVC16 0x3080

// The RX window the app is told it may fill, from the official firmware
// (serial_service.h: BLE_SVC_SERIAL_DATA_LEN_MAX). Sent big-endian on 0x2A63.
#define FL_RX_BUFFER_SIZE 486

static NimBLEServer *flServer = nullptr;
static NimBLECharacteristic *flTx = nullptr;
static NimBLECharacteristic *flFlow = nullptr;
static NimBLECharacteristic *flRpc = nullptr;
static bool flConnected = false;
// Battery pipes outlive a page visit: a remote session keeps the server up in
// the background and the page is only re-opened to look at it or stop it.
static NimBLECharacteristic *flBatLevel = nullptr;
static NimBLECharacteristic *flBatState = nullptr;
static uint16_t flMtu = 23;
static std::vector<uint8_t> flRxBuf;
// Bytes the client wrote, waiting for the worker to parse them. onWrite used to
// run the whole RPC handler itself - directory listings with md5 and 8 KB file
// reads - inside the NimBLE host task. The host task was then busy for hundreds
// of milliseconds, could neither answer ATT nor allocate, and the console
// reported BLE_INIT "Malloc failed" while the app stayed at "Syncing 1%".
// onWrite now only copies the bytes; flScreenTask drains them.
static std::vector<uint8_t> flRxPending;
static SemaphoreHandle_t flRxLock = nullptr;
static uint32_t flRxWrites = 0;    // stats, printed by the worker once a second
static uint32_t flRxBytesIn = 0;
static uint32_t flRxDropped = 0;
static uint32_t flRxStatsMs = 0;
static uint32_t flLastRpcLogMs = 0;
static uint32_t flHeapLogMs = 0;

 // --- protobuf wire helpers -------------------------------------------------
// Hand-rolled on purpose: the firmware already answers CASTv2 and WLED without
// a protobuf runtime (see cast_js.cpp), and pulling in nanopb for three
// messages would cost more flash than this file.

static void pbVarint(std::vector<uint8_t> &out, uint64_t v) {
    while (v >= 0x80) {
        out.push_back((uint8_t)(v | 0x80));
        v >>= 7;
    }
    out.push_back((uint8_t)v);
}

static void pbTag(std::vector<uint8_t> &out, uint32_t field, uint32_t wire) {
    pbVarint(out, ((uint64_t)field << 3) | wire);
}

static void pbBytes(std::vector<uint8_t> &out, uint32_t field, const uint8_t *data, size_t len) {
    pbTag(out, field, 2);
    pbVarint(out, len);
    out.insert(out.end(), data, data + len);
}

static void pbString(std::vector<uint8_t> &out, uint32_t field, const String &s) {
    pbBytes(out, field, (const uint8_t *)s.c_str(), s.length());
}

static bool pbReadVarint(const uint8_t *d, size_t n, size_t &i, uint64_t &v);

/// Find a length-delimited field and hand back its bytes (no copy).
static bool pbFieldBytes(const uint8_t *d, size_t n, uint32_t want, const uint8_t *&out, size_t &outLen) {
    size_t i = 0;
    while (i < n) {
        uint64_t tag;
        if (!pbReadVarint(d, n, i, tag)) return false;
        uint32_t field = tag >> 3, wire = tag & 7;
        if (wire == 0) {
            uint64_t v;
            if (!pbReadVarint(d, n, i, v)) return false;
        } else if (wire == 2) {
            uint64_t len;
            if (!pbReadVarint(d, n, i, len)) return false;
            if (i + len > n) return false;
            if (field == want) {
                out = d + i;
                outLen = (size_t)len;
                return true;
            }
            i += (size_t)len;
        } else if (wire == 5) {
            i += 4;
        } else if (wire == 1) {
            i += 8;
        } else return false;
    }
    return false;
}

/// A UTF-8 string field, length-bounded (a wire string is not NUL-terminated).
static String pbFieldString(const uint8_t *d, size_t n, uint32_t want) {
    const uint8_t *b = nullptr;
    size_t l = 0;
    if (!pbFieldBytes(d, n, want, b, l)) return String();
    String s;
    s.reserve(l);
    for (size_t k = 0; k < l; k++) s += (char)b[k];
    return s;
}

static bool pbReadVarint(const uint8_t *d, size_t n, size_t &i, uint64_t &v) {
    v = 0;
    int shift = 0;
    while (i < n && shift <= 63) {
        uint8_t b = d[i++];
        v |= (uint64_t)(b & 0x7f) << shift;
        if (!(b & 0x80)) return true;
        shift += 7;
    }
    return false;
}

 // --- RPC ------------------------------------------------------------------
// PB.Main field ids from flipperzero-protobuf/flipper.proto:
 // 1 command_id, 2 command_status, 3 has_next,
 // 5 ping_request / 6 ping_response, 32 device_info_request /
 // 33 device_info_response, 39 protobuf_version_request / 40 response.
enum : uint32_t {
    FL_PING_REQ = 5,
    FL_PING_RES = 6,
    FL_DEVINFO_REQ = 32,
    FL_DEVINFO_RES = 33,
    FL_PBVER_REQ = 39,
    FL_PBVER_RES = 40,
    FL_EMPTY = 4,
    // GUI / remote control. The app's Remote screen streams the panel and sends
    // the D-pad as gui_send_input_event_request; without an answer the app
    // shows the link as unusable and never delivers a key.
    FL_GUI_START_STREAM = 20,
    FL_GUI_STOP_STREAM = 21,
    FL_GUI_INPUT_REQ = 23,
    FL_GUI_START_VIRTUAL = 26,
    FL_GUI_STOP_VIRTUAL = 27,
    FL_APP_BUTTON_PRESS = 49,
    FL_APP_BUTTON_RELEASE = 50,
    FL_APP_BUTTON_PRESS_RELEASE = 75,
    FL_STOP_SESSION = 19,
    // Storage / property / clock. These are the kinds the app's session opens
    // with (7, 9, 14, 28, 37, 59, 61 as measured on the 1.5 image): without
    // them the device card reads "No SD card" and Remote Control reads "Not
    // Found". Field ids from flipperzero-protobuf/flipper.proto.
    FL_STORAGE_LIST_REQ = 7,
    FL_STORAGE_LIST_RES = 8,
    FL_STORAGE_READ_REQ = 9,
    FL_STORAGE_READ_RES = 10,
    FL_STORAGE_MD5_REQ = 14,
    FL_STORAGE_MD5_RES = 15,
    FL_STORAGE_STAT_REQ = 24,
    FL_STORAGE_STAT_RES = 25,
    FL_STORAGE_INFO_REQ = 28,
    FL_STORAGE_INFO_RES = 29,
    FL_SYS_SET_DATETIME_REQ = 37,
    FL_STORAGE_TS_REQ = 59,
    FL_STORAGE_TS_RES = 60,
    FL_PROPERTY_GET_REQ = 61,
    FL_PROPERTY_GET_RES = 62,
};

// A D-pad key that arrived while the Flipper Link page owned the screen. The
// page hands it to the firmware menu on its way out; 0xFF means "none".
static volatile uint8_t flPendingKey = 0xFF;
// True while the BLE server stays up in the background so the app's remote can
// drive the normal firmware menus. The link page is not on screen any more.
static bool flRemoteMode = false;

// The app's Remote screen stays on its loading spinner until a
// gui_screen_frame arrives; only then does it enable the D-pad. Frames are
// rendered from the live menu state (title + rows + selection) at 128x64 1bpp,
// the format the app decodes, and sent only when that state changes.
static volatile bool flStreaming = false;
// A frame is dozens of notifies at a small MTU, so the 700 ms screen tick can
// issue the next frame while the previous one is still retrying. Without this
// guard one ENOMEM turns into a permanent notify storm.
static volatile bool flFrameSending = false;
// A client that never subscribes to the frame pipe (iOS) is streamed anyway
// 1.5 s after connect; Android starts on its own subscribe.
static uint32_t flStreamDeadlineMs = 0;
// CCCD state per notify pipe. This NimBLE build has no getSubscribedCount(),
// and notifying a pipe nobody listens to only produces "failed to send value".
static volatile bool flFrameWanted = false;
static volatile bool flTxSubscribed = false;
static volatile uint8_t flTxSubMode = 0; // CCCD bits: 0x01 notify, 0x02 indicate
static volatile bool flFlowSubscribed = false;
static volatile bool flRpcSubscribed = false;
// Serial session state on 0x2A64. The client writes 0 to close a session and 1
// to open one; a publish must not undo that write, or the periodic status would
// tell an app that just closed the serial session that RPC is active again.
static volatile bool flRpcSessionOpen = true;
static TaskHandle_t flScreenTaskHandle = nullptr;
static uint32_t flLastFrameHash = 0;
static uint32_t flLastFrameMs = 0;
// Send the next frame even if it is byte-identical to the last one. Set when a
// session starts or a pipe is subscribed: iOS opens its Remote screen on the same
// menu the previous session ended on, and the identical-frame test then swallowed
// the first frame it was waiting for, so the screen sat on its spinner.
static volatile bool flFrameForce = false;
// The link a frame send can drop when it cannot be delivered whole.
static uint16_t flConnHandle = 0xFFFF;
// No frames until this timestamp: the stack is busy finishing a pairing, and a
// frame started into that window loses a chunk and has to be thrown away.
static volatile uint32_t flFrameHoldUntil = 0;
// Console line for the small-MTU skip is printed once per session.
static bool flSmallMtuLogged = false;
static uint8_t flFrame[1024];

// Flipper InputKey: UP=0 DOWN=1 RIGHT=2 LEFT=3 OK=4 BACK=5.
// UP/DOWN are the menu's Prev/Next (the encoder axis), OK is SELECT, BACK is
// ESC, and LEFT/RIGHT page the long lists - the same flags `nav` injects.
static void flInjectKey(uint32_t key) {
    volatile bool *flag = &SelPress;
    switch (key) {
        case 0: flag = &PrevPress; break;
        case 1: flag = &NextPress; break;
        case 2: flag = &NextPagePress; break;
        case 3: flag = &PrevPagePress; break;
        case 4: flag = &SelPress; break;
        case 5: flag = &EscPress; break;
        default: return;
    }
    // A flag still set means the previous event was never consumed; dropping it
    // here is what keeps a quick double tap from becoming one move.
    if (*flag) *flag = false;
    AnyKeyPress = true;
    *flag = true;
}

/// Parse a gui_send_input_event_request (key = field 1, type = field 2).
static void flHandleInputEvent(const uint8_t *d, size_t n) {
    size_t i = 0;
    uint32_t key = 4; // OK if the app omits the field
    uint32_t type = 2;
    while (i < n) {
        uint64_t tag;
        if (!pbReadVarint(d, n, i, tag)) return;
        uint32_t field = tag >> 3, wire = tag & 7;
        if (wire == 0) {
            uint64_t v;
            if (!pbReadVarint(d, n, i, v)) return;
            if (field == 1) key = (uint32_t)v;
            else if (field == 2) type = (uint32_t)v;
        } else if (wire == 2) {
            uint64_t len;
            if (!pbReadVarint(d, n, i, len)) return;
            i += (size_t)len;
        } else if (wire == 5) {
            i += 4;
        } else if (wire == 1) {
            i += 8;
        } else {
            return;
        }
    }
    // SHORT is a tap, LONG is a hold. PRESS/RELEASE/REPEAT are the raw edges of
    // the same gesture; acting on them too would move twice per tap.
    if (type != 2 && type != 3) return;
    if (flRemoteMode) {
        flInjectKey(key);
    } else {
        flPendingKey = (uint8_t)key; // the link page will hand it over
    }
    Serial.printf("[FLIPPER] input key=%u type=%u\n", (unsigned)key, (unsigned)type);
}

// Console probe capture: `flipper rpc <hex>` runs a request through the same
// handler the app reaches over BLE and reads the reply without a phone.
static std::vector<uint8_t> *flCaptureOut = nullptr;
static bool flProbeMode = false;

// One message in flight at a time. A frame abandoned half-way leaves the app's
// protobuf reader waiting for the rest of THAT message, so the next message is
// read as its continuation - and on iOS the window is wide, because its first
// replies (the device card) arrive before the app has subscribed its pipes.
// Keep the message and its byte offset and resume on the next tick instead of
// dropping it: that is what made the card and the remote screen take ages.
static std::vector<uint8_t> flOutFrame; // framed, in flight
// Replies produced while the client has not subscribed its TX pipe. One slot
// is not enough on iOS: CoreBluetooth subscribes after discovery, by which
// time the device card's storage_info + property_get replies, the GUI ack and
// the first screen frame are all waiting. Each new message used to overwrite
// the previous one, so everything but the last was lost.
static std::deque<std::vector<uint8_t>> flOutQ;
static const size_t FL_OUT_Q_MAX = 8;
// A storage_read reply is kilobytes wide and the queue used to hold eight of
// them whatever their size: 64 KB of internal DRAM on a board with ~20 KB free,
// which is one more reason the stack's own allocations failed. Bound the
// backlog by bytes as well.
static const size_t FL_OUT_Q_MAX_BYTES = 12 * 1024;
static size_t flOutQBytes = 0;
static size_t flOutOffset = 0;
static uint8_t flOutFails = 0;
static volatile bool flOutBusy = false;
static const uint8_t FL_OUT_MAX_FAILS = 10;

static void flFlushOut();
static void flDrainRx();

static void flSend(const std::vector<uint8_t> &main) {
    if (flCaptureOut) {
        *flCaptureOut = main;
        return;
    }
    std::vector<uint8_t> frame;
    pbVarint(frame, main.size()); // every BLE frame is length-delimited
    frame.insert(frame.end(), main.begin(), main.end());
    // Never replace a message that has already begun: it waits behind the
    // in-flight one and goes out when that finishes. Only a full backlog drops.
    if (flOutFrame.empty()) flOutFrame = frame;
    else if (flOutQ.size() < FL_OUT_Q_MAX && flOutQBytes + frame.size() <= FL_OUT_Q_MAX_BYTES) {
        flOutQBytes += frame.size();
        flOutQ.push_back(frame);
    }
    // No flush here: this runs in the NimBLE host task for RPC writes and
    // subscriptions. flScreenTask owns the TX pipe.
}

static void flFlushOut() {
    if (flCaptureOut || flOutBusy || flOutFrame.empty()) return;
    // No pipe, no link: keep it and send it when the app subscribes. notify()
    // before the CCCD write is silently dropped by the stack, which is exactly
    // the reply the app was already waiting for.
    if (!flTx || !flConnected || !flTxSubscribed) return;
    flOutBusy = true;
    // A notification carries at most MTU-3 bytes. device_info alone is ~300
    // bytes, so one notify() would silently truncate it and the app would keep
    // waiting for the rest of the message.
    size_t chunk = flMtu > 3 ? (size_t)(flMtu - 3) : 20;
    // A small MTU turns one frame into dozens of notifies and NimBLE's ACL pool
    // is ~12 buffers deep: a 20 ms retry budget is shorter than one connection
    // interval, so a full pool never drains in time and the frame is abandoned
    // at 240/1035 (rc=6, BLE_HS_ENOMEM). Scale the budget to the MTU and give
    // the pool a gap to drain between chunks. The budget is 80 tries at a large
    // MTU too: measured on the phone, the fourth chunk of a 1035 B frame fails
    // right after the bond completes (mtu=247, notify failed at 732/1035) with
    // 20 tries, while the pool drains within ~40 ms.
    uint8_t tries = flMtu < 100 ? 120 : 80;
    while (flOutOffset < flOutFrame.size()) {
        size_t n = std::min(chunk, flOutFrame.size() - flOutOffset);
        // Official TX is an indicating pipe (serial_service.c:
        // CHAR_PROP_READ | CHAR_PROP_INDICATE). Send what the client asked
        // for in its CCCD: an indication is only queued after the previous
        // confirm, which paces the stream; notify() into an indicate-only
        // CCCD is not delivered. Both bits set prefers notify.
        bool useNotify = (flTxSubMode & 0x01) != 0;
        bool queued = false;
        for (uint8_t t = 0; t < tries && !queued; t++) {
            queued = useNotify ? flTx->notify(flOutFrame.data() + flOutOffset, n)
                               : flTx->indicate(flOutFrame.data() + flOutOffset, n);
            if (!queued) vTaskDelay(1);
        }
        if (!queued) {
            // A silent notify failure is indistinguishable from a request the
            // app never made; say it on the console. The chunk was not queued,
            // so the offset stays where it is and the next tick resumes this
            // very message - no gap in the protobuf stream, and the app never
            // reads the following message as this one's tail.
            flOutFails++;
            Serial.printf(
                "[FLIPPER] notify failed at %u/%u (mtu=%u) try=%u\n",
                (unsigned)flOutOffset,
                (unsigned)flOutFrame.size(),
                (unsigned)flMtu,
                (unsigned)flOutFails
            );
            // Ten failures on the same offset means this link cannot carry the
            // message at all. A half-written protobuf cannot be salvaged, so end
            // the session: the app reconnects and asks for the card and a frame
            // again instead of waiting for bytes that will never come.
            if (flOutFails >= FL_OUT_MAX_FAILS) {
                flOutFails = 0;
                flOutOffset = 0;
                flOutFrame.clear();
                flOutQ.clear();
                flOutQBytes = 0;
                flOutBusy = false;
                if (flServer) flServer->disconnect(flConnHandle);
                return;
            }
            flOutBusy = false;
            return;
        }
        flOutFails = 0;
        flOutOffset += n;
        // Give the ACL pool a gap at every MTU: at 247 the message is five
        // notifies back to back, which is what fills it. A 23-byte MTU turns
        // the frame into 52 notifies, so it gets a connection-interval-sized
        // gap instead of a token one - the pool cannot drain 52 chunks at 2 ms.
        vTaskDelay(pdMS_TO_TICKS(flMtu < 100 ? 25 : 2));
    }
    flOutOffset = 0;
    flOutFrame.clear();
    flOutBusy = false;
    if (!flOutQ.empty()) {
        flOutFrame = flOutQ.front();
        flOutQBytes = flOutQBytes > flOutFrame.size() ? flOutQBytes - flOutFrame.size() : 0;
        flOutQ.pop_front();
        flFlushOut();
    }
}

static uint32_t flLastStatusMs = 0;
static volatile bool flBonded = false;
static bool flSecAsked = false;

/// Publish the free RX window on 0x2A63. The official device writes
/// REVERSE_BYTES_U32(buff_size) at service start and again whenever its RX
/// buffer drains, so a client that READS the characteristic (iOS does, during
/// discovery) gets the real window instead of a zero-length value.
static void flPublishFlowCredit() {
    if (!flFlow) return;
    uint8_t credit[4] = {
        (uint8_t)(FL_RX_BUFFER_SIZE >> 24), (uint8_t)(FL_RX_BUFFER_SIZE >> 16),
        (uint8_t)(FL_RX_BUFFER_SIZE >> 8), (uint8_t)FL_RX_BUFFER_SIZE
    };
    flFlow->setValue(credit, sizeof(credit));
    if (flConnected && flFlowSubscribed) flFlow->notify();
}

/// Re-announce RPC_ACTIVE and a flow-control credit. The app only listens
/// after it subscribes, so the copy sent in onConnect (before the CCCD write)
/// was never delivered and the app sat in its "connecting" state until the
/// phone's 65 s supervision timeout dropped the link.
static void flPublishStatus() {
    if (!flConnected) return;
    uint32_t state = flRpcSessionOpen ? 1 : 0; // RPC_ACTIVE / NOT_ACTIVE
    if (flRpc) {
        // The value has to be right for a client that READS 0x2A64 instead of
        // subscribing to it. It was left at 0 (NOT_ACTIVE) at setup and every
        // publish rewrote the value only when the pipe was subscribed, so a
        // client that never subscribed read "RPC not active" and never sent an
        // RPC at all - the card still filled from 0x180A/BAS, and the app sat
        // at "Syncing 1%" with a blank SD row.
        flRpc->setValue((uint8_t *)&state, sizeof(state));
        if (flRpcSubscribed) flRpc->notify();
    }
    // The app reads the flow-control credit as a BIG-endian 32-bit integer:
    // a little-endian 0x0000FFFF arrives as 0xFFFF0000 (-65536), its overflow
    // throttler then marks the serial buffer as invalid and never writes an RPC
    // at all - measured in its log as "Invalidate buffer size. New size: -65536",
    // with the remote screen stuck on an empty frame and a dead D-pad.
    flPublishFlowCredit();
    flLastStatusMs = millis();
}

/// First varint value of a field (0 when absent).
static bool pbFieldVarint(const uint8_t *d, size_t n, uint32_t want, uint64_t &out) {
    size_t i = 0;
    while (i < n) {
        uint64_t tag;
        if (!pbReadVarint(d, n, i, tag)) return false;
        uint32_t field = tag >> 3, wire = tag & 7;
        if (wire == 0) {
            uint64_t v;
            if (!pbReadVarint(d, n, i, v)) return false;
            if (field == want) {
                out = v;
                return true;
            }
        } else if (wire == 2) {
            uint64_t len;
            if (!pbReadVarint(d, n, i, len)) return false;
            i += (size_t)len;
        } else if (wire == 5) {
            i += 4;
        } else if (wire == 1) {
            i += 8;
        } else return false;
    }
    return false;
}

/// Wrap a sub-message into a length-delimited field.
static std::vector<uint8_t> pbWrap(uint32_t field, const std::vector<uint8_t> &inner) {
    std::vector<uint8_t> body;
    pbTag(body, field, 2);
    pbVarint(body, inner.size());
    body.insert(body.end(), inner.begin(), inner.end());
    return body;
}

static std::vector<uint8_t> flEnvelope(
    uint32_t commandId, uint32_t status, const std::vector<uint8_t> &content, bool hasNext = false
) {
    std::vector<uint8_t> m;
    pbTag(m, 1, 0);
    pbVarint(m, commandId);
    if (status) {
        pbTag(m, 2, 0); // command_status 0 is OK and is omitted like proto3 does
        pbVarint(m, status);
    }
    if (hasNext) {
        pbTag(m, 3, 0);
        pbVarint(m, 1);
    }
    if (content.empty()) {
        pbTag(m, FL_EMPTY, 2);
        pbVarint(m, 0);
    } else {
        m.insert(m.end(), content.begin(), content.end());
    }
    return m;
}

// Flipper canvas layout: one byte per column, holding 8 *vertical* pixels
// (index = (y / 8) * width + x, bit = y % 8). Packing 8 horizontal pixels into
// a byte instead still produced a picture in the app, but every glyph came out
// as vertical stripes because each byte was read as a column.
static void flFramePixel(int x, int y) {
    if (x < 0 || x >= 128 || y < 0 || y >= 64) return;
    flFrame[(y / 8) * 128 + x] |= (uint8_t)(1u << (y % 8));
}

static void flDrawText(int x, int y, const String &text) {
    for (size_t i = 0; i < text.length() && x < 126; i++) {
        char c = text[i];
        if (c < 32 || c > 127) c = '?';
        const uint8_t *glyph = fl_font5x7[c - 32];
        for (int col = 0; col < 5; col++) {
            const uint8_t bits = glyph[col];
            for (int row = 0; row < 7; row++) {
                if (bits & (1u << row)) flFramePixel(x + col, y + row);
            }
        }
        x += 6;
    }
}

/// Render the menu that is on the panel into a Flipper ScreenFrame. The board's
/// ST7789 has no read path, so the picture is redrawn from activeMenuOptions()
/// rather than sampled from the panel - for menu navigation (what the remote is
/// for) that is the same information the user sees.
static void flSendMenuFrame() {
    if (!flConnected || flTx == nullptr) return;
    // A 23-byte MTU (what a phone that reconnects without asking for a larger
    // one leaves behind) turns the 1024 B frame into 52 notifies. Measured:
    // even paced at 25 ms the ACL pool cannot drain them, every attempt fails
    // part-way, and the app is left with half a protobuf message it can never
    // finish - so the mirror never appears and, once the failures repeat, the
    // link churns. Leave the mirror unstreamed at that MTU instead: the link,
    // the device card and the D-pad all keep working, and a fresh connection
    // (247) or iOS (185) streams normally.
    if (flMtu < 100) {
        if (!flSmallMtuLogged) {
            flSmallMtuLogged = true;
            Serial.printf("[FLIPPER] screen mirror skipped at mtu=%u (needs >=100)\n", (unsigned)flMtu);
        }
        return;
    }
    flSmallMtuLogged = false;
    // The previous frame is still draining; leave the hash untouched so this
    // state is sent on the next tick instead of being marked as already sent.
    if (flFrameSending) return;
    // A pairing just finished: let the controller settle first.
    if ((int32_t)(millis() - flFrameHoldUntil) < 0) return;

    std::vector<Option> &opts = activeMenuOptions();
    memset(flFrame, 0, sizeof(flFrame));
    String title = i18n(menuOptionLabel);
    if (title.length() > 21) title = title.substring(0, 21);
    flDrawText(1, 1, title);
    for (int x = 0; x < 128; x++) flFramePixel(x, 10); // separator under the title
    for (size_t i = 0; i < opts.size() && i < 6; i++) {
        String label = i18n(opts[i].label);
        if (label.length() > 19) label = label.substring(0, 19);
        flDrawText(1, 13 + (int)i * 8, (opts[i].hovered ? "> " : "  ") + label);
    }

    uint32_t hash = 2166136261u;
    for (size_t i = 0; i < sizeof(flFrame); i++) hash = (hash ^ flFrame[i]) * 16777619u;

    uint32_t now = millis();
    if (!flFrameForce && hash == flLastFrameHash && now - flLastFrameMs < 3000) return;
    flFrameForce = false;
    flLastFrameHash = hash;
    flLastFrameMs = now;

    std::vector<uint8_t> inner;
    pbBytes(inner, 1, flFrame, sizeof(flFrame));
    pbTag(inner, 2, 0); // HORIZONTAL
    pbVarint(inner, 0);
    std::vector<uint8_t> main;
    pbTag(main, 22, 2); // gui_screen_frame
    pbVarint(main, inner.size());
    main.insert(main.end(), inner.begin(), inner.end());
    flFrameSending = true;
    flSend(main);
    flFrameSending = false;
}

static void flScreenTask(void *arg) {
    (void)arg;
    for (;;) {
        // Requests first: everything they answer goes out in the flush below.
        flDrainRx();
        // Console visibility for the one number that explains the link's own
        // allocation failures: with the phone connected the stack has to store
        // the bond (NVS), save the peer's CCCDs and queue every reply, and the
        // four "BLE_INIT: Malloc failed" lines at subscription time are heap,
        // not protocol. Printed only while a client is up, so an idle page is
        // quiet.
        if (flConnected && millis() - flHeapLogMs > 5000) {
            flHeapLogMs = millis();
            Serial.printf(
                "[FLIPPER] heap internal=%u largest=%u dma=%u\n",
                (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
                (unsigned)heap_caps_get_free_size(MALLOC_CAP_DMA)
            );
        }
        // Retry whatever the app is still waiting for (the device card, the
        // first screen frame): flSend keeps the message until it is delivered.
        flFlushOut();
        if (flConnected && millis() - flLastStatusMs > 2000) flPublishStatus();
        // Nothing in the GATT table needs encryption any more, so the phone
        // never starts SMP on its own and the app waits in TimeoutPairing.
        // Ask for security from the peripheral side instead; Android shows its
        // pair dialog and the app proceeds as soon as the bond exists.
        if (flConnected && !flBonded && !flSecAsked) {
            flSecAsked = true;
            int rc = 0;
            bool sent = NimBLEDevice::startSecurity(flConnHandle, &rc);
            Serial.printf("[FLIPPER] security request sent=%d rc=%d\n", (int)sent, rc);
        }
        // Fallback for a client that never subscribes its frame pipe.
        if (!flStreaming && flConnected && flStreamDeadlineMs &&
            (int32_t)(millis() - flStreamDeadlineMs) >= 0) {
            flStreaming = true;
        }
        if (flStreaming && flConnected) flSendMenuFrame();
        // 20 ms: this is the only context that touches the TX pipe now. The
        // 700 ms was the screen cadence; replies must not wait for it.
        vTaskDelay(pdMS_TO_TICKS(20));
    }
}

static std::vector<uint8_t> flDeviceInfo() {
    // DeviceInfoResponse is a list of key/value string pairs. These are the keys
    // the app reads for the "connected device" card; reporting a real Vandeta
    // version and model is the point of the exercise.
    std::vector<uint8_t> m;
    struct KV {
        const char *k;
        String v;
    };
    uint64_t mac = ESP.getEfuseMac();
    char uid[20];
    snprintf(uid, sizeof(uid), "%04X%08X", (uint16_t)(mac >> 32), (uint32_t)mac);
    KV pairs[] = {
        {"firmware_version",     String(vndVersion())},
        {"firmware_build_date",  String(vndBuildId())},
        {"firmware_origin_fork", String("Vandeta")},
        {"firmware_git_branch",  String("main")},
        {"hardware_model",       String("T-Embed CC1101")},
        {"hardware_uid",         String(uid)},
        {"hardware_ver",         String("1")},
        {"radio_stack",          String("NimBLE")},
    };
    for (auto &kv : pairs) {
        pbString(m, 1, String(kv.k));
        pbString(m, 2, kv.v);
    }
    return m;
}

// --- storage / property / clock RPCs ---------------------------------------
// Flipper storage roots: /ext is the SD card, /int the internal flash. /any is
// accepted and resolved to whichever is available. Status codes are the app's
// own CommandStatus values (5 NOT_READY, 7 NOT_EXIST, 8 INVALID_PARAMETER).
static FS *flFsForPath(const String &path, String &fsPath) {
    if (path.startsWith("/ext")) {
        fsPath = path.substring(4);
        if (fsPath.length() == 0) fsPath = "/";
        if (!sdcardMounted && !setupSdCard()) return nullptr;
        return &SD;
    }
    if (path.startsWith("/int")) {
        fsPath = path.substring(4);
        if (fsPath.length() == 0) fsPath = "/";
        return &LittleFS;
    }
    if (path.startsWith("/any")) {
        fsPath = path.substring(4);
        if (fsPath.length() == 0) fsPath = "/";
        if (sdcardMounted || setupSdCard()) return &SD;
        return &LittleFS;
    }
    return nullptr; // a path without a known root is an invalid name
}

/// One PB_Storage.File message (type=1, name=2, size=3, data=4, md5sum=5).
static std::vector<uint8_t> pbFileMsg(
    bool isDir, const String &name, uint32_t size, const String &md5 = String(),
    const uint8_t *data = nullptr, size_t dataLen = 0
) {
    std::vector<uint8_t> f;
    if (isDir) { // File.FILE is the proto3 default, only a directory is written
        pbTag(f, 1, 0);
        pbVarint(f, 1);
    }
    pbString(f, 2, name);
    pbTag(f, 3, 0);
    pbVarint(f, size);
    if (data && dataLen) pbBytes(f, 4, data, dataLen);
    if (md5.length()) pbString(f, 5, md5);
    return f;
}

static void pbFileEntry(
    std::vector<uint8_t> &out, bool isDir, const String &name, uint32_t size, const String &md5
) {
    std::vector<uint8_t> f = pbFileMsg(isDir, name, size, md5);
    pbBytes(out, 1, f.data(), f.size()); // ListResponse.file is repeated
}

/// storage_list_request: answer with the entries of one directory.
static uint32_t flStorageList(const uint8_t *d, size_t n, std::vector<uint8_t> &body) {
    String path = pbFieldString(d, n, 1);
    uint64_t includeMd5 = 0;
    pbFieldVarint(d, n, 2, includeMd5);
    String fsPath;
    FS *fs = flFsForPath(path, fsPath);
    if (!fs) return 5;
    File dir = fs->open(fsPath);
    if (!dir) return 7;
    if (!dir.isDirectory()) {
        dir.close();
        return 8;
    }
    std::vector<uint8_t> list;
    int count = 0;
    while (true) {
        bool isDir = false;
        String full = dir.getNextFileName(&isDir);
        if (full.length() == 0) break;
        String name = full.substring(full.lastIndexOf('/') + 1);
        uint32_t size = 0;
        String md5;
        if (!isDir) {
            File f = fs->open(full);
            if (f && !f.isDirectory()) size = (uint32_t)f.size();
            if (f) f.close();
            if (includeMd5) md5 = md5File(*fs, full);
        }
        pbFileEntry(list, isDir, name, size, md5);
        // Hashing a directory's files is seconds of work on a full SD card. It
        // runs in the worker (never the BLE host task), and yielding keeps the
        // watchdog and the TX path alive while it does.
        if ((++count & 7) == 0) vTaskDelay(1);
        // The app asks for a directory, not the whole card: 128 entries is
        // deeper than any browser row it draws, and bounds the reply size.
        if (count >= 128) break;
    }
    dir.close();
    body = pbWrap(FL_STORAGE_LIST_RES, list);
    return 0;
}

/// storage_read_request: one file's bytes. Bounded - a reply has to fit the
/// app's read buffer and this board's internal DRAM.
static uint32_t flStorageRead(const uint8_t *d, size_t n, std::vector<uint8_t> &body) {
    String path = pbFieldString(d, n, 1);
    String fsPath;
    FS *fs = flFsForPath(path, fsPath);
    if (!fs) return 5;
    File f = fs->open(fsPath, FILE_READ);
    if (!f) return 7;
    if (f.isDirectory()) {
        f.close();
        return 8;
    }
    size_t sz = f.size();
    // 4 KB, not 8: the reply is copied several times on its way into the TX
    // queue (file message, wrapper, envelope, framed copy) and every copy comes
    // out of the same internal DRAM NimBLE allocates from.
    const size_t kMaxRead = 4 * 1024;
    size_t take = sz > kMaxRead ? kMaxRead : sz;
    std::vector<uint8_t> data(take);
    size_t got = take ? f.read(data.data(), take) : 0;
    f.close();
    // ReadResponse.file is field 1, so the File message is wrapped twice.
    std::vector<uint8_t> file = pbFileMsg(false, fsPath, (uint32_t)sz, String(), data.data(), got);
    body = pbWrap(FL_STORAGE_READ_RES, pbWrap(1, file));
    return 0;
}

/// storage_stat_request: type/size/name of one path.
static uint32_t flStorageStat(const uint8_t *d, size_t n, std::vector<uint8_t> &body) {
    String path = pbFieldString(d, n, 1);
    String fsPath;
    FS *fs = flFsForPath(path, fsPath);
    if (!fs) return 5;
    File f = fs->open(fsPath);
    if (!f) return 7;
    bool isDir = f.isDirectory();
    uint32_t size = isDir ? 0 : (uint32_t)f.size();
    f.close();
    std::vector<uint8_t> file = pbFileMsg(isDir, fsPath, size);
    body = pbWrap(FL_STORAGE_STAT_RES, pbWrap(1, file));
    return 0;
}

/// storage_md5sum_request
static uint32_t flStorageMd5(const uint8_t *d, size_t n, std::vector<uint8_t> &body) {
    String path = pbFieldString(d, n, 1);
    String fsPath;
    FS *fs = flFsForPath(path, fsPath);
    if (!fs) return 5;
    String md5 = md5File(*fs, fsPath);
    if (md5.length() == 0) return 7;
    std::vector<uint8_t> inner;
    pbString(inner, 1, md5);
    body = pbWrap(FL_STORAGE_MD5_RES, inner);
    return 0;
}

/// storage_timestamp_request
static uint32_t flStorageTimestamp(const uint8_t *d, size_t n, std::vector<uint8_t> &body) {
    String path = pbFieldString(d, n, 1);
    String fsPath;
    FS *fs = flFsForPath(path, fsPath);
    if (!fs) return 5;
    File f = fs->open(fsPath);
    if (!f) return 7;
    time_t ts = f.getLastWrite();
    f.close();
    std::vector<uint8_t> inner;
    pbTag(inner, 1, 0);
    pbVarint(inner, (uint64_t)(ts < 0 ? 0 : ts));
    body = pbWrap(FL_STORAGE_TS_RES, inner);
    return 0;
}

/// storage_info_request: the free/total space the device card reads.
static uint32_t flStorageInfo(const uint8_t *d, size_t n, std::vector<uint8_t> &body) {
    String path = pbFieldString(d, n, 1);
    FS *fs = nullptr;
    String fsPath;
    if (path.length()) fs = flFsForPath(path, fsPath);
    else if (sdcardMounted || setupSdCard()) fs = &SD;
    else fs = &LittleFS;
    if (!fs) return 5;
    // fs::FS has no space query of its own; only the concrete drivers do. SD is
    // a SDFS and the internal flash a LittleFSFS, so ask the one we hold.
    uint64_t total = 0, used = 0;
    if (fs == (FS *)&SD) {
        total = ((SDFS *)fs)->totalBytes();
        used = ((SDFS *)fs)->usedBytes();
    } else {
        total = ((fs::LittleFSFS *)fs)->totalBytes();
        used = ((fs::LittleFSFS *)fs)->usedBytes();
    }
    std::vector<uint8_t> inner;
    pbTag(inner, 1, 0);
    pbVarint(inner, total);
    pbTag(inner, 2, 0);
    pbVarint(inner, total > used ? total - used : 0);
    body = pbWrap(FL_STORAGE_INFO_RES, inner);
    return 0;
}

/// property_get_request: the values the app reads for its status rows.
static uint32_t flPropertyGet(const uint8_t *d, size_t n, std::vector<uint8_t> &body) {
    String key = pbFieldString(d, n, 1);
    String value;
    if (key == "devinfo.battery.charge.level") value = String((int)getBattery());
    else if (key == "devinfo.battery.charge.state") value = isCharging() ? "Charging" : "Discharging";
    else if (key == "devinfo.firmware.version") value = String(vndVersion());
    else if (key == "devinfo.hardware.model") value = "T-Embed CC1101";
    else {
        // Once per key: the next unseen key is visible on the console instead
        // of silently answering empty.
        static std::vector<String> logged;
        if (logged.size() < 16) {
            bool seen = false;
            for (auto &k : logged)
                if (k == key) seen = true;
            if (!seen) {
                logged.push_back(key);
                Serial.printf("[FLIPPER] property_get unknown key: %s\n", key.c_str());
            }
        }
    }
    std::vector<uint8_t> inner;
    pbString(inner, 1, key);
    pbString(inner, 2, value);
    body = pbWrap(FL_PROPERTY_GET_RES, inner);
    return 0;
}

static void flHandleMain(const uint8_t *d, size_t n) {
    size_t i = 0;
    uint64_t commandId = 0;
    uint32_t kind = 0;
    const uint8_t *content = nullptr;
    size_t contentLen = 0;

    while (i < n) {
        uint64_t tag;
        if (!pbReadVarint(d, n, i, tag)) return;
        uint32_t field = tag >> 3, wire = tag & 7;
        if (wire == 0) {
            uint64_t v;
            if (!pbReadVarint(d, n, i, v)) return;
            if (field == 1) commandId = v;
        } else if (wire == 2) {
            uint64_t len;
            if (!pbReadVarint(d, n, i, len)) return;
            if (i + len > n) return;
            if (field != 1 && field != 2 && field != 3) {
                kind = field;
                content = d + i;
                contentLen = (size_t)len;
            }
            i += (size_t)len;
        } else if (wire == 5) {
            i += 4;
        } else if (wire == 1) {
            i += 8;
        } else {
            return;
        }
    }

    // Once every 250 ms. A storage sync sends hundreds of requests a second and
    // this line is ~40 chars on a 115200 console: printing each one blocked the
    // handler for milliseconds at a time, which is the very work that has to
    // stay short here.
    uint32_t nowMs = millis();
    if (nowMs - flLastRpcLogMs >= 250) {
        flLastRpcLogMs = nowMs;
        Serial.printf(
            "[FLIPPER] rpc kind=%u id=%u len=%u\n", (unsigned)kind, (unsigned)commandId, (unsigned)contentLen
        );
    }

    std::vector<uint8_t> reply;
    switch (kind) {
        case FL_PING_REQ: {
            // Echo the payload back, as the firmware does.
            std::vector<uint8_t> body;
            pbTag(body, FL_PING_RES, 2);
            pbVarint(body, contentLen);
            if (contentLen) body.insert(body.end(), content, content + contentLen);
            reply = flEnvelope((uint32_t)commandId, 0, body);
            break;
        }
        case FL_DEVINFO_REQ: {
            std::vector<uint8_t> body;
            pbTag(body, FL_DEVINFO_RES, 2);
            std::vector<uint8_t> info = flDeviceInfo();
            pbVarint(body, info.size());
            body.insert(body.end(), info.begin(), info.end());
            reply = flEnvelope((uint32_t)commandId, 0, body);
            break;
        }
        case FL_PBVER_REQ: {
            // 0.19 is the schema level the app in use was built against.
            std::vector<uint8_t> inner;
            pbTag(inner, 1, 0);
            pbVarint(inner, 0);
            pbTag(inner, 2, 0);
            pbVarint(inner, 19);
            std::vector<uint8_t> body;
            pbTag(body, FL_PBVER_RES, 2);
            pbVarint(body, inner.size());
            body.insert(body.end(), inner.begin(), inner.end());
            reply = flEnvelope((uint32_t)commandId, 0, body);
            break;
        }
        case FL_GUI_INPUT_REQ: {
            flHandleInputEvent(content, contentLen);
            reply = flEnvelope((uint32_t)commandId, 0, {});
            break;
        }
        case FL_GUI_START_STREAM:
        case FL_GUI_START_VIRTUAL: {
            // The app waits for the first frame before it shows anything or
            // enables the D-pad; flScreenTask now supplies those frames.
            flStreaming = true;
            // Answer, then push a frame straight away. Waiting for the 700 ms
            // screen task was long enough for the app to decide the stream was
            // dead and send gui_stop_stream again (observed: kind=20 then
            // kind=21 within the same second, and the mirror stayed blank).
            flFrameWanted = true;
            Serial.printf("[FLIPPER] rpc kind=%u -> screen stream on\n", (unsigned)kind);
            reply = flEnvelope((uint32_t)commandId, 0, {});
            break;
        }
        case FL_GUI_STOP_STREAM:
        case FL_GUI_STOP_VIRTUAL:
        case FL_STOP_SESSION: {
            flStreaming = false;
            Serial.printf("[FLIPPER] rpc kind=%u -> screen stream off\n", (unsigned)kind);
            reply = flEnvelope((uint32_t)commandId, 0, {});
            break;
        }
        case FL_APP_BUTTON_PRESS:
        case FL_APP_BUTTON_RELEASE:
        case FL_APP_BUTTON_PRESS_RELEASE: {
            // App-scoped button events: no Flipper app runs here, but answering
            // OK keeps the request queue in step while the remote is open.
            reply = flEnvelope((uint32_t)commandId, 0, {});
            break;
        }
        // --- the kinds the app's session opens with -----------------------
        case FL_STORAGE_LIST_REQ:
        case FL_STORAGE_READ_REQ:
        case FL_STORAGE_STAT_REQ:
        case FL_STORAGE_MD5_REQ:
        case FL_STORAGE_INFO_REQ:
        case FL_STORAGE_TS_REQ:
        case FL_PROPERTY_GET_REQ: {
            std::vector<uint8_t> body;
            uint32_t status = 0;
            switch (kind) {
                case FL_STORAGE_LIST_REQ: status = flStorageList(content, contentLen, body); break;
                case FL_STORAGE_READ_REQ: status = flStorageRead(content, contentLen, body); break;
                case FL_STORAGE_STAT_REQ: status = flStorageStat(content, contentLen, body); break;
                case FL_STORAGE_MD5_REQ: status = flStorageMd5(content, contentLen, body); break;
                case FL_STORAGE_INFO_REQ: status = flStorageInfo(content, contentLen, body); break;
                case FL_STORAGE_TS_REQ: status = flStorageTimestamp(content, contentLen, body); break;
                default: status = flPropertyGet(content, contentLen, body); break;
            }
            // has_next stays 0: every handler above answers in one message, and
            // a stray has_next would make the app wait for a second one.
            reply = flEnvelope((uint32_t)commandId, status, status ? std::vector<uint8_t>() : body);
            break;
        }
        case FL_SYS_SET_DATETIME_REQ: {
            // Nothing to set (the board has no RTC of its own); accepting the
            // request keeps the app's queue in step instead of erroring.
            reply = flEnvelope((uint32_t)commandId, 0, {});
            break;
        }
        default:
            // 3 = ERROR_NOT_IMPLEMENTED. Answering with the id keeps the app's
            // request queue in step; silence would look like a dropped link.
            // Log each unknown kind ONCE, with its bytes, so the next gap is
            // visible on the console instead of needing the app's traffic.
            {
                static std::vector<uint32_t> logged;
                bool seen = false;
                for (auto k : logged)
                    if (k == kind) seen = true;
                if (!seen && logged.size() < 32) {
                    logged.push_back(kind);
                    Serial.printf("[FLIPPER] rpc kind=%u UNKNOWN len=%u bytes=", (unsigned)kind, (unsigned)contentLen);
                    for (size_t b = 0; b < contentLen && b < 24; b++) Serial.printf("%02X", content[b]);
                    Serial.println();
                }
            }
            reply = flEnvelope((uint32_t)commandId, 3, {});
            break;
    }
    flSend(reply);
    if (flFrameWanted && !flProbeMode) {
        flFrameWanted = false;
        flSendMenuFrame();
    }
}

/**********************************************************************
**  flipperRpcProbe - run one hex-encoded PB.Main request through the same
**  handler the app reaches over BLE, and return the reply as hex.
**
**  Exists so the RPC layer can be checked from the console (`flipper rpc
**  <hex>`) without a phone in the loop: the app's own answer path is what is
**  being tested, not a parallel implementation.
**********************************************************************/
String flipperRpcProbe(const String &hexIn) {
    auto nibble = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    std::vector<uint8_t> req;
    for (size_t i = 0; i + 1 < hexIn.length(); i += 2) {
        int hi = nibble(hexIn[i]), lo = nibble(hexIn[i + 1]);
        if (hi < 0 || lo < 0) return String("bad hex");
        req.push_back((uint8_t)((hi << 4) | lo));
    }
    if (req.empty()) return String("bad hex");

    std::vector<uint8_t> out;
    flCaptureOut = &out;
    flProbeMode = true;
    flFrameWanted = false;
    flHandleMain(req.data(), req.size());
    flFrameWanted = false;
    flProbeMode = false;
    flCaptureOut = nullptr;

    String hex;
    hex.reserve(out.size() * 2);
    static const char *digits = "0123456789abcdef";
    for (uint8_t b : out) {
        hex += digits[b >> 4];
        hex += digits[b & 0x0F];
    }
    if (hex.length() == 0) return String("no reply");
    return hex;
}

static void flFeed(const uint8_t *d, size_t n) {
    flRxBuf.insert(flRxBuf.end(), d, d + n);
    size_t i = 0;
    while (i < flRxBuf.size()) {
        size_t save = i;
        uint64_t len;
        if (!pbReadVarint(flRxBuf.data(), flRxBuf.size(), i, len)) {
            i = save;
            break;
        }
        if (i + len > flRxBuf.size()) {
            i = save;
            break;
        }
        flHandleMain(flRxBuf.data() + i, (size_t)len);
        i += (size_t)len;
    }
    if (i) flRxBuf.erase(flRxBuf.begin(), flRxBuf.begin() + i);
    // The RX window is free again: the official device re-notifies buff_size
    // when its buffer drains, which is what lets a client that tracks the
    // credit send the next RPC.
    if (i && flRxBuf.empty()) flPublishFlowCredit();
}

class FlRxCallbacks : public NimBLECharacteristicCallbacks {
    void onWrite(NimBLECharacteristic *c, NimBLEConnInfo &connInfo) override {
        (void)connInfo;
        NimBLEAttValue v = c->getValue();
        if (!v.size() || flRxLock == nullptr) return;
        // Copy and return: the parse (and the SD card behind it) is the
        // worker's job. No console line here either - this runs per write.
        if (xSemaphoreTake(flRxLock, pdMS_TO_TICKS(20)) != pdTRUE) {
            flRxDropped++;
            return;
        }
        if (flRxPending.size() + v.size() <= 8192) {
            flRxPending.insert(flRxPending.end(), v.data(), v.data() + v.size());
            flRxWrites++;
            flRxBytesIn += v.size();
        } else {
            flRxDropped++;
        }
        xSemaphoreGive(flRxLock);
    }
};

/// Hand the bytes the host task queued to the RPC handler. Runs in flScreenTask.
static void flDrainRx() {
    if (flRxLock == nullptr) return;
    std::vector<uint8_t> taken;
    if (xSemaphoreTake(flRxLock, pdMS_TO_TICKS(50)) == pdTRUE) {
        if (!flRxPending.empty()) taken.swap(flRxPending);
        xSemaphoreGive(flRxLock);
    }
    if (!taken.empty()) flFeed(taken.data(), taken.size());
    uint32_t now = millis();
    if (now - flRxStatsMs >= 1000 && (flRxWrites || flRxDropped)) {
        flRxStatsMs = now;
        Serial.printf(
            "[FLIPPER] rx %u writes, %u bytes, %u dropped\n",
            (unsigned)flRxWrites,
            (unsigned)flRxBytesIn,
            (unsigned)flRxDropped
        );
        if (xSemaphoreTake(flRxLock, pdMS_TO_TICKS(50)) == pdTRUE) {
            flRxWrites = 0;
            flRxBytesIn = 0;
            flRxDropped = 0;
            xSemaphoreGive(flRxLock);
        }
    }
}

/// Any pipe the app subscribes to is a good moment to (re)send the session
/// state: notify() before the CCCD write is silently dropped by the stack.
class FlPipeCallbacks : public NimBLECharacteristicCallbacks {
    void onSubscribe(NimBLECharacteristic *c, NimBLEConnInfo &connInfo, uint16_t subValue) override {
        (void)connInfo;
        Serial.printf("[FLIPPER] subscribed %s=%u\n", c->getUUID().toString().c_str(), (unsigned)subValue);
        if (c == flTx) {
            flTxSubscribed = subValue != 0;
            flTxSubMode = (uint8_t)subValue;
        }
        if (c == flFlow) flFlowSubscribed = subValue != 0;
        if (c == flRpc) flRpcSubscribed = subValue != 0;
        if (subValue) flPublishStatus();
        // The Remote screen subscribes to the frame pipe and then waits for a
        // gui_screen_frame; it does not send gui_start_virtual_display itself,
        // so waiting for that request left the mirror on the app's placeholder
        // artwork forever. A subscription to the TX pipe is the real "show me
        // the screen" signal.
        if (c == flTx) {
            flStreaming = subValue != 0;
            // A subscription is a "show me the screen": the first frame after
            // it must go out even if it is the one already sent. Replies that
            // were built before this write (the device card) go out here, not
            // at the next 700 ms tick.
            if (subValue) {
                flFrameForce = true;
                // flScreenTask's tick sends it; stay out of the host task.
            }
            Serial.printf("[FLIPPER] frame pipe %s -> streaming=%d\n", subValue ? "subscribed" : "released", (int)flStreaming);
        }
    }
};

/// RPC status also takes a write: the app writes 0 = "RPC not active" to end a
/// session (serial_service.c treats that write as a BLE reset request). It
/// derives from FlPipeCallbacks so the subscribe bookkeeping is not lost when
/// this instance replaces the shared one on 0x2A64.
class FlRpcCallbacks : public FlPipeCallbacks {
    void onWrite(NimBLECharacteristic *c, NimBLEConnInfo &connInfo) override {
        (void)connInfo;
        NimBLEAttValue v = c->getValue();
        if (v.size() < 1) return;
        if (v.data()[0] == 0) {
            flStreaming = false;
            flRpcSessionOpen = false;
            uint8_t st[4] = {0, 0, 0, 0};
            if (flRpc) flRpc->setValue(st, sizeof(st));
            Serial.println("[FLIPPER] rpc status 0 from client: session closed");
        } else {
            // The client opening the serial session itself: record it so the
            // periodic publish keeps reporting the state the app asked for.
            flRpcSessionOpen = true;
            Serial.println("[FLIPPER] rpc status 1 from client: session open");
        }
    }
};

class FlServerCallbacks : public NimBLEServerCallbacks {
    void onConnect(NimBLEServer *server, NimBLEConnInfo &connInfo) override {
        (void)server;
        flConnected = true;
        flMtu = connInfo.getMTU();
        flConnHandle = connInfo.getConnHandle();
        flBonded = connInfo.isBonded();
        flSecAsked = false;
        flRpcSessionOpen = true;
        // Nothing from the previous session may be resumed into this one.
        flOutFrame.clear();
        flOutQ.clear();
        flOutQBytes = 0;
        flOutOffset = 0;
        flOutFails = 0;
        if (flRxLock != nullptr) {
            if (xSemaphoreTake(flRxLock, pdMS_TO_TICKS(50)) == pdTRUE) {
                flRxPending.clear();
                xSemaphoreGive(flRxLock);
            }
        }
        // Do not stream into a pipe nobody subscribed: the board would spin on
        // "failed to send value, rc=6" for the whole session and its menu would
        // stop reading keys. Android starts streaming on subscribe; iOS never
        // subscribes, so it gets the 1.5 s fallback in flScreenTask().
        flStreaming = false;
        flStreamDeadlineMs = millis() + 1500;
        // A new session starts from no frame at all: the unchanged-frame test
        // must not compare against the previous session's frame or time.
        flFrameForce = true;
        flLastFrameHash = 0;
        flLastFrameMs = 0;
        // A connected peripheral must not keep advertising: the phone's system
        // stack then tries a second connection to the same address and the
        // extra link is what it reports as a failed connect.
        if (NimBLEDevice::getAdvertising() != nullptr) NimBLEDevice::getAdvertising()->stop();
        Serial.printf("[FLIPPER] client connected, mtu=%u, bonded=%d\n", (unsigned)flMtu, (int)flBonded);
        flPublishStatus();
        // Ask for the bond here, not on the next 700 ms screen tick: the app
        // starts its session the moment the link is up, and iOS only shows its
        // pairing dialog when the security request arrives. Waiting for the tick
        // put a visible delay in front of every reconnect.
        if (!flBonded && !flSecAsked) {
            flSecAsked = true;
            int rc = 0;
            bool sent = NimBLEDevice::startSecurity(flConnHandle, &rc);
            Serial.printf("[FLIPPER] security request on connect sent=%d rc=%d\n", (int)sent, rc);
        }
    }
    void onMTUChange(uint16_t mtu, NimBLEConnInfo &connInfo) override {
        (void)connInfo;
        flMtu = mtu;
        Serial.printf("[FLIPPER] mtu now %u\n", (unsigned)mtu);
        // iOS starts at 23 and negotiates up during discovery: the first screen
        // frame was built (and skipped) at 23 and, with the hash already marked
        // as sent, nothing went out again for up to 3 s - the remote that
        // "loads for ever". A larger MTU is a new chance to stream, now.
        flFrameForce = true;
        flSmallMtuLogged = false;
        // flScreenTask's tick sends the new frame; stay out of the host task.
    }
    // Bonding is what the app waits for on connect (Nordic BleManager's
    // ensureBond()); NimBLE 2.5 keeps the security answers on the server
    // callbacks, and with an empty set Android reports "Bonding failed" after
    // 30 s. IO capability is NoInputNoOutput, so this is the Just Works path:
    // the phone pairs with its own prompt and there is no PIN to type.
    // Android picked numeric comparison for this link (logcat:
    // sspRequestCallback pairingVariant 2, i.e. PASSKEY_CONFIRMATION), so the
    // phone puts the 6-digit value it is given on screen and waits for the user
    // to confirm it. Returning 0 handed it no value at all: the dialog came up
    // with ****** and the pairing ended in SMP_RSP_TIMEOUT after exactly 30 s,
    // which is the "Bonding failed" the app reports and the reason every session
    // went to "Syncing 1%" with no bond behind it. A real 6-digit key makes the
    // comparison meaningful: the phone shows it, the user confirms, and Just
    // Works IO capability stays intact (no keyboard, no typing).
    uint32_t onPassKeyDisplay() override {
        // Seconds since boot is a fine source here: the value only has to differ
        // per pairing attempt, not be secret (both ends see it in the clear).
        uint32_t key = 100000u + (uint32_t)(millis() / 1000u) % 900000u;
        Serial.printf("[FLIPPER] passkey display %06u\n", (unsigned)key);
        return key;
    }
    void onPassKeyEntry(NimBLEConnInfo &connInfo) override { (void)connInfo; }
    void onAuthenticationComplete(NimBLEConnInfo &connInfo) override {
        flBonded = connInfo.isBonded();
        // enc/auth separate a completed exchange from the phone dropping a
        // stale bond (bonded=0 with enc=0 is the phone trying a key the board
        // no longer has, not a protocol difference).
        Serial.printf(
            "[FLIPPER] pairing done, bonded=%d enc=%d auth=%d key=%u\n",
            (int)flBonded,
            (int)connInfo.isEncrypted(),
            (int)connInfo.isAuthenticated(),
            (unsigned)connInfo.getSecKeySize()
        );
        // The controller is still finishing the exchange here: a frame started
        // in the next few hundred ms loses a chunk (measured at 732/1035). Hold
        // frames briefly, then force the current screen so the app gets one.
        flFrameHoldUntil = millis() + 500;
        flFrameForce = true;
        // Never start pairing again from here: doing so tore down the exchange
        // Android was still finishing (bonded=0 on the first callback, then a
        // second pairing attempt, then the phone cancelled with 0x213).
        Serial.printf("[FLIPPER] bonds stored=%d\n", (int)NimBLEDevice::getNumBonds());
    }
    void onDisconnect(NimBLEServer *server, NimBLEConnInfo &connInfo, int reason) override {
        (void)server;
        (void)connInfo;
        // The reason is the useful half of a failed reconnect: 0x3E is a failed
        // pairing/authentication (stale bond on the phone), 0x08 a timeout.
        Serial.printf("[FLIPPER] client disconnected, reason=0x%02X\n", (unsigned)reason);
        flConnected = false;
        flStreaming = false;
        flStreamDeadlineMs = 0;
        flFrameSending = false;
        flRxBuf.clear();
        if (flRxLock != nullptr) {
            if (xSemaphoreTake(flRxLock, pdMS_TO_TICKS(50)) == pdTRUE) {
                flRxPending.clear();
                xSemaphoreGive(flRxLock);
            }
        }
        flOutFrame.clear();
        flOutQ.clear();
        flOutQBytes = 0;
        flConnHandle = 0xFFFF;
        flBonded = false;
        flSecAsked = false;
        flTxSubscribed = false;
        flFlowSubscribed = false;
        flRpcSubscribed = false;
        NimBLEDevice::startAdvertising();
    }
};

void flipperLinkMenu() {
    // The serial `ui`/`press` helpers call backToMenu() after every command, so
    // `ui select` arrives here with returnToMenu already set and the caller
    // unwinds the page before it can advertise. Every long-lived page clears it.
    returnToMenu = false;
    // Same reason as returnToMenu: `press back` from the serial console leaves
    // EscPress set, and the loop below would read it on its first pass, close
    // the page and stop advertising before any phone could see it.
    EscPress = false;
    // getNumBonds() must not be called before NimBLEDevice::init(): it takes
    // the NimBLE host mutex, which does not exist yet, and the board asserts
    // (npl_freertos_mutex_pend) and reboots.
    Serial.printf(
        "[FLIPPER] setup: ble=%d nvs=%d\n", (int)NimBLEDevice::isInitialized(), (int)nvs_flash_init()
    );
    // A remote session keeps the BLE server alive after this page closes, so
    // re-entering must find that server instead of building a second one.
    // What NimBLE init costs on this board, measured where it matters: the
    // phone has to bond right after connect, and SMP is allocated from the
    // internal heap the controller shares with everything else here.
    Serial.printf(
        "[FLIPPER] pre-ble internal=%u largest=%u dma=%u\n",
        (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
        (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
        (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_DMA)
    );
    if (flServer != nullptr) {
        Serial.println("[FLIPPER] link already up; showing page");
    } else if (!bleInit(FL_ADV_NAME)) {
        displayError("BLE init failed", true);
        return;
    }
    Serial.printf(
        "[FLIPPER] post-ble internal=%u largest=%u dma=%u\n",
        (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
        (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
        (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_DMA)
    );
    // Created before the server so onWrite has somewhere to put its bytes.
    if (flRxLock == nullptr) flRxLock = xSemaphoreCreateMutex();
    Serial.printf("[FLIPPER] stack up, bonds stored=%u\n", (unsigned)NimBLEDevice::getNumBonds());

    if (flServer == nullptr) {
    // The app calls createBond() as soon as it connects and gives up after a
    // couple of seconds (mode: TimeoutPairing in its log). Without a security
    // manager NimBLE never answers the pairing request, so the link is dropped
    // before a single RPC is sent - which is exactly what happened on the test
    // phone. Bonding with LE Secure Connections and no MITM = "Just Works": the
    // phone pairs on the system dialog, no PIN to type, which is also the only
    // variant iOS accepts without a passkey callback.
    NimBLEDevice::setSecurityAuth(true, false, true);
    NimBLEDevice::setSecurityIOCap(BLE_HS_IO_NO_INPUT_OUTPUT);
    NimBLEDevice::setMTU(247);
    // The app's scan is short-lived, so advertise at the fastest legal rate
    // (32-48 x 0.625 ms = 20-30 ms) instead of the stack default. That is what
    // makes the device show up in the first scan rather than the second one.
    if (NimBLEDevice::getAdvertising() != nullptr) {
        NimBLEDevice::getAdvertising()->setMinInterval(32);
        NimBLEDevice::getAdvertising()->setMaxInterval(48);
    }

    flServer = NimBLEDevice::createServer();
    if (!flServer) {
        displayError("Cannot create BLE server", true);
        return;
    }
    flServer->setCallbacks(new FlServerCallbacks());

    NimBLEService *svc = flServer->createService(FL_SVC);
    if (!svc) {
        displayError("Cannot create Flipper service", true);
        return;
    }

    // The Flipper's serial pipes are encrypted-only, and that is also what makes
    // iOS pair: CoreBluetooth only starts bonding when an attribute demands it.
    // Without ENC the iPhone connected, showed the cached name/version/battery
    // and left every card pending forever, because it never sent an RPC.
    // The notify pipes stay open before bonding: the app subscribes first and
    // only the encrypted RX write should start pairing. With READ_ENC here the
    // CCCD write itself needed encryption, the phone never subscribed, and the
    // app sat on "connecting" forever without sending an RPC.
    flTx = svc->createCharacteristic(
        FL_TX, NIMBLE_PROPERTY::NOTIFY | NIMBLE_PROPERTY::INDICATE | NIMBLE_PROPERTY::READ
    );
    // No ENC on the RX pipe. iOS writes this pipe WITHOUT response (the property
    // is advertised, so CoreBluetooth picks it) and a write without response
    // cannot start SMP - the write is simply refused with insufficient
    // authentication and the app waits for a reply that cannot come until the
    // pairing request below completes. That is why the device card took ages on
    // iOS while Android (whose stack encrypts the link itself) was fine. The
    // pipe answers immediately now; the bond still happens, on the security
    // request this side sends on connect.
    NimBLECharacteristic *rx = svc->createCharacteristic(
        FL_RX, NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::WRITE_NR
    );
    flFlow = svc->createCharacteristic(FL_FLOW, NIMBLE_PROPERTY::NOTIFY | NIMBLE_PROPERTY::READ);
    flRpc = svc->createCharacteristic(
        FL_RPC, NIMBLE_PROPERTY::NOTIFY | NIMBLE_PROPERTY::READ | NIMBLE_PROPERTY::WRITE
    );
    if (!flTx || !rx || !flFlow || !flRpc) {
        displayError("Cannot create Flipper pipes", true);
        return;
    }
    rx->setCallbacks(new FlRxCallbacks());
    FlPipeCallbacks *pipeCb = new FlPipeCallbacks();
    flTx->setCallbacks(pipeCb);
    flFlow->setCallbacks(pipeCb);
    flRpc->setCallbacks(new FlRpcCallbacks());
    svc->start();
    // 0x2A63/0x2A64 must carry a value before any client can read them. The
    // official firmware publishes both at service start; here they were only
    // written on the first publish after a subscribe, so a client that reads
    // them during discovery got 0 bytes and rejected the buffer size.
    flPublishFlowCredit();
    {
        // RPC_ACTIVE from the start. NOT_ACTIVE is only right for a device that
        // refuses a session; here a read of 0x2A64 has to tell the client the
        // serial session is usable, or the app waits for an RPC status that
        // only follows a subscription it may never make.
        uint32_t rpcActive = 1; // SerialServiceRpcStatusActive
        flRpc->setValue((uint8_t *)&rpcActive, sizeof(rpcActive));
    }
    if (flScreenTaskHandle == nullptr) {
        xTaskCreate(flScreenTask, "fl_screen", 4096, nullptr, 1, &flScreenTaskHandle);
    }

 // --- standard GATT services the app insists on ------------------------
    // FirstPairBleManager.isRequiredServiceSupported() only accepts a device
    // that exposes 0x180A; without it the app drops the link with NOT_SUPPORTED
    // before pairing even starts (measured on the test phone). Right after
    // bonding it reads 0x2A28 for the version string, and the status card also
    // reads the battery service, so both are provided with real values.
    char devUid[20];
    uint64_t mac = ESP.getEfuseMac();
    snprintf(devUid, sizeof(devUid), "%04X%08X", (uint16_t)(mac >> 32), (uint32_t)mac);

    NimBLEService *dis = flServer->createService("180A");
    if (dis) {
        dis->createCharacteristic("2A29", NIMBLE_PROPERTY::READ)->setValue(std::string("Vandeta"));
        dis->createCharacteristic("2A24", NIMBLE_PROPERTY::READ)->setValue(std::string("T-Embed CC1101"));
        dis->createCharacteristic("2A25", NIMBLE_PROPERTY::READ)->setValue(std::string(devUid));
        dis->createCharacteristic("2A27", NIMBLE_PROPERTY::READ)->setValue(std::string("1"));
        dis->createCharacteristic("2A26", NIMBLE_PROPERTY::READ)->setValue(std::string(vndBuildId()));
        dis->createCharacteristic("2A28", NIMBLE_PROPERTY::READ)->setValue(std::string(vndVersion()));
        // The app's "outdated firmware" gate reads this 128-bit RPC-version
        // characteristic (3eb5a933-5d87-8e1a-c847-5eae6d66f603 in Flipper
        // byte order, i.e. 03f6666d-... in the app's map) and accepts 0.3 <= v
        // < 1.0. Without it the version flow falls back to 0.0 and the app
 // shows "Outdated firmware version... update via PC" (seen on the
        // test phone). 0.19 is the protobuf level this firmware speaks.
        dis->createCharacteristic("03f6666d-ae5e-47c8-8e1a-5d873eb5a933", NIMBLE_PROPERTY::READ)
            ->setValue(std::string("0.19"));
        dis->start();
    }

    NimBLEService *batSvc = flServer->createService("180F");
    if (batSvc) {
        flBatLevel = batSvc->createCharacteristic("2A19", NIMBLE_PROPERTY::READ | NIMBLE_PROPERTY::NOTIFY);
        // 0x2A1A is what the app's meta map reads for BATTERY_POWER_STATE.
        flBatState = batSvc->createCharacteristic("2A1A", NIMBLE_PROPERTY::READ | NIMBLE_PROPERTY::NOTIFY);
        uint8_t pct = (uint8_t)getBattery();
        flBatLevel->setValue(&pct, 1);
        // Bit 4|5 set = "powered", the mask the app checks for charging.
        uint8_t state = isCharging() ? 0x30 : 0x00;
        flBatState->setValue(&state, 1);
        batSvc->start();
    }

    // Two packets, and the split is the official one: serial_profile.c puts
    // exactly one service UUID (16-bit 0x3080 | hw colour) and the name in the
    // primary ADV_IND - flags 3 + uuid 4 + name 16 = 23 of 31 bytes. The app
    // scans by the "Flipper" name prefix, so the name must be in the
    // advertisement itself, not only in the scan response that a short scan
    // may not merge. The 128-bit serial UUID is a discovery hint and rides in
    // the scan response, where it still leaves room for the appearance.
    NimBLEAdvertising *adv = NimBLEDevice::getAdvertising();
    BLEAdvertisementData advData;
    advData.setFlags(0x06);
    advData.addServiceUUID(NimBLEUUID((uint16_t)FL_ADV_SVC16));
    advData.setName(FL_ADV_NAME);
    adv->setAdvertisementData(advData);

    BLEAdvertisementData scanData;
    scanData.setAppearance(0x8600);
    scanData.addServiceUUID(NimBLEUUID(FL_SVC));
    adv->setScanResponseData(scanData);
    adv->enableScanResponse(true);
    adv->setMinInterval(32);
    adv->setMaxInterval(48);
    NimBLEDevice::startAdvertising();
    Serial.printf("[FLIPPER] advertising as \"%s\", svc16=0x%04X\n", FL_ADV_NAME, FL_ADV_SVC16);
    } // end of one-time server setup

    // Four lines, nothing overlapping: title, advertised name, live status and
    // the exit hint. The previous screen stacked a hint at y=130 and the status
    // at y=136, which drew one line over the other.
    tft.fillScreen(bruceConfig.bgColor);
    drawMainBorder();
    tft.setTextSize(FM);
    tft.setTextColor(bruceConfig.priColor, bruceConfig.bgColor);
    tft.setCursor(12, 32);
    tft.println("Flipper Link");
    tft.setTextColor(TFT_WHITE, bruceConfig.bgColor);
    tft.setCursor(12, 64);
    tft.println("Flipper Vandeta");
    tft.setTextColor(TFT_DARKGREY, bruceConfig.bgColor);
    tft.setCursor(12, 136);
    tft.println(flRemoteMode ? "ESC: stop link" : "ESC to stop");

    uint32_t lastDraw = 0;
    uint8_t lastPct = 0xFF, lastState = 0xFF;
    while (!check(EscPress)) {
        // A D-pad key from the app: hand the screen back to the firmware menus
        // and keep the BLE server up, so the next keys drive the normal UI.
        if (flPendingKey != 0xFF) break;
        if (millis() - lastDraw > 700) {
            lastDraw = millis();
            if (flBatLevel && flBatState) {
                uint8_t pct = (uint8_t)getBattery(), state = isCharging() ? 0x30 : 0x00;
                if (pct != lastPct) {
                    lastPct = pct;
                    flBatLevel->setValue(&pct, 1);
                    if (flConnected) flBatLevel->notify();
                }
                if (state != lastState) {
                    lastState = state;
                    flBatState->setValue(&state, 1);
                    if (flConnected) flBatState->notify();
                }
            }
            tft.fillRect(12, 92, tftWidth - 24, 20, bruceConfig.bgColor);
            tft.setCursor(12, 92);
            tft.setTextColor(flConnected ? TFT_GREEN : TFT_ORANGE, bruceConfig.bgColor);
            tft.println(flConnected ? "Connected" : "Waiting for app...");
        }
        vTaskDelay(pdMS_TO_TICKS(60));
    }

    if (flPendingKey != 0xFF) {
        // Leave the page, keep the link: the app's remote is now the keypad.
        // The physical path (ESC on the device) still falls through to the
        // teardown below, which is also how a remote session is stopped later:
        // open the page again and press ESC.
        const uint8_t key = flPendingKey;
        flPendingKey = 0xFF;
        flRemoteMode = true;
        Serial.printf("[FLIPPER] remote mode: page closed, key=%u\n", (unsigned)key);
        returnToMenu = true;
        flInjectKey(key);
        return;
    }

    // A live session must not be killed by closing the page: the app is mid
    // handshake right after pairing and a local terminate looks like a failure
    // to it. Drop to remote mode and keep the server up instead.
    if (flConnected || flBonded) {
        flRemoteMode = true;
        Serial.printf("[FLIPPER] page closed, link stays up (connected=%d)\n", (int)flConnected);
        returnToMenu = true;
        return;
    }
    Serial.printf("[FLIPPER] teardown: exit page, stopping link\n");
    NimBLEDevice::getAdvertising()->stop();
    flConnected = false;
    flRxBuf.clear();
    if (flRxLock != nullptr) {
        if (xSemaphoreTake(flRxLock, pdMS_TO_TICKS(50)) == pdTRUE) {
            flRxPending.clear();
            xSemaphoreGive(flRxLock);
        }
    }
    flOutFrame.clear();
    flOutQ.clear();
    flOutQBytes = 0;
    flTx = nullptr;
    flFlow = nullptr;
    flRpc = nullptr;
    flBatLevel = nullptr;
    flBatState = nullptr;
    flServer = nullptr;
    flRemoteMode = false;
    flStreaming = false;
    if (flScreenTaskHandle != nullptr) {
        vTaskDelete(flScreenTaskHandle);
        flScreenTaskHandle = nullptr;
    }
    stopBLEStack();
    // The mutex is kept, not deleted: deleting one the host task might be
    // pending on is how a teardown crashes. It is reused by the next session.
    returnToMenu = true;
}
