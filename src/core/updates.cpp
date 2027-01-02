#include "updates.h"
#include "core/config.h"
#include "core/dev/build_info.h"
#include "core/display.h"
#include "core/i18n.h"       // i18n() for the update prompt
#include "core/mykeyboard.h" // check()/SelPress/EscPress for the update prompt
#include "core/radio_mem.h"
#include "core/sd_functions.h"
#include "core/wifi/wifi_common.h"
#include "modules/ble/ble_common.h"
#include <ArduinoJson.h>
#include <HTTPClient.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <esp_heap_caps.h>
#include <esp_wifi.h>
#include <esp_ota_ops.h>
#include <globals.h>
#include <mbedtls/sha256.h>

 // --- mbedTLS allocator, PSRAM for the big buffers ---------------------------
// The framework's mbedTLS is built with CONFIG_MBEDTLS_EXTERNAL_MEM_ALLOC=n, so
// every buffer is heap_caps_calloc(MALLOC_CAP_INTERNAL). With Wi-Fi up this board
// has ~47 KB internal free, and mbedtls_ssl_setup() fails allocating its in/out
// records: "(-32512) SSL - Memory allocation failed" before the handshake, while
// 8 MB of PSRAM sit unused. platformio.ini adds -Wl,--wrap= for these two
// symbols, so mbedTLS's calls land here; heap_caps_free() releases either kind.
extern "C" void *__real_esp_mbedtls_mem_calloc(size_t n, size_t size);
extern "C" void __real_esp_mbedtls_mem_free(void *ptr);

extern "C" void *__wrap_esp_mbedtls_mem_calloc(size_t n, size_t size) {
    // 64 rather than 2048 (and 512 before that): every byte mbedTLS takes out of
    // internal DRAM is a byte the TLS record writes cannot use. 512 still left
    // the Menu path short - Config > Updates reached the handshake with 23,003 B
    // internal free and answered HTTPClient -5 in esp-aes three times in a row,
    // while the same fetch from the console (`upd check`) started at 24,527 B and
    // succeeded. The small allocations below 512 B (the AES contexts) are not
    // DMA buffers, so PSRAM is a valid home for them; only the fallback runs in
    // internal DRAM now.
    if (n * size >= 64) {
        void *p = heap_caps_calloc(n, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (p != nullptr) return p;
    }
    return __real_esp_mbedtls_mem_calloc(n, size);
}

extern "C" void __wrap_esp_mbedtls_mem_free(void *ptr) { heap_caps_free(ptr); }

// The repository this firmware is published from. The web flasher reads the
// same project, so a release that page can install is a release this page can
// download.
static const char *UPD_REPO = "Axagt40/Vandeta";
// Two releases is enough to still find one with a vandeta.bin if the newest is
// a notes-only release. The list is sorted newest first and, unlike
// /releases/latest, includes pre-releases - which is what 1.5-pre is.
// Each entry is ~20 KB of GitHub metadata, so more than this overflows the PSRAM
// body buffer before the JSON is complete.
// Four, not one: the list is not in publication order (measured 2026-12-05:
// vandeta-1.5 came back ahead of the newer vandeta-1.6-pre), so the newest has
// to be chosen from the entries rather than taken from the top. Four keeps the
// body (~44 KB with the release notes) well inside the 96 KB buffer.
static const char *UPD_API = "https://api.github.com/repos/Axagt40/Vandeta/releases?per_page=4";
static const char *UPD_DIR = "/updates";

struct ReleaseInfo {
    bool valid = false;
    String tag;
    String name;
    String version;
    // The notes are read once, for this flag, and then dropped: keeping the
    // ~10 KB of them alive through the download starved the TLS handshake
    // (measured: internal free 25,995, largest block 7,156 -> `dl http=-2`).
    bool notesNameThisBuild = false;
    // The build this release's image was cut from (`nogit-YYYYMMDD-HHMMSS`),
    // read out of the same notes scan as the flag above. The prompt puts it on
    // screen so a board that keeps offering an update says WHICH build it is
    // offering - the tag alone cannot answer that, every rebuild keeps it.
    String releaseBuild;
    String binUrl;
    String binDigest; // lowercase hex, no "sha256:" prefix
    size_t binSize = 0;
    String sdUrl;
    String sdDigest;
    size_t sdSize = 0;
    bool sdAvailable = false;
    // The app-only image, when the release carries one. A merged image
    // (bootloader + partition table + app) cannot be written into an app slot -
    // the app would land at the wrong offset - so an installable update has to
    // come from this asset, not from `vandeta.bin`.
    String appUrl;
    String appDigest;
    size_t appSize = 0;
    bool appAvailable = false;
};

 // --- small helpers ---------------------------------------------------------

static String updVersionOf(const String &tag) {
    // "vandeta-1.5-pre" -> "1.5"; the suffix is not part of the number.
    int i = 0;
    while (i < (int)tag.length() && !isDigit(tag[i])) i++;
    String out;
    while (i < (int)tag.length() && (isDigit(tag[i]) || tag[i] == '.')) out += tag[i++];
    return out;
}

/// Compare two dotted versions numerically. Returns >0 when a is newer.
static int updCompareVersions(const String &a, const String &b) {
    int ia = 0, ib = 0;
    while (ia < (int)a.length() || ib < (int)b.length()) {
        long na = 0, nb = 0;
        while (ia < (int)a.length() && a[ia] != '.') {
            if (isDigit(a[ia])) na = na * 10 + (a[ia] - '0');
            ia++;
        }
        while (ib < (int)b.length() && b[ib] != '.') {
            if (isDigit(b[ib])) nb = nb * 10 + (b[ib] - '0');
            ib++;
        }
        if (na != nb) return na > nb ? 1 : -1;
        if (ia < (int)a.length()) ia++;
        if (ib < (int)b.length()) ib++;
    }
    return 0;
}

/// Does this release's notes name the build running on the board?
///
/// The tag only carries the version (`vandeta-1.5-pre` -> 1.5), so a rebuilt
/// release of the same version compares equal and read as "already installed" -
/// exactly what happened the first time 1.5-pre was republished with a fixed
/// image. The notes name the build their image was cut from, so containment of
/// this image's own build ID is the tie-breaker: our build in the notes means
/// the board already runs this image, any other build means a rebuild to fetch.
///
/// Answered from the RAW response, inside that release's own object: the notes
/// are ~10 KB per release, and keeping two of them in the JSON document is what
/// made the parse fail with NoMemory on this board. `body` is the dechunked,
/// NUL-terminated list, so this release's object runs from its tag to the next
/// one's tag.
/// True when p holds `nogit-YYYYMMDD-HHMMSS` whole.
static bool updIsBuildIdAt(const char *p, size_t remaining) {
    if (remaining < 21) return false;
    if (memcmp(p, "nogit-", 6) != 0) return false;
    for (int i = 6; i < 14; i++)
        if (!isdigit((unsigned char)p[i])) return false;
    if (p[14] != '-') return false;
    for (int i = 15; i < 21; i++)
        if (!isdigit((unsigned char)p[i])) return false;
    return true;
}

/// The build id the release's notes name, i.e. the build its image came from.
/// The notes are ~10 KB, so this is answered from the raw response inside this
/// release's own object, exactly like the flag below. The newest update section
/// is prepended, so the first id in the object is the one for the current image.
static void updBuildInNotesRaw(const char *body, const String &tag, String &out) {
    out = "";
    if (!body || tag.length() == 0) return;
    String needle = "\"tag_name\":\"" + tag + "\"";
    const char *start = strstr(body, needle.c_str());
    if (!start) return;
    const char *next = strstr(start + needle.length(), "\"tag_name\"");
    size_t span = next ? (size_t)(next - start) : strlen(start);
    if (span > 65536) span = 65536;
    for (size_t i = 0; i + 21 <= span; i++) {
        if (updIsBuildIdAt(start + i, span - i)) {
            out = String(start + i).substring(0, 21);
            return;
        }
    }
}

static bool updNotesNameThisBuildRaw(const char *body, const String &tag) {
    if (!body || tag.length() == 0) return false;
    String id = String(vndBuildId());
    if (id.length() == 0) return false;
    String needle = "\"tag_name\":\"" + tag + "\"";
    const char *start = strstr(body, needle.c_str());
    if (!start) return false;
    const char *next = strstr(start + needle.length(), "\"tag_name\"");
    size_t span = next ? (size_t)(next - start) : strlen(start);
    if (span > 65536) span = 65536; // bounded: never search across the whole list
    for (size_t i = 0; i + id.length() <= span; i++) {
        if (memcmp(start + i, id.c_str(), id.length()) == 0) return true;
    }
    return false;
}

static String updHexDigest(const String &digest) {
    String d = digest;
    int colon = d.indexOf(':');
    if (colon >= 0) d = d.substring(colon + 1);
    d.toLowerCase();
    return d;
}

static bool updHaveWifi() {
    if (WiFi.status() == WL_CONNECTED) return true;
    // The same picker the WiFi page uses: it scans, lists the networks and
    // connects to the one selected (stored credentials are tried first).
    displayTextLine("Scanning WiFi networks...");
    wifiConnectMenu(WIFI_MODE_STA);
    return WiFi.status() == WL_CONNECTED;
}

static bool updEnsureDir() {
    if (!setupSdCard()) return false;
    if (!SD.exists(UPD_DIR)) SD.mkdir(UPD_DIR);
    return SD.exists(UPD_DIR);
}

static bool updEnoughSpace(size_t need) {
    if (!setupSdCard()) return false;
    uint64_t total = SD.totalBytes();
    uint64_t used = SD.usedBytes();
    uint64_t freeBytes = total > used ? total - used : 0;
    // One megabyte of headroom: a card that fills to the last sector fails
    // mid-write, which leaves a truncated download behind.
    return freeBytes > (uint64_t)need + (1024ULL * 1024ULL);
}

static String updHumanSize(size_t bytes) {
    char buf[24];
    snprintf(buf, sizeof(buf), "%.1f MB", bytes / 1048576.0);
    return String(buf);
}

// What the TLS path itself needs, in internal DRAM. The large mbedTLS records
// are wrapped into PSRAM above, so what has to fit here is the small handshake
// pieces plus lwIP's own buffers. Both numbers sit far below the measured
// working state of this board (~16 KB free with a ~16 KB largest block right
// after the association), so they only catch a board that really has nothing.
static const size_t UPD_TLS_MIN_INTERNAL_FREE = 12 * 1024;
static const size_t UPD_TLS_MIN_INTERNAL_BLOCK = 4 * 1024;
// The handshake needs more than the floor to actually succeed: measured on this
// board, TLS completed with 26,356 B free and failed inside esp-aes with
// "Failed to allocate memory" (HTTPClient -5) at 16,560 B. The old comfort
// threshold sat at 24 KB, which is ABOVE the normal post-association heap
// (measured 19,871 B at `TLS start` on a successful fetch), so every transient
// fetch failure on an associated board was reported as "Not enough RAM to
// update". Only the measured floor decides the message now; anything above it
// is reported as what it is - a release list that could not be read.

/// Release BLE / a stale WebUI / a promiscuous capture, then decide from the
/// numbers this path needs.
///
/// wifiEnsureRadioMem() answers a different question - "is there a 15 KB
/// contiguous DMA block to bring Wi-Fi UP?" - and by the time an update runs the
/// driver is already up and owns that memory. Measured on build 135602 right
/// after the association: internal free 26,443 B, largest DMA block 16,372 B.
/// That is 1,012 B above the bring-up threshold, so one I2S DMA set, a scan or
/// the WebUI was enough to make it answer "no" and show `Not enough RAM to
/// update` on a board that could fetch the list and install the image. Run it
/// for the memory it releases, and judge the state by what TLS needs.
static bool updEnsureRadioMem() {
    const size_t freeBefore = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    const bool wifiGate = wifiEnsureRadioMem();
    size_t freeNow = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    size_t blockNow = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);
    // wifiEnsureRadioMem() returns at once when the Wi-Fi driver is already up,
    // so a board that reached the updater over an association never had BLE, the
    // WebUI or a promiscuous capture released here. Those are the usual holders
    // of the last internal blocks the TLS handshake needs, so reclaim them when
    // the numbers are below what TLS actually needs before refusing the update.
    if (freeNow < UPD_TLS_MIN_INTERNAL_FREE || blockNow < UPD_TLS_MIN_INTERNAL_BLOCK) {
        stopBLEStack();
        cleanlyStopWebUiForWiFiFeature();
        esp_wifi_set_promiscuous(false);
        esp_wifi_set_promiscuous_rx_cb(NULL);
        vTaskDelay(pdMS_TO_TICKS(200));
        freeNow = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
        blockNow = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);
    }
    Serial.printf(
        "[UPD] mem: wifiGate=%d internal free=%u (was %u) largest=%u psram=%u\n",
        (int)wifiGate,
        (unsigned)freeNow,
        (unsigned)freeBefore,
        (unsigned)blockNow,
        (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM)
    );
    return freeNow >= UPD_TLS_MIN_INTERNAL_FREE && blockNow >= UPD_TLS_MIN_INTERNAL_BLOCK;
}

