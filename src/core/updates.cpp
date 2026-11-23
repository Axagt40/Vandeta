#include "updates.h"
#include "core/config.h"
#include "core/dev/build_info.h"
#include "core/display.h"
#include "core/i18n.h"       // i18n() for the update prompt
#include "core/mykeyboard.h" // check()/SelPress/EscPress for the update prompt
#include "core/sd_functions.h"
#include "core/wifi/wifi_common.h"
#include <ArduinoJson.h>
#include <HTTPClient.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <esp_heap_caps.h>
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
    // 512 rather than 2048: every byte mbedTLS takes out of internal DRAM is a
    // byte the TLS record writes cannot use, and the asset transfer failed in
    // send_ssl_data / data_to_read while ~12 KB of internal was still the
    // largest block. Small handshake buffers are cheap in PSRAM.
    if (n * size >= 512) {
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
static const char *UPD_API = "https://api.github.com/repos/Axagt40/Vandeta/releases?per_page=2";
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
    String binUrl;
    String binDigest; // lowercase hex, no "sha256:" prefix
    size_t binSize = 0;
    String sdUrl;
    String sdDigest;
    size_t sdSize = 0;
    bool sdAvailable = false;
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
static bool updNotesNameThisBuild(const String &notes) {
    if (notes.length() == 0) return false;
    String id = String(vndBuildId());
    if (id.length() == 0) return false;
    return notes.indexOf(id) >= 0;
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
            displayTextLine("Downloading " + String(pct >= 0 ? String(pct) + "%" : String(written / 1024) + " KB"));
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
            displayTextLine("Download interrupted - retrying");
            delay(2500);
        }
    }
    WiFi.setSleep(true);
    displayError("Download failed - try again", true);
    return false;
}

// The menus run on the Arduino loop task and leave ~2 KB of stack free (measured
// with uxTaskGetStackHighWaterMark). A TLS client, an HTTPClient and the 1 KB
// copy buffer do not fit in that, and the board crashed right after the download
// handshake. The transfer therefore runs on a dedicated worker task with its own
// 8 KB stack; the UI task only waits for the flag.
struct UpdDownloadJob {
    const String *url;
    const String *path;
    const String *sha;
    size_t size;
    bool ok;
    volatile bool done;
};

static void updDownloadTask(void *arg) {
    UpdDownloadJob *job = (UpdDownloadJob *)arg;
    job->ok = updDownloadWorker(*job->url, *job->path, *job->sha, job->size);
    job->done = true;
    vTaskDelete(nullptr);
}

static bool updDownload(const String &url, const String &path, const String &expectSha, size_t expectSize) {
    UpdDownloadJob job{&url, &path, &expectSha, expectSize, false, false};
    if (xTaskCreate(updDownloadTask, "upd_dl", 8192, &job, 3, nullptr) != pdPASS) {
        Serial.println("[UPD] worker task failed, downloading inline");
        return updDownloadWorker(url, path, expectSha, expectSize);
    }
    uint32_t start = millis();
    // Long enough for three full attempts on a slow link (one run measured
    // ~90 s for 5 MB), short enough that a wedged transfer still returns.
    while (!job.done && millis() - start < 480000) vTaskDelay(pdMS_TO_TICKS(50));
    return job.done && job.ok;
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

static bool updFetchRelease(ReleaseInfo &out) {
    HTTPClient http;
    WiFiClientSecure client;
    if (!updHttpBegin(http, client, UPD_API)) {
        displayError("Cannot reach GitHub", true);
        return false;
    }
    http.addHeader("Accept", "application/vnd.github+json");
    int code = http.GET();
    Serial.printf("[UPD] http=%d size=%d\n", code, http.getSize());
    if (code != HTTP_CODE_OK) {
        http.end();
        displayError("GitHub answered " + String(code), true);
        return false;
    }

    // Parsed straight off the TLS stream with a filter: the raw release list is
    // tens of kilobytes and a String of that size does not fit next to the TLS
    // state, while the filtered document is a few hundred bytes.
    // The whole assets array is kept (a handful of small objects per release);
    // a nested-index filter is where the first attempt lost them and reported
    // "No release with vandeta.bin" for a perfectly valid response.
    JsonDocument doc;
    JsonDocument filter;
    // `filter[0]["key"] = true` does NOT describe an array element here: on a
    // null document the index creates an object member, the filter then matches
    // nothing and the list comes back empty (measured: releases=0, array=0).
    // Adding the element object explicitly is what ArduinoJson expects.
    JsonObject filterRelease = filter.add<JsonObject>();
    filterRelease["tag_name"] = true;
    filterRelease["name"] = true;
    filterRelease["draft"] = true;
    // Kept for the same-version test below. Bodies are ~10 KB each and there
    // are two releases, so the parsed document grows by that much; the raw
    // response already carried them, the filter just stopped throwing them away.
    filterRelease["body"] = true;
    JsonObject filterAsset = filterRelease["assets"].to<JsonArray>().add<JsonObject>();
    filterAsset["name"] = true;
    filterAsset["size"] = true;
    filterAsset["digest"] = true;
    filterAsset["browser_download_url"] = true;
    // Read the body into a PSRAM buffer first. ArduinoJson's Stream reader treats
    // a momentary read()==0 (packet gap) as end of input, which is what produced
    // "IncompleteInput" on a 200 response; a paced loop that only stops when the
    // peer closes the connection does not race the radio. 32 KB covers five
    // releases plus their assets.
    const size_t kMaxBody = 65536;
    char *body = (char *)heap_caps_malloc(kMaxBody, MALLOC_CAP_SPIRAM);
    if (body == nullptr) {
        http.end();
        displayError("Out of memory reading releases", true);
        return false;
    }
    size_t got = 0;
    WiFiClient *stream = http.getStreamPtr();
    uint32_t lastByte = millis();
    while (got < kMaxBody - 1 && millis() - lastByte < 12000) {
        int avail = stream->available();
        if (avail > 0) {
            size_t want = (size_t)avail;
            if (want > kMaxBody - 1 - got) want = kMaxBody - 1 - got;
            size_t rd = stream->readBytes(body + got, want);
            if (rd) {
                got += rd;
                lastByte = millis();
            }
        } else {
            if (!http.connected()) break;
            delay(2);
        }
    }
    http.end();
    body[got] = 0;
    Serial.printf("[UPD] body=%u starts=%02X%02X\n", (unsigned)got, (uint8_t)body[0], got > 1 ? (uint8_t)body[1] : 0);
    if (got && body[0] != '[' && body[0] != '{') got = updDechunk(body, got);

    DeserializationError err = deserializeJson(doc, body, got, DeserializationOption::Filter(filter));
    heap_caps_free(body);
    if (err) {
        Serial.printf("[UPD] json error: %s\n", err.c_str());
        displayError("Cannot read the release list", true);
        return false;
    }

    JsonArray list = doc.as<JsonArray>();
    Serial.printf(
        "[UPD] releases=%u array=%d heap=%u\n",
        (unsigned)list.size(),
        (int)doc.is<JsonArray>(),
        (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL)
    );
    for (JsonObject rel : list) {
        if (rel["draft"] | false) continue;
        JsonObject binAsset;
        for (JsonObject asset : rel["assets"].as<JsonArray>()) {
            if (String(asset["name"].as<const char *>()) == "vandeta.bin") binAsset = asset;
        }
        if (binAsset.isNull()) continue;

        out.valid = true;
        out.tag = rel["tag_name"].as<const char *>() ? rel["tag_name"].as<const char *>() : "";
        out.name = rel["name"].as<const char *>() ? rel["name"].as<const char *>() : out.tag;
        // Answered here and dropped, never stored on the struct: a 10 KB
        // String that outlives the check is what made the download fail.
        String notes = rel["body"].as<const char *>() ? rel["body"].as<const char *>() : "";
        out.notesNameThisBuild = updNotesNameThisBuild(notes);
        out.version = updVersionOf(out.tag);
        out.binUrl = binAsset["browser_download_url"].as<const char *>();
        out.binDigest = updHexDigest(String(binAsset["digest"] | ""));
        out.binSize = binAsset["size"] | 0;

        for (JsonObject asset : rel["assets"].as<JsonArray>()) {
            String name = asset["name"].as<const char *>() ? asset["name"].as<const char *>() : "";
            if (name == "sd_files.tar") {
                out.sdAvailable = true;
                out.sdUrl = asset["browser_download_url"].as<const char *>();
                out.sdDigest = updHexDigest(String(asset["digest"] | ""));
                out.sdSize = asset["size"] | 0;
            }
        }
        return true;
    }
    displayError("No release with vandeta.bin", true);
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
    displayTextLine("SD file update found");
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

    displayTextLine("Extracting SD files...");
    int n = updExtractTar(dst, "sd_files/");
    SD.remove(dst);
    if (n < 0) displayError("Extract failed", true);
    else displaySuccess("SD files updated: " + String(n) + " files", true);
}

 // --- firmware --------------------------------------------------------------

static void updDownloadFirmware(const ReleaseInfo &rel, bool newer) {
    if (!updEnsureDir()) {
        displayError("No SD card", true);
        return;
    }
    if (!updEnoughSpace(rel.binSize)) {
        displayError("No space on SD card", true);
        return;
    }

    String safeTag = rel.tag;
    safeTag.replace("/", "-");
    String dst = String(UPD_DIR) + "/" + safeTag + ".bin";
    if (!updDownload(rel.binUrl, dst, rel.binDigest, rel.binSize)) return;

    const esp_partition_t *slot = esp_ota_get_next_update_partition(nullptr);
    if (slot != nullptr) {
        // A table with an OTA slot could install here; only reachable if the
        // partition layout is changed, so it is a plain, honest branch.
        displayInfo("Downloaded to " + dst, true);
    } else {
        displaySuccess("Saved " + dst, false);
        displayWarning("No OTA partition: flash it over USB (Install page)", true);
    }
    (void)newer;
}

 // --- menu ------------------------------------------------------------------

/// The update prompt: "Update found", what it is, how big, and the two keys
/// that decide. SELECT downloads and verifies the image; BACK leaves without
/// writing anything. Drawn directly instead of through loopOptions() so the
/// question reads as one prompt instead of a two-row menu.
static bool updConfirmUpdate(const ReleaseInfo &rel, bool rebuild) {
    // One line the console can assert without reading the panel: the prompt's
    // title, release and the size it shows.
    Serial.printf("[UPD] prompt: Update found %s %u bytes\n", rel.tag.c_str(), (unsigned)rel.binSize);
    drawMainBorder(true);
    tft.setTextDatum(TC_DATUM);
    tft.setTextColor(bruceConfig.priColor, bruceConfig.bgColor);
    tft.setTextSize(2);
    tft.drawString(i18n("Update found"), tftWidth / 2, 30);

    tft.setTextSize(1);
    tft.setTextColor(bruceConfig.secColor, bruceConfig.bgColor);
    tft.drawString(rel.tag + (rebuild ? String(" (rebuild)") : String()), tftWidth / 2, 56);

    tft.setTextColor(bruceConfig.priColor, bruceConfig.bgColor);
    tft.drawString(i18n("Update now?"), tftWidth / 2, 78);
    tft.drawString(String(i18n("Size")) + ": " + updHumanSize(rel.binSize), tftWidth / 2, 94);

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

void updatesMenu() {
    if (!updHaveWifi()) {
        displayError("No WiFi connection", true);
        return;
    }

    displayTextLine("Checking for updates...");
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
        displaySuccess("Latest version installed: " + current, false);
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