static bool updHttpBegin(
    HTTPClient &http, WiFiClientSecure &client, const String &url, bool followRedirects = true,
    bool http10 = true
) {
    // Arduino's NetworkClientSecure only starts a handshake when it has either a
    // CA, the (not attached by default) bundle or insecure mode; without one it
    // returns -1 before touching the socket, which is the "GitHub answered -1"
    // seen on the board. The project's other HTTPS calls (Wigle, Cast) also run
    // insecure; the artifact itself is still authenticated by the release's
    // SHA-256 digest in updDownload().
    client.setInsecure();
    client.setHandshakeTimeout(25);
    client.setTimeout(20);
    http.setFollowRedirects(followRedirects ? HTTPC_STRICT_FOLLOW_REDIRECTS : HTTPC_DISABLE_FOLLOW_REDIRECTS);
    http.setTimeout(20000);
    http.setReuse(false);
    // HTTP/1.0 keeps the body unchunked, which is what lets ArduinoJson read
    // http.getStream() directly instead of materialising a ~35 KB String. With
    // HTTP/1.1 the stream is chunk-framed, the parse stops at the first chunk
    // header and the release list comes back empty.
    http.useHTTP10(http10);
    Serial.printf(
        "[UPD] TLS start: internal free=%u largest=%u psram free=%u\n",
        (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
        (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
        (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM)
    );
    return http.begin(client, url);
}

/// Stream a URL to a file, hashing as it goes. Returns false and removes the
/// partial file on any error, including a digest mismatch.
/// One transfer attempt: 1 = saved and verified, 0 = retryable (handshake,
/// connection or a short body), -1 = fatal with the reason already on screen.
static int updDownloadOnce(const String &url, const String &path, const String &expectSha, size_t expectSize) {
    // The card is mounted here, on the transfer task, and not before the task
    // exists: mounting it first takes the largest contiguous internal-DRAM block
    // - the block the 16 KB task stack has to come from. That ordering was the
    // whole reason the download task could not be created ("largest=18420" after
    // the mount), which then surfaced as the retry loop.
    if (!updEnsureDir()) {
        displayError("No SD card", true);
        return -1;
    }
    if (!updEnoughSpace(expectSize)) {
        displayError("No space on SD card", true);
        return -1;
    }
    HTTPClient http;
    WiFiClientSecure client;
    Serial.printf(
        "[UPD] dl begin stack=%u internal=%u largest=%u\n",
        (unsigned)uxTaskGetStackHighWaterMark(nullptr),
        (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
        (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL)
    );
    // One TLS session: HTTPClient follows GitHub's 302 to the signed asset host.
    // The asset request uses HTTP/1.1, which is what the release-assets host
    // answers natively (its 200 carries a content-length, so getSize() is still
    // the real length, and the read loop below handles the body). The JSON list
    // stays on HTTP/1.0 because that path needs an unchunked body for its raw
    // buffer; pinning the *asset* request to 1.0 is what produced the
    // intermittent `written=0` / `send_ssl_data` failures here.
    if (!updHttpBegin(http, client, url, true, false)) {
        Serial.println("[UPD] dl begin failed");
        return 0;
    }
    http.addHeader("Connection", "close");
    int code = http.GET();
    Serial.printf(
        "[UPD] dl http=%d len=%d internal=%u\n",
        code,
        http.getSize(),
        (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL)
    );
    if (code != HTTP_CODE_OK) {
        http.end();
        return 0;
    }

    int len = http.getSize();
    if (expectSize && len > 0 && (size_t)len != expectSize) {
        http.end();
        Serial.println("[UPD] dl size changed");
        return 0;
    }

    File f = SD.open(path, FILE_WRITE);
    if (!f) {
        http.end();
        displayError("Cannot write to SD card", true);
        return -1;
    }
    Serial.printf("[UPD] dl file open ok\n");

    mbedtls_sha256_context sha;
    mbedtls_sha256_init(&sha);
    mbedtls_sha256_starts(&sha, 0);

    WiFiClient *stream = http.getStreamPtr();
    // A blocking read may legitimately take longer than the client default; the
    // loop below decides when the transfer is really dead (idle window).
    stream->setTimeout(15000);
    uint8_t buf[1024];
    size_t written = 0;
    int lastPct = -1;
    uint32_t lastDraw = 0;
    uint32_t idleSince = millis();
    // Read until the advertised length is in, not until connected() is false:
    // the CDN closes the moment the last body byte is queued, so connected()
    // can already be false while a full RX buffer is still waiting to be read -
    // that is exactly the `written=0` seen against a 200 with the right length.
    // An idle timeout ends a genuine stall; a short body still fails the length
    // and digest checks below.
    while (len < 0 || written < (size_t)len) {
        size_t avail = stream->available();
        if (!avail) {
            // A close can arrive while the last records are still being
            // decrypted, so a false "not connected" gets a short grace period
            // before it is believed.
            if (!http.connected() && millis() - idleSince > 1500) break;
            if (millis() - idleSince > 20000) {
                Serial.println("[UPD] dl stalled");
                break;
            }
            delay(2);
            continue;
        }
        size_t chunk = avail < sizeof(buf) ? avail : sizeof(buf);
        size_t n = stream->readBytes(buf, chunk);
        if (n == 0) {
            // 0 is a read timeout, not the end of the body: on this link a TLS
            // record can pause for more than a second (measured: the transfer
            // broke at 62 KB and reported the 5 MB body as short). Keep going
            // until the idle window expires.
            if (millis() - idleSince > 20000) {
                Serial.println("[UPD] dl read timeout");
                break;
            }
            delay(5);
            continue;
        }
        idleSince = millis();
        if (f.write(buf, n) != (size_t)n) {
            f.close();
            SD.remove(path);
            http.end();
            mbedtls_sha256_free(&sha);
            displayError("SD write failed - card full?", true);
            return -1;
        }
        mbedtls_sha256_update(&sha, buf, n);
        written += n;
        int pct = (len > 0) ? (int)((written * 100) / len) : -1;
        if (pct != lastPct && pct >= 0 && pct % 10 == 0) {
            Serial.printf("[UPD] dl %d%% (%u B)\n", pct, (unsigned)written);
        }
        if (pct != lastPct && (millis() - lastDraw > 150)) {
            displayTextLine(i18n("Downloading ") + String(pct >= 0 ? String(pct) + "%" : String(written / 1024) + " KB"));
            lastPct = pct;
            lastDraw = millis();
        }
    }
    f.close();
    http.end();

    uint8_t digest[32];
    mbedtls_sha256_finish(&sha, digest);
    mbedtls_sha256_free(&sha);

    if (expectSize && written != expectSize) {
        // The socket closed mid-body. The bytes on the card are a prefix of the
        // image, so a retry starts from a clean file rather than resuming.
        Serial.printf("[UPD] dl short: written=%u expected=%u\n", (unsigned)written, (unsigned)expectSize);
        SD.remove(path);
        return 0;
    }
    if (expectSha.length() == 64) {
        String hex;
        for (int i = 0; i < 32; i++) {
            char b[3];
            snprintf(b, sizeof(b), "%02x", digest[i]);
            hex += b;
        }
        if (hex != expectSha) {
            SD.remove(path);
            displayError("Checksum mismatch - file deleted", true);
            return -1;
        }
    }
    return 1;
}

/// A 5 MB pull through the board's TLS session into a vfat card fails in ways
/// that are worth another go: the handshake returns -2 when internal DRAM is
/// fragmented, and a body can stop short when the Wi-Fi link hiccups. Three
/// attempts, each trashing the partial file first; the release digest makes a
/// restart safe (a half-written image never gets mistaken for the real one).
static bool updDownloadWorker(const String &url, const String &path, const String &expectSha, size_t expectSize) {
    // Modem sleep puts the radio to sleep between beacons; a 5 MB TLS body then
    // stalls in exactly the way that truncated the first attempt at 62 KB.
    // Wi-Fi stays up for the whole transfer anyway, so the sleep is pointless
    // here; it is restored on the way out.
    WiFi.setSleep(false);
    const int kAttempts = 3;
    for (int attempt = 1; attempt <= kAttempts; attempt++) {
        int result = updDownloadOnce(url, path, expectSha, expectSize);
        if (result > 0) {
            WiFi.setSleep(true);
            return true;
        }
        if (result < 0) {
            WiFi.setSleep(true);
            return false;
        }
        Serial.printf("[UPD] attempt %d did not finish\n", attempt);
        SD.remove(path);
        if (attempt < kAttempts) {
            displayTextLine(i18n("Download interrupted - retrying"));
            delay(2500);
        }
    }
    WiFi.setSleep(true);
    displayError(i18n("Download failed - try again"), true);
    return false;
}

// The menus run on the Arduino loop task and leave ~2 KB of stack free (measured
// with uxTaskGetStackHighWaterMark). A TLS client, an HTTPClient and the 1 KB
// copy buffer do not fit in that, and the board crashed right after the download
// handshake. The transfer therefore runs on a dedicated worker task with its own
// 8 KB stack; the UI task only waits for the flag.
/// The transfer runs on the calling task: the loop task for the Config menu, the
/// console task for the `upd` verb. It cannot have a stack of its own - measured
/// on this board at download time internal DRAM had 21,951 B free but only
/// 7,156 B in one piece, so xTaskCreate() for 16 KB and for 12 KB both failed and
/// the 10 KB that did fit left 5,976 B, not enough for the handshake: every
/// attempt ended in http=-11 (GET timeout) and the screen showed "Download
/// interrupted - retrying" three times. That is the reported bug, and the crash
/// was the old fallback running the handshake on the loop task's ~2 KB stack.
///
/// The fix is in the board .ini: -DARDUINO_LOOP_STACK_SIZE=24576 sizes the loop
/// task at boot, the one moment internal DRAM is still one big block, so the menu
/// path now has room to handshake in place. The console path already had it (the
/// release fetch does the same handshake on that task and succeeds).
static bool updDownload(const String &url, const String &path, const String &expectSha, size_t expectSize) {
    Serial.printf("[UPD] dl on caller, stack headroom=%u\n", (unsigned)uxTaskGetStackHighWaterMark(nullptr));
    return updDownloadWorker(url, path, expectSha, expectSize);
}

 // --- GitHub ----------------------------------------------------------------

/// Undo HTTP chunked transfer framing in place. GitHub answers the API with
/// "Transfer-Encoding: chunked" even to an HTTP/1.0 request (size=-1, body
/// starting with a hex length line), and HTTPClient only de-chunks through its
/// own read path - not for the raw stream this code buffers.
static size_t updDechunk(char *buf, size_t n) {
    size_t in = 0, out = 0;
    while (in < n) {
        size_t size = 0;
        int digits = 0;
        while (in < n && isxdigit((unsigned char)buf[in])) {
            char c = buf[in++];
            size = size * 16 + (isdigit((unsigned char)c) ? (size_t)(c - '0') : (size_t)(tolower(c) - 'a' + 10));
            digits++;
        }
        if (!digits) break;
        while (in < n && buf[in] != '\n') in++;
        in++;
        if (size == 0) break;
        if (in + size > n) size = n - in;
        memmove(buf + out, buf + in, size);
        out += size;
        in += size;
        while (in < n && (buf[in] == '\r' || buf[in] == '\n')) in++;
    }
    buf[out] = 0;
    return out;
}

/// Read the response body into `body` until the peer closes or the idle window
/// expires. A chunked GitHub body can pause for seconds between release objects;
/// the 12 s window this used to have gave up mid-JSON and handed a truncated
/// document to the parser, which is the "Cannot read the release list" report.
static size_t updReadChunkedBody(HTTPClient &http, WiFiClient *stream, char *body, size_t cap) {
    size_t got = 0;
    uint32_t lastByte = millis();
    while (got < cap - 1) {
        int avail = stream->available();
        if (avail > 0) {
            size_t want = (size_t)avail;
            if (want > cap - 1 - got) want = cap - 1 - got;
            size_t rd = stream->readBytes(body + got, want);
            if (rd) {
                got += rd;
                lastByte = millis();
            }
        } else {
            if (!http.connected()) break;
            if (millis() - lastByte > 20000) {
                Serial.println("[UPD] list read stalled");
                break;
            }
            delay(2);
        }
    }
    body[got] = 0;
    return got;
}

/// Last HTTPClient code seen by the list fetch; -1..-N means the client itself
/// failed. Only used to pick the message once the retries are spent.
static int updLastHttpCode = 0;

/// 1 = a release was parsed, 0 = the body was incomplete (worth a retry),
/// -2 = a transient client/TLS failure (also worth a retry), -1 = fatal, with
/// the reason already on screen.
static int updFetchReleaseOnce(ReleaseInfo &out) {
    // The raw list is tens of kilobytes; it lives in PSRAM, and the JSON document
    // is built from it after the TLS client is gone.
    const size_t kMaxBody = 96 * 1024;
    char *body = (char *)heap_caps_malloc(kMaxBody, MALLOC_CAP_SPIRAM);
    if (body == nullptr) body = (char *)malloc(kMaxBody);
    if (body == nullptr) {
        displayError("Out of memory reading releases", true);
        return -1;
    }

    size_t got = 0;
    {
        // The TLS client lives in this scope on purpose. Its mbedTLS records are
        // tens of kilobytes of internal DRAM, and the JSON document used to be
        // built while they were still allocated - the parse then failed with
        // NoMemory ("Cannot read the release list") even though the fetch itself
        // had worked. Freeing the client first is the fix.
        HTTPClient http;
        WiFiClientSecure client;
        if (!updHttpBegin(http, client, UPD_API)) {
            heap_caps_free(body);
            // No connection, no answer: the next attempt can succeed, so this
            // is transient rather than a reason to end the check here.
            updLastHttpCode = -1;
            return -2;
        }
        http.addHeader("Accept", "application/vnd.github+json");
        int code = http.GET();
        Serial.printf("[UPD] http=%d size=%d\n", code, http.getSize());
        if (code != HTTP_CODE_OK) {
            http.end();
            heap_caps_free(body);
            // A negative code is HTTPClient's own failure; on this board the
            // common one is the TLS stack: with ~16 KB internal free the AES
            // driver cannot allocate and the client reports -5, which used to be
            // shown as if GitHub had answered - and it ended the check outright,
            // so a board that had just rebooted from an OTA (measured: 23,623 B
            // internal free, esp-aes "Failed to allocate memory") told its owner
            // "Not enough RAM to update" while the same fetch answered a second
            // later. The heap state moves, so this is retried; the message is
            // only shown when the retries are spent.
            if (code < 0) {
                Serial.printf(
                    "[UPD] fetch failed with %d at internal free=%u\n",
                    code,
                    (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL)
                );
                updLastHttpCode = code;
                return -2;
            }
            displayError("GitHub answered " + String(code), true);
            return -1;
        }
        got = updReadChunkedBody(http, http.getStreamPtr(), body, kMaxBody);
        http.end();
    }

    Serial.printf(
        "[UPD] body=%u starts=%02X%02X\n",
        (unsigned)got,
        (uint8_t)body[0],
        got > 1 ? (uint8_t)body[1] : 0
    );
    if (got == 0) {
        heap_caps_free(body);
        return 0;
    }

    const bool chunked = body[0] != '[' && body[0] != '{';
    if (chunked) {
        // GitHub answers chunked even to an HTTP/1.0 request. A complete transfer
        // ends with the zero-length chunk; without it the buffer holds half a
        // document and parsing it can only produce a bogus error.
        static const char kTerminator[] = "0\r\n\r\n";
        const size_t termLen = sizeof(kTerminator) - 1;
        if (got < termLen || memcmp(body + got - termLen, kTerminator, termLen) != 0) {
            Serial.printf("[UPD] list body truncated at %u B\n", (unsigned)got);
            heap_caps_free(body);
            return 0;
        }
        got = updDechunk(body, got);
    } else if (got >= kMaxBody - 1) {
        Serial.println("[UPD] list body exceeded the buffer");
        heap_caps_free(body);
        return 0;
    }

    // Parsed with a filter, and the release notes are NOT part of the document:
    // two ~10 KB bodies cost more internal DRAM than the parse had left, and the
    // one question they answer (is this build named in THIS release?) is answered
    // from the raw text below instead.
    JsonDocument doc;
    JsonDocument filter;
    JsonObject filterRelease = filter.add<JsonObject>();
    filterRelease["tag_name"] = true;
    filterRelease["name"] = true;
    filterRelease["draft"] = true;
    filterRelease["published_at"] = true; // newest-wins selection, not list order
    JsonObject filterAsset = filterRelease["assets"].to<JsonArray>().add<JsonObject>();
    filterAsset["name"] = true;
    filterAsset["size"] = true;
    filterAsset["digest"] = true;
    filterAsset["browser_download_url"] = true;

    DeserializationError err = deserializeJson(doc, body, got, DeserializationOption::Filter(filter));
    if (err) {
        Serial.printf("[UPD] json error: %s (%u B)\n", err.c_str(), (unsigned)got);
        heap_caps_free(body);
        return 0;
    }

    JsonArray list = doc.as<JsonArray>();
    Serial.printf(
        "[UPD] releases=%u array=%d heap=%u\n",
        (unsigned)list.size(),
        (int)doc.is<JsonArray>(),
        (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL)
    );
    // Pick the newest release that actually carries an image, by publication
    // time. Taking the first entry used to work while the list happened to be
    // newest-first; it is not (vandeta-1.5 sorts above the newer vandeta-1.6-pre
    // in this repository), and a board would then sit on an older release while
    // a newer one was never offered. ISO-8601 timestamps compare as strings.
    JsonObject newest;
    const char *newestPublished = "";
    for (JsonObject rel : list) {
        if (rel["draft"] | false) continue;
        bool hasBin = false;
        for (JsonObject asset : rel["assets"].as<JsonArray>()) {
            if (String(asset["name"].as<const char *>()) == "vandeta.bin") {
                hasBin = true;
                break;
            }
        }
        if (!hasBin) continue;
        const char *published = rel["published_at"] | "";
        if (newest.isNull() || strcmp(published, newestPublished) > 0) {
            newest = rel;
            newestPublished = published;
        }
    }

    if (!newest.isNull()) {
        JsonObject rel = newest;
        JsonObject binAsset;
        for (JsonObject asset : rel["assets"].as<JsonArray>()) {
            if (String(asset["name"].as<const char *>()) == "vandeta.bin") binAsset = asset;
        }
        out.valid = true;
        out.tag = rel["tag_name"].as<const char *>() ? rel["tag_name"].as<const char *>() : "";
        out.name = rel["name"].as<const char *>() ? rel["name"].as<const char *>() : out.tag;
        out.notesNameThisBuild = updNotesNameThisBuildRaw(body, out.tag);
        updBuildInNotesRaw(body, out.tag, out.releaseBuild);
        out.version = updVersionOf(out.tag);
        out.binUrl = binAsset["browser_download_url"].as<const char *>();
        out.binDigest = updHexDigest(String(binAsset["digest"] | ""));
        out.binSize = binAsset["size"] | 0;

        for (JsonObject asset : rel["assets"].as<JsonArray>()) {
            String name = asset["name"].as<const char *>() ? asset["name"].as<const char *>() : "";
            if (name == "vandeta-app.bin") {
                out.appAvailable = true;
                out.appUrl = asset["browser_download_url"].as<const char *>();
                out.appDigest = updHexDigest(String(asset["digest"] | ""));
                out.appSize = asset["size"] | 0;
            }
            if (name == "sd_files.tar") {
                out.sdAvailable = true;
                out.sdUrl = asset["browser_download_url"].as<const char *>();
                out.sdDigest = updHexDigest(String(asset["digest"] | ""));
                out.sdSize = asset["size"] | 0;
            }
        }
        heap_caps_free(body);
        return 1;
    }
    heap_caps_free(body);
    displayError("No release with vandeta.bin", true);
    return -1;
}

/// One retry on an incomplete body: a truncated list is a network event, not a
/// reason to tell the owner the release list cannot be read.
static bool updFetchRelease(ReleaseInfo &out) {
    // A truncated body (0) and a client/TLS failure (-2) both get another
    // attempt: the second kind is what an OTA-rebooted board hits while its
    // heap is still settling, and a retry is much better than telling the owner
    // the update server is unreachable. A list that parses but carries no
    // vandeta.bin (-1) is final - it says so and returns.
    for (int attempt = 1; attempt <= 3; attempt++) {
        int result = updFetchReleaseOnce(out);
        if (result > 0) return true;
        if (result < 0 && result != -2) return false;
        Serial.printf(
            "[UPD] release list attempt %d %s\n", attempt, result == 0 ? "incomplete" : "transient failure"
        );
        if (attempt < 3) {
            displayTextLine(i18n("Retrying the release list..."));
            delay(1500);
            // Reclaim before the next TLS attempt: a failed handshake can leave
            // fragments, and releasing BLE/WebUI here gives the retry the best
            // chance without a reboot.
            updEnsureRadioMem();
        }
    }
    const bool belowFloor =
        heap_caps_get_free_size(MALLOC_CAP_INTERNAL) < UPD_TLS_MIN_INTERNAL_FREE ||
        heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) < UPD_TLS_MIN_INTERNAL_BLOCK;
    if (updLastHttpCode < 0 && belowFloor) {
        displayError(i18n("Not enough RAM to update"), true);
    } else {
        displayError("Cannot read the release list", true);
    }
    return false;
}

 // --- SD pack ---------------------------------------------------------------

/// Plain ustar reader: 512-byte header, name/size/typeflag, file bodies padded
/// to 512. Plain tar avoids a decompression dependency, and a release can
 /// publish it with one `tar -cf sd_files.tar -C. sd_files`.
static int updExtractTar(const String &path, const String &destPrefix) {
    File tar = SD.open(path, FILE_READ);
    if (!tar) return -1;

    int written = 0;
    uint8_t hdr[512];
    while (tar.read(hdr, 512) == 512) {
        bool empty = true;
        for (int i = 0; i < 512; i++)
            if (hdr[i] != 0) {
                empty = false;
                break;
            }
        if (empty) break;

        char nameBuf[101];
        memcpy(nameBuf, hdr, 100);
        nameBuf[100] = 0;
        String name = nameBuf;

        // Skip pax/long-name records rather than mis-reading the next block as
        // a path; this pack is generated with short paths on purpose.
        char type = (char)hdr[156];
        long size = strtol((char *)hdr + 124, nullptr, 8);

        if (name.startsWith("./")) name = name.substring(2);
        if (name.startsWith(destPrefix)) name = name.substring(destPrefix.length());
        if (name.startsWith("/") || name.indexOf("..") >= 0) {
            tar.seek(tar.position() + ((size + 511) / 512) * 512);
            continue;
        }

        if (type == '5' || (name.length() && name[name.length() - 1] == '/')) {
            String dir = "/" + name;
            while (dir.endsWith("/")) dir.remove(dir.length() - 1);
            if (dir.length() > 1) SD.mkdir(dir);
        } else if (type == '0' || type == 0) {
            String out = "/" + name;
            int slash = out.lastIndexOf('/');
            if (slash > 0) {
                String parent = out.substring(0, slash);
                // Create every level; SD.mkdir is not recursive.
                for (int p = 1; p <= (int)parent.length(); p++) {
                    if (p == (int)parent.length() || parent[p] == '/') {
                        String piece = parent.substring(0, p);
                        if (piece.length() > 1) SD.mkdir(piece);
                    }
                }
            }
            File f = SD.open(out, FILE_WRITE);
            if (f) {
                uint8_t buf[512];
                long left = size;
                while (left > 0) {
                    size_t want = left > (long)sizeof(buf) ? sizeof(buf) : (size_t)left;
                    size_t got = tar.read(buf, want);
                    if (!got) break;
                    f.write(buf, got);
                    left -= got;
                }
                f.close();
                written++;
            }
            long pad = ((size + 511) / 512) * 512 - size;
            if (pad > 0) tar.seek(tar.position() + pad);
        } else {
            tar.seek(tar.position() + ((size + 511) / 512) * 512);
        }
    }
    tar.close();
    return written;
}

static void updDownloadSdPack(const ReleaseInfo &rel) {
    displayTextLine(i18n("SD file update found"));
    std::vector<Option> opts = {
        {"Update SD files (" + updHumanSize(rel.sdSize) + ")", []() {}},
        {"Skip",                                              []() {}},
    };
    int pick = loopOptions(opts, MENU_TYPE_SUBMENU, "SD file update found - update it too?");
    if (pick != 0) return;

    if (!updEnoughSpace(rel.sdSize)) {
        displayError("No space on SD card", true);
        return;
    }
    if (!updEnsureDir()) {
        displayError("No SD card", true);
        return;
    }

    String dst = String(UPD_DIR) + "/sd_files.tar";
    if (!updDownload(rel.sdUrl, dst, rel.sdDigest, rel.sdSize)) return;

    displayTextLine(i18n("Extracting SD files..."));
    int n = updExtractTar(dst, "sd_files/");
    SD.remove(dst);
    if (n < 0) displayError("Extract failed", true);
    else displaySuccess("SD files updated: " + String(n) + " files", true);
}

 // --- firmware --------------------------------------------------------------

/// Stream a downloaded, digest-checked app image into the spare OTA slot.
///
/// The write is all-or-nothing: esp_ota_begin() hands back a handle for one
/// partition, esp_ota_end() verifies the image's own checksum, and only then
/// does the bootloader get pointed at it. A failure anywhere leaves the running
/// slot untouched, so a bad download can never make the board unbootable.
static bool updInstallOta(const String &path, const esp_partition_t *slot) {
    File f = SD.open(path, FILE_READ);
    if (!f) {
        Serial.printf("[UPD] ota: cannot open %s\n", path.c_str());
        return false;
    }
    const size_t size = f.size();
    if (size == 0 || size > slot->size) {
        Serial.printf("[UPD] ota: %u B does not fit slot %s (%u B)\n", (unsigned)size, slot->label, (unsigned)slot->size);
        f.close();
        return false;
    }

    esp_ota_handle_t handle = 0;
    esp_err_t err = esp_ota_begin(slot, size, &handle);
    if (err != ESP_OK) {
        Serial.printf("[UPD] ota begin failed: %d\n", (int)err);
        f.close();
        return false;
    }

    static uint8_t buf[4096];
    size_t written = 0;
    bool ok = true;
    while (written < size) {
        size_t n = f.read(buf, sizeof(buf));
        if (n == 0) {
            ok = false;
            break;
        }
        if (esp_ota_write(handle, buf, n) != ESP_OK) {
            ok = false;
            break;
        }
        written += n;
        if ((written % (512 * 1024)) < sizeof(buf)) {
            Serial.printf("[UPD] ota %u/%u\n", (unsigned)written, (unsigned)size);
        }
    }
    f.close();

    if (!ok) {
        esp_ota_abort(handle);
        Serial.println("[UPD] ota write failed");
        return false;
    }
    err = esp_ota_end(handle);
    if (err != ESP_OK) {
        Serial.printf("[UPD] ota end failed: %d\n", (int)err);
        return false;
    }
    if (esp_ota_set_boot_partition(slot) != ESP_OK) {
        Serial.println("[UPD] ota set boot failed");
        return false;
    }
    Serial.printf("[UPD] ota installed %u B into %s, boot partition set\n", (unsigned)size, slot->label);
    return true;
}

/// Stream the app image from the release straight into the spare OTA slot.
///
/// This is the install path, and it deliberately never touches the SD card.
/// Mounting it costs ~16 KB of internal DRAM in DMA buffers and leaves the heap
/// fragmented *before* the handshake: measured on the board, internal free went
/// 34,395 -> 16,451 and the largest block 18,420 -> 7,156, after which GET() died
/// in send_ssl_data (http=-2) on all three attempts - the "Download interrupted"
/// the owner saw. Going straight to flash also stops leaving a 5 MB image on the
/// card for a transfer that already verified.
///
/// The write is all-or-nothing: the boot partition is switched only after the
/// whole image arrived and its SHA-256 matched the release digest, so a bad
/// transfer cannot make the board unbootable.
/// Stream the app image into the spare slot, resuming after a stall.
///
/// The transfer is the part that had to be made reliable: an all-or-nothing
/// implementation threw away the whole 5 MB when the link hiccupped at 2 MB, so
/// two hiccups in a row failed the update (measured 2/4 successes on this link,
/// before Wi-Fi modem sleep was pinned awake). The OTA handle now stays open
/// across connections and each retry asks the asset host for the rest of the body
/// with a Range request - the host answers 206 with "content-range", verified from
/// the host side - so a stall costs the bytes in flight rather than the image. A
/// host that ignores Range and answers 200 is handled too: the bytes already in
/// flash are skipped on the way past.
///
/// Nothing is switched until every byte arrived and the SHA-256 matches the
/// release digest, so a bad transfer can never make the board unbootable.
static bool updInstallFromUrlWorker(
    const String &url, const String &expectSha, size_t expectSize, const esp_partition_t *slot
) {
    esp_ota_handle_t handle = 0;
    if (esp_ota_begin(slot, expectSize ? expectSize : OTA_SIZE_UNKNOWN, &handle) != ESP_OK) {
        Serial.println("[UPD] ota: begin failed");
        return false;
    }

    mbedtls_sha256_context sha;
    mbedtls_sha256_init(&sha);
    mbedtls_sha256_starts(&sha, 0);

    size_t written = 0;
    size_t total = expectSize;
    int stalls = 0;
    const int kMaxStalls = 8;
    static uint8_t buf[1024];

    while (total == 0 || written < total) {
        HTTPClient http;
        WiFiClientSecure client;
        if (!updHttpBegin(http, client, url, true, false)) {
            Serial.printf("[UPD] ota: connect failed at %u\n", (unsigned)written);
            if (++stalls > kMaxStalls) break;
            delay(1500);
            continue;
        }
        http.addHeader("Connection", "close");
        if (written) http.addHeader("Range", "bytes=" + String((unsigned long)written) + "-");
        int code = http.GET();
        int len = http.getSize();
        Serial.printf(
            "[UPD] ota http=%d len=%d at=%u internal=%u\n",
            code,
            len,
            (unsigned)written,
            (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL)
        );
        if (code != 200 && code != 206) {
            http.end();
            if (++stalls > kMaxStalls) break;
            delay(1500);
            continue;
        }
        // 200 on a resume means the host ignored Range: skip what is already written.
        size_t skip = (code == 200 && written) ? written : 0;
        if (total == 0) {
            total = (size_t)(len > 0 ? len : 0) + skip;
            if (total == 0) {
                http.end();
                if (++stalls > kMaxStalls) break;
                delay(1500);
                continue;
            }
        }

        WiFiClient *stream = http.getStreamPtr();
        stream->setTimeout(15000);
        uint32_t idleSince = millis();
        uint32_t lastDraw = 0;
        while (written < total) {
            size_t avail = stream->available();
            if (!avail) {
                // A close can arrive while the last records are still being
                // decrypted; a genuine stall ends the connection attempt and the
                // Range resume above picks it up from here.
                if (!http.connected() && millis() - idleSince > 1500) break;
                if (millis() - idleSince > 20000) break;
                delay(2);
                continue;
            }
            size_t chunk = avail < sizeof(buf) ? avail : sizeof(buf);
            size_t n = stream->readBytes(buf, chunk);
            if (n == 0) {
                if (millis() - idleSince > 20000) break;
                delay(5);
                continue;
            }
            idleSince = millis();
            size_t off = 0;
            if (skip) {
                size_t drop = skip < n ? skip : n;
                skip -= drop;
                off = drop;
            }
            size_t put = n - off;
            if (put > total - written) put = total - written;
            if (put) {
                if (esp_ota_write(handle, buf + off, put) != ESP_OK) {
                    Serial.println("[UPD] ota: write failed");
                    http.end();
                    mbedtls_sha256_free(&sha);
                    esp_ota_abort(handle);
                    return false;
                }
                mbedtls_sha256_update(&sha, buf + off, put);
                written += put;
                if (millis() - lastDraw > 200) {
                    displayTextLine(i18n("Installing ") + String((int)((written * 100) / total)) + "%");
                    lastDraw = millis();
                }
            }
        }
        const bool done = (written >= total);
        http.end();
        if (done) break;
        if (++stalls > kMaxStalls) break;
        Serial.printf("[UPD] ota: stalled at %u/%u, resuming\n", (unsigned)written, (unsigned)total);
        displayTextLine(i18n("Resuming at ") + String(written / 1024) + " KB");
        delay(1000);
    }

    uint8_t digest[32];
    mbedtls_sha256_finish(&sha, digest);
    mbedtls_sha256_free(&sha);
    Serial.printf("[UPD] ota got %u/%u\n", (unsigned)written, (unsigned)total);

    if (total == 0 || written != total) {
        esp_ota_abort(handle);
        return false;
    }
    if (expectSha.length() == 64) {
        String hex;
        for (int i = 0; i < 32; i++) {
            char b[3];
            snprintf(b, sizeof(b), "%02x", digest[i]);
            hex += b;
        }
        if (hex != expectSha) {
            esp_ota_abort(handle);
            displayError("Checksum mismatch - nothing installed", true);
            return false;
        }
    }
    if (esp_ota_end(handle) != ESP_OK) {
        Serial.println("[UPD] ota: end failed");
        return false;
    }
    if (esp_ota_set_boot_partition(slot) != ESP_OK) {
        Serial.println("[UPD] ota: set boot failed");
        return false;
    }
    const esp_partition_t *boot = esp_ota_get_boot_partition();
    Serial.printf(
        "[UPD] ota installed %u B into %s, boot partition set to %s\n",
        (unsigned)written,
        slot->label,
        boot ? boot->label : "?"
    );
    return true;
}

/// Hold the radio awake for the whole transfer, then let it sleep again.
///
/// With modem sleep on, the radio naps between beacons and a 5 MB body stalls:
/// in a 3-run stress test one run died at exactly 65,536 B while the other two
/// - same build, same link - streamed the whole image in one burst. The file path
/// had this guard from the start, and the streaming path needs it more, since it
/// cannot resume and a stall costs a whole attempt.
static bool updInstallFromUrl(
    const String &url, const String &expectSha, size_t expectSize, const esp_partition_t *slot
) {
    // A BLE feature used earlier in this boot leaves the NimBLE host holding the
    // internal, DMA-capable RAM the TLS handshake needs: the transfer then fails
    // with MBEDTLS_ERR_SSL_ALLOC_FAILED (-32512) before a byte is written, even
    // though the update itself is fine. Give that memory back first - the same
    // helper the Wi-Fi attacks use (BLE + a stale WebUI + a promiscuous capture).
    if (!updEnsureRadioMem()) {
        displayError(i18n("Not enough RAM to update"), true);
        return false;
    }
    WiFi.setSleep(false);
    const bool ok = updInstallFromUrlWorker(url, expectSha, expectSize, slot);
    WiFi.setSleep(true);
    return ok;
}

static void updDownloadFirmware(const ReleaseInfo &rel, bool newer) {
    // No SD access before updDownload(): the mount happens inside the transfer
    // task so the task stack can still be allocated (see updDownloadOnce).

    // Install when there is a spare OTA slot AND the release carries the app
    // image. Otherwise fall back to saving the merged image, which still has to
    // be written over USB at 0x0.
    const esp_partition_t *slot = esp_ota_get_next_update_partition(nullptr);
    const bool canInstall = slot != nullptr && rel.appAvailable;
    const String url = canInstall ? rel.appUrl : rel.binUrl;
    const String digest = canInstall ? rel.appDigest : rel.binDigest;
    const size_t size = canInstall ? rel.appSize : rel.binSize;

    String safeTag = rel.tag;
    safeTag.replace("/", "-");
    // Kept on the card either way: a failed install can then be retried, or the
    // same file flashed from a PC without downloading it again.
    String dst = String(UPD_DIR) + "/" + safeTag + (canInstall ? "-app.bin" : ".bin");
    if (canInstall) {
        // Straight from the URL into the slot, three attempts, each starting
        // from a clean slot: esp_ota_abort() on failure leaves the running image
        // alone, so a retry is always safe.
        for (int attempt = 1; attempt <= 3; attempt++) {
            if (updInstallFromUrl(url, digest, size, slot)) {
                displaySuccess("Updated to " + rel.tag, true);
                delay(800);
                ESP.restart();
            }
            Serial.printf("[UPD] install attempt %d did not finish\n", attempt);
            if (attempt < 3) {
                displayTextLine(i18n("Update interrupted - retrying"));
                delay(2500);
            }
        }
        displayError(i18n("Update failed - nothing changed"), true);
        return;
    }

    if (!updDownload(url, dst, digest, size)) return;

    displaySuccess(i18n("Saved ") + dst, false);
    if (slot == nullptr) displayWarning(i18n("No OTA partition: flash it over USB (Install page)"), true);
    else displayWarning(i18n("Release has no app image: flash it over USB"), true);
    (void)newer;
}

 // --- menu ------------------------------------------------------------------

/// The update prompt: "Update found", what it is, how big, and the two keys
/// that decide. SELECT downloads and verifies the image; BACK leaves without
/// writing anything. Drawn directly instead of through loopOptions() so the
/// question reads as one prompt instead of a two-row menu.
static bool updConfirmUpdate(const ReleaseInfo &rel, bool rebuild) {
    // One line the console can assert without reading the panel: the prompt's
    // title, release, build and the size it shows.
    Serial.printf(
        "[UPD] prompt: Update found %s build=%s %u bytes\n",
        rel.tag.c_str(),
        rel.releaseBuild.length() ? rel.releaseBuild.c_str() : "?",
        (unsigned)rel.binSize
    );
    drawMainBorder(true);
    tft.setTextDatum(TC_DATUM);
    tft.setTextColor(bruceConfig.priColor, bruceConfig.bgColor);
    tft.setTextSize(2);
    tft.drawString(i18n("Update found"), tftWidth / 2, 30);

    tft.setTextSize(1);
    tft.setTextColor(bruceConfig.secColor, bruceConfig.bgColor);
    tft.drawString(rel.tag + (rebuild ? String(" (rebuild)") : String()), tftWidth / 2, 52);

    // Which build the release was cut from: the line that tells a board stuck
    // on "update found" whether it is being offered the image it already runs.
    tft.drawString(
        String(i18n("Build")) + ": " +
            (rel.releaseBuild.length() ? rel.releaseBuild : String(i18n("not named"))),
        tftWidth / 2,
        66
    );

    tft.setTextColor(bruceConfig.priColor, bruceConfig.bgColor);
    tft.drawString(i18n("Update now?"), tftWidth / 2, 84);
    tft.drawString(String(i18n("Size")) + ": " + updHumanSize(rel.binSize), tftWidth / 2, 98);

    tft.setTextDatum(MC_DATUM);
    tft.setTextColor(TFT_GREEN, bruceConfig.bgColor);
    tft.drawString("SELECT  " + i18n("Update"), tftWidth / 4, tftHeight - 16);
    tft.setTextColor(TFT_RED, bruceConfig.bgColor);
    tft.drawString("BACK  " + i18n("Cancel"), tftWidth * 3 / 4, tftHeight - 16);

    while (true) {
        if (check(SelPress)) return true;
        if (check(EscPress)) return false;
        delay(10);
    }
}

// True when we booted as the dual-boot "home" (the custom launcher's TEST
// partition). In that mode the OTA self-update would write a neighbouring OTA
// slot - which holds another installed firmware - so it must be refused.
static bool runningAsDualBootHome() {
    const esp_partition_t *p = esp_ota_get_running_partition();
    return p && p->subtype == ESP_PARTITION_SUBTYPE_APP_TEST;
}

void updatesMenu() {
    if (runningAsDualBootHome()) {
        displayError(i18n("Update off in dual-boot (would overwrite a slot)"), true);
        return;
    }
    // Free BLE / a stale WebUI / a promiscuous capture BEFORE the association,
    // while that memory is still worth having: it is also the block the Wi-Fi
    // bring-up below needs. This used to run after updHaveWifi(), where the
    // driver already held its own DMA and the guard sat 1 KB above its
    // threshold - the "Not enough RAM to update" report.
    if (!updEnsureRadioMem()) {
        displayError(i18n("Not enough RAM to update"), true);
        return;
    }

    if (!updHaveWifi()) {
        displayError(i18n("No WiFi connection"), true);
        return;
    }

    displayTextLine(i18n("Checking for updates..."));
    ReleaseInfo rel;
    if (!updFetchRelease(rel)) return;

    String current = updVersionOf(String(vndVersion()));
    const int cmp = updCompareVersions(rel.version, current);
    // Same version is not the same image: a rebuild of an existing tag has to
    // be offered too, otherwise a re-uploaded 1.5-pre never reaches a board
    // that already carries 1.5-pre.
    const bool rebuild = (cmp == 0) && !rel.notesNameThisBuild;
    bool newer = cmp > 0 || rebuild;
    Serial.printf(
        "[UPD] current=%s release=%s cmp=%d rebuild=%d build=%s\n",
        current.c_str(),
        rel.version.c_str(),
        cmp,
        (int)rebuild,
        vndBuildId()
    );

    // Nothing to install: say so, hold the line for a moment and leave the
    // menu instead of asking the user to pick "Back" from a one-item list.
    if (!newer) {
        displaySuccess(i18n("Latest version installed: ") + current, false);
        delay(2500);
        returnToMenu = true;
        return;
    }

    // The prompt names the release, says how big the download is and asks the
    // question; SELECT accepts, BACK declines. The old two-row menu needed a
    // key press just to look at the choice and then another to confirm.
    if (!updConfirmUpdate(rel, rebuild)) {
        Serial.println("[UPD] update declined");
        return;
    }

    updDownloadFirmware(rel, newer);
    // The optional SD payload pack belongs to the same release, so it is asked
    // only after the image itself was fetched.
    if (rel.sdAvailable) updDownloadSdPack(rel);
}

 // --- headless entry point ---------------------------------------------------

/// The same fetch/download/install path the Config menu runs, with the two key
/// presses skipped, reporting through Serial only.
///
/// The panel menus ignore injected keys (a `nav up` repeated fifteen times
/// leaves `active` untouched), so this is the only way to exercise the updater
/// from the host - and therefore the only way to see the `[UPD]` trace of a
/// failing transfer instead of guessing from the screen.
/// Associate with the stored network. The menu path opens the Wi-Fi picker
/// (updHaveWifi); a headless run has no picker, so it uses the credentials
/// already in NVS - which is exactly what the user's own run starts from - and
/// gives the association 25 s before declaring failure.
static bool updHeadlessWifi() {
    if (WiFi.status() == WL_CONNECTED) return true;
    WiFi.mode(WIFI_STA);
    WiFi.begin();
    uint32_t t0 = millis();
    while (WiFi.status() != WL_CONNECTED && millis() - t0 < 25000) delay(250);
    Serial.printf("[UPD] wifi=%d ip=%s\n", (int)WiFi.status(), WiFi.localIP().toString().c_str());
    return WiFi.status() == WL_CONNECTED;
}

/// Fetch the release list only, and print what it found (console `upd check`).
/// This is the instrument for the "cannot read the release list" report: it runs
/// exactly the fetch and installs nothing, so a board carrying a newer build is
/// not downgraded by a test.
void updatesCheck() {
    Serial.println("[UPD] check start");
    if (!updHeadlessWifi()) {
        Serial.println("[UPD] check: no wifi");
        return;
    }
    if (!updEnsureRadioMem()) {
        Serial.println("[UPD] check: not enough RAM");
        displayError(i18n("Not enough RAM to update"), true);
        return;
    }
    ReleaseInfo rel;
    if (!updFetchRelease(rel)) {
        Serial.println("[UPD] check: fetch failed");
        return;
    }
    Serial.printf(
        "[UPD] check: tag=%s ver=%s build=%s app=%d appSize=%u mergedSize=%u notesThisBuild=%d "
        "heap=%u psram=%u\n",
        rel.tag.c_str(),
        rel.version.c_str(),
        rel.releaseBuild.length() ? rel.releaseBuild.c_str() : "?",
        (int)rel.appAvailable,
        (unsigned)rel.appSize,
        (unsigned)rel.binSize,
        (int)rel.notesNameThisBuild,
        (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
        (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM)
    );
}

void updatesHeadless() {
    Serial.println("[UPD] headless start");
    if (runningAsDualBootHome()) {
        Serial.println("[UPD] headless: skipped (dual-boot home, would overwrite a slot)");
        return;
    }
    if (!updHeadlessWifi()) {
        Serial.println("[UPD] headless: no wifi");
        return;
    }
    if (!updEnsureRadioMem()) {
        Serial.println("[UPD] headless: not enough RAM");
        displayError(i18n("Not enough RAM to update"), true);
        return;
    }
    ReleaseInfo rel;
    if (!updFetchRelease(rel)) {
        Serial.println("[UPD] headless: fetch failed");
        return;
    }
    Serial.printf(
        "[UPD] headless: tag=%s ver=%s app=%d appSize=%u mergedSize=%u\n",
        rel.tag.c_str(),
        rel.version.c_str(),
        (int)rel.appAvailable,
        (unsigned)rel.appSize,
        (unsigned)rel.binSize
    );
    updDownloadFirmware(rel, true);
    Serial.println("[UPD] headless end");
}
