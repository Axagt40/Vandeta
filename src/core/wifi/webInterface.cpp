#include "webInterface.h"
#include "core/dev/build_info.h"
#include "core/display.h"    // using displayRedStripe as error msg
#include "core/mykeyboard.h" // using keyboard when calling rename
#include "core/passwords.h"
#include "core/ram_profile.h"
#include "core/sd_functions.h" // using sd functions called to rename and manage sd files
#include "core/serialcmds.h"
#include "core/settings.h"
#include "core/utils.h"
#include "core/wifi/wifi_common.h" // using common wifisetup
#include "esp_task_wdt.h"
#include "webFiles.h"
#include <MD5Builder.h>
#include <cstddef>
#include <esp32-hal-psram.h>
#include <esp_heap_caps.h>
#include <globals.h>

File uploadFile;
FS _webFS = LittleFS;
// WiFi as a Client
const int default_webserverporthttp = 80;

// WiFi as an Access Point
IPAddress AP_GATEWAY(172, 0, 0, 1); // Gateway

AsyncWebServer *server = nullptr; // initialise webserver
const char *host = "vandeta";
String uploadFolder = "";

// Resolved once per server start by serveWebUIFile(): the built-in pages do not
// change while the server runs, and probing the card for an override on every
// asset request could block the async task for seconds on a slow SD
// transaction. While it blocked, the response already in flight stopped and
// every request behind it timed out (measured: /index.js stuck at 2,662 of
// 8,600 B, then no HTTP at all until the card answered).
static FS *webUiOverrideFs = nullptr;
static bool webUiOverrideResolved = false;
static bool mdnsRunning = false;

// Generate random token
String generateToken(int length = 24) {
    String token = "";
    const char charset[] = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";
    for (int i = 0; i < length; i++) { token += charset[random(0, sizeof(charset) - 1)]; }
    return token;
}

/**********************************************************************
**  Function: stopWebUi
**  Turn off the WebUI
**********************************************************************/
// Set when a request handler asked for the WebUI to be torn down. The update
// path calls wifiEnsureRadioMem(), which stops the WebUI when memory is tight -
// and it can be reached from /cm (`upd`), i.e. from a handler running ON the
// server's own task. Freeing the server there is a use-after-free against the
// request that is still unwinding: the crash seen when an update was started
// from the web page. The destroy is deferred to startWebUi() (UI task) instead.
static volatile bool webUiDestroyPending = false;
static TaskHandle_t webUiHttpTask = nullptr;

static void destroyWebUi() {
    if (!server) return;
    server->~AsyncWebServer();
    free(server);
    server = nullptr;
    if (mdnsRunning) {
        MDNS.end();
        mdnsRunning = false;
    }
}

void stopWebUi() {
    if (!server) {
        isWebUIActive = false;
        return;
    }
    tft.setLogging(false);
    isWebUIActive = false;
    server->end();
    if (webUiHttpTask != nullptr && xTaskGetCurrentTaskHandle() == webUiHttpTask) {
        webUiDestroyPending = true;
        Serial.println("[WEBUI] stop requested from a request handler - deferred");
        return;
    }
    destroyWebUi();
}

/**********************************************************************
**  Function: cleanlyStopWebUiForWiFiFeature
**  Cleanly stop WebUI and AP mode before starting a WiFi feature
**  This prevents WiFi mode conflicts when features need exclusive control
**********************************************************************/
void cleanlyStopWebUiForWiFiFeature() {
    // Only proceed if WebUI is active
    if (!isWebUIActive && !server) { return; }

    // Brief notification (non-blocking)
    Serial.println("Stopping WebUI for WiFi feature...");

    // Stop the WebUI
    if (server) {
        stopWebUi();
        // Give the web server time to fully shut down
        vTaskDelay(pdMS_TO_TICKS(100));
    }

    // Disconnect WiFi AP mode if it's the WebUI's AP
    // Check if we're in AP or APSTA mode (used by WebUI)
    wifi_mode_t currentMode = WiFi.getMode();
    if (currentMode == WIFI_MODE_AP || currentMode == WIFI_MODE_APSTA) {
        wifiDisconnect();
        // Give WiFi time to fully disconnect
        vTaskDelay(pdMS_TO_TICKS(250));
    }

    Serial.println("WebUI stopped, starting WiFi feature...");
}
/**********************************************************************
**  Function: loopOptionsWebUi
**  Display options to launch the WebUI
**********************************************************************/
void loopOptionsWebUi() {
    if (isWebUIActive) {
        bool opt = WiFi.getMode() - 1;
        options = {
            {"Stop WebUI", stopWebUi},
            // Foreground on purpose: this entry exists to put the address and
            // credentials on the panel, which is what the info page is for.
            {"WebUi screen", lambdaHelper(startWebUi, opt, false)}
        };
        addOptionToMainMenu();
        loopOptions(options);
        return;
    }
    options = {
        {"my Network", lambdaHelper(startWebUi, false, false)},
        {"AP mode",    lambdaHelper(startWebUi, true, false) },
    };

    loopOptions(options);
    // On fail installing will run the following line
}

/**********************************************************************
**  Function: humanReadableSize
** Make size of files human readable
** source: https://github.com/CelliesProjects/minimalUploadAuthESP32
**********************************************************************/
String humanReadableSize(uint64_t bytes) {
    if (bytes < 1024) return String(bytes) + " B";
    else if (bytes < (1024 * 1024)) return String(bytes / 1024.0) + " kB";
    else if (bytes < (1024 * 1024 * 1024)) return String(bytes / 1024.0 / 1024.0) + " MB";
    else return String(bytes / 1024.0 / 1024.0 / 1024.0) + " GB";
}

/**********************************************************************
**  Function: listFiles
**  list all of the files, if ishtml=true, return html rather than simple text
**********************************************************************/
String listFiles(FS &fs, const String &folder) {
    // log_i("Listfiles Start");
    // A folder with thousands of entries (the card root of a full SD) used to
    // return all of them: one open() per file for its size plus a 1 ms delay
    // each, on the async task that also serves /getscreen and /index.js. In that
    // case the listing took minutes and every other request timed out meanwhile -
    // the "webui is very slow" report. The cap keeps the page responsive; the
    // tail of a very large folder is simply not listed.
    const int kMaxEntries = 300;
    int listed = 0;
    String returnText = "pa:" + folder + ":0\n";
    // Serial.println("Listing files stored on SD");

    _webFS = fs;

    File root = fs.open(folder);
    uploadFolder = folder;

    while (true) {
        bool isDir;
        String fullPath = root.getNextFileName(&isDir);
        String nameOnly = fullPath.substring(fullPath.lastIndexOf("/") + 1);
        if (fullPath == "") { break; }
        // Serial.printf("Path: %s (isDir: %d)\n", fullPath.c_str(), isDir);

        if (esp_get_free_heap_size() > (String("Fo:" + nameOnly + ":0\n").length()) + 1024) {
            if (isDir) {
                // Serial.printf("Directory: %s\n", fullPath.c_str());
                returnText += "Fo:" + nameOnly + ":0\n";
            } else {
                // For files, we need to get the size, so we open the file briefly
                // Serial.printf("Opening file for size check: %s\n", fullPath.c_str());
                File file = fs.open(fullPath);
                // Serial.printf("File size: %llu bytes\n", file.size());
                if (file) {
                    returnText += "Fi:" + nameOnly + ":" + humanReadableSize(file.size()) + "\n";
                    file.close();
                }
            }
        } else break;
        if (++listed >= kMaxEntries) {
            Serial.printf("[WEBUI] listfiles: %s truncated at %d entries\n", folder.c_str(), kMaxEntries);
            break;
        }
    }
    root.close();
    // log_i("ListFiles End");
    return returnText;
}

/**********************************************************************
**  Function: checkUserWebAuth
** used by server->on functions to discern whether a user has the correct
** httpapitoken OR is authenticated by username and password
**********************************************************************/
bool checkUserWebAuth(AsyncWebServerRequest *request, bool onFailureReturnLoginPage = false) {
    // Remember which task serves HTTP: stopWebUi() must not free the server from
    // inside one of its own handlers (see webUiDestroyPending).
    webUiHttpTask = xTaskGetCurrentTaskHandle();
    if (request->hasHeader("Cookie")) {
        const AsyncWebHeader *cookie = request->getHeader("Cookie");
        String c = cookie->value();
        int idx = c.indexOf("BRUCESESSION=");
        if (idx != -1) {
            int start = idx + 13;
            int end = c.indexOf(';', start);
            if (end == -1) end = c.length();
            String token = c.substring(start, end);
            if (bruceConfig.isValidWebUISession(token)) { return true; }
        }
    }
    if (onFailureReturnLoginPage) {
        serveWebUIFile(request, "login.html", "text/html", true, login_html, login_html_size);
    } else {
        request->send(401, "text/plain", "Unauthorized");
    }
    return false;
}

/**********************************************************************
**  Function: createDirRecursive
** Create folders recursivelly
**********************************************************************/
void createDirRecursive(const String &path, FS fs) {
    String currentPath = "";
    int startIndex = 0;
    // Serial.print("Verifying folder: ");
    // Serial.println(path);

    while (startIndex < path.length()) {
        int endIndex = path.indexOf("/", startIndex);
        if (endIndex == -1) endIndex = path.length();

        currentPath += path.substring(startIndex, endIndex);
        if (currentPath.length() > 0) {
            if (!fs.exists(currentPath)) {
                fs.mkdir(currentPath);
                // Serial.print("Creating folder: ");
                // Serial.println(currentPath);
            }
        }

        if (endIndex < path.length()) { currentPath += "/"; }
        startIndex = endIndex + 1;
    }
}
/**********************************************************************
**  Function: handleUpload
** handles uploads to the filserver
**********************************************************************/
void handleUpload(
    AsyncWebServerRequest *request, String filename, size_t index, uint8_t *data, size_t len, bool final
) {
    if (checkUserWebAuth(request)) {
        if (uploadFolder == "/") uploadFolder = "";
        if (!index) {
            if (request->hasArg("password")) filename = filename + ".enc";
            // Serial.println("File: " + uploadFolder + "/" + filename);
            String relativePath = filename;
            String fullPath = uploadFolder + "/" + relativePath;
            String dirPath = fullPath.substring(0, fullPath.lastIndexOf("/"));
            if (dirPath.length() > 0) { createDirRecursive(dirPath, _webFS); }
            // Bounded: this used to loop on `goto RETRY` forever when the
            // filesystem refused the open (full or write-protected card), which
            // blocks the only web task and ends in a watchdog reboot.
            for (int tries = 0; tries < 3 && !request->_tempFile; tries++) {
                request->_tempFile = _webFS.open(uploadFolder + "/" + filename, "w");
                if (!request->_tempFile) {
                    Serial.printf(
                        "[WEBUI] upload: cannot open %s/%s\n", uploadFolder.c_str(), filename.c_str()
                    );
                    delay(20);
                }
            }
            if (!request->_tempFile) return;
        }

        if (len) {
            if (request->hasArg("password")) {
                // encryption requested
                static int chunck_no = 0;
                if (chunck_no != 0) {
                    // TODO: handle multiple chunks
                    request->send(404, "text/html", "file is too big");
                    return;
                } else chunck_no += 1;
                String enc_password = request->arg("password");
                String plaintext = String((char *)data).substring(0, len);
                String cyphertxt = encryptString(plaintext, enc_password);
                if (cyphertxt == "") { return; }
                if (request->_tempFile)
                    request->_tempFile.write((const uint8_t *)cyphertxt.c_str(), cyphertxt.length());
            } else {
                if (request->_tempFile) request->_tempFile.write(data, len);
            }
        }
        if (final) {
            // close the file handle as the upload is now done
            if (request->_tempFile) request->_tempFile.close();
        }
    }
}

void notFound(AsyncWebServerRequest *request) { request->send(404, "text/plain", "Nothing in here Sharky"); }

/**********************************************************************
**  Function: drawWebUiScreen
**  Draw information on screen of WebUI.
**********************************************************************/
void drawWebUiScreen(bool mode_ap) {
    drawMainBorderWithTitle("WebUI", true);

    String txt;
    if (!mode_ap) txt = WiFi.localIP().toString();
    else txt = WiFi.softAPIP().toString();

    int padX = 14;
    int currentY = 55;

    tft.setTextColor(bruceConfig.priColor, bruceConfig.bgColor);
    tft.setTextSize(FP);

    if (mode_ap) {
        tft.setCursor(padX, currentY);
        tft.print("Net: " + String(bruceConfig.wifiAp.ssid) + "/" + String(bruceConfig.wifiAp.pwd));
        currentY += LH * FP + 6;
    }

    tft.setCursor(padX, currentY);
    if (mdnsRunning) tft.print("Url: http://vandeta.local");
    currentY += LH * FP + 6;

    tft.setCursor(padX, currentY);
    tft.print("IP:  " + txt);
    currentY += LH * FP + 6;

    tft.setCursor(padX, currentY);
    tft.print("Usr: " + String(bruceConfig.webUI.user));
    currentY += LH * FP + 6;

    tft.setCursor(padX, currentY);
    tft.print("Pwd: " + String(bruceConfig.webUI.pwd));

    tft.setTextColor(TFT_RED, bruceConfig.bgColor);
    tft.setTextSize(FP);
    tft.drawCentreString("press Esc to stop", tftWidth / 2, tftHeight - 2 * LH * FP - 5, 1);

#if defined(HAS_TOUCH)
    TouchFooter();
#endif
}

/**********************************************************************
**  Function: color565ToWebHex
**  convert 565 color to web hex format for theme purposes
**********************************************************************/
String color565ToWebHex(uint16_t color565) {
    // Extract RGB components from 565
    uint8_t r = (color565 >> 11) & 0x1F;
    uint8_t g = (color565 >> 5) & 0x3F;
    uint8_t b = color565 & 0x1F;

    // Scale up to 8 bits
    r = (r << 3) | (r >> 2);
    g = (g << 2) | (g >> 4);
    b = (b << 3) | (b >> 2);

    char hex[8];
    snprintf(hex, sizeof(hex), "#%02X%02X%02X", r, g, b);
    return String(hex);
}

/**********************************************************************
**  Function: serveWebUIFile
**  serves files for WebUI and checks for custom WebUI files
**********************************************************************/
void serveWebUIFile(AsyncWebServerRequest *request, const String &filename, const char *contentType) {
    serveWebUIFile(request, filename, contentType, false, nullptr, 0);
}
void serveWebUIFile(
    AsyncWebServerRequest *request, const String &filename, const char *contentType, bool gzip,
    const uint8_t *originaFile, uint32_t originalFileSize
) {
    AsyncWebServerResponse *response = nullptr;
    FS *fs = NULL;
    if (!webUiOverrideResolved) {
        webUiOverrideResolved = true;
        // Vandeta: looking for /BruceWebUI must not leave the card mounted.
        // A mount costs ~16 KB of DMA-capable internal DRAM (measured: dma
        // free 12,788 -> 1,903, largest block -> 788) and that is exactly the
        // memory the Wi-Fi driver needs for a TX buffer: with it spent, the
        // 8,600 B asset's response could not transmit (tcp_output ERR_MEM) and
        // the socket parked until the host hung up.  Probe only a card that is
        // already mounted, and hand the memory straight back if we mounted it
        // ourselves for nothing.
        bool mountedHere = false;
        if (!sdcardMounted) { mountedHere = setupSdCard(); }
        if (sdcardMounted && SD.exists("/BruceWebUI")) {
            webUiOverrideFs = &SD;
        } else if (LittleFS.exists("/BruceWebUI")) {
            webUiOverrideFs = &LittleFS;
        }
        if (mountedHere && !webUiOverrideFs) { closeSdCard(); }
    }
    if (webUiOverrideFs && webUiOverrideFs->exists("/BruceWebUI/" + filename)) fs = webUiOverrideFs;
    if (fs) {
        response = request->beginResponse(*fs, "/BruceWebUI/" + filename, contentType);
    } else {
        if (filename == "theme.css") {
            String css = ":root{--color:" + color565ToWebHex(bruceConfig.priColor) +
                         ";--sec-color:" + color565ToWebHex(bruceConfig.secColor) +
                         ";--background:" + color565ToWebHex(bruceConfig.bgColor) + ";}";
            AsyncWebServerResponse *themeResponse = request->beginResponse(200, "text/css", css);
            themeResponse->addHeader("Cache-Control", "no-store, must-revalidate");
            request->send(themeResponse);
            return;
        }
        response = request->beginResponse(200, String(contentType), originaFile, originalFileSize);
        if (gzip) {
            if (!response->addHeader("Content-Encoding", "gzip")) log_e("Failed to add gzip header");
        }
    }
    // The assets are compiled into the firmware and their names never change,
    // so a browser that caches /index.css or /index.js heuristically keeps the
    // previous build's file after a flash. That is how a new index.js met an
    // old index.css and the gradient was reported missing while the JS was the
    // new one. A reflash has to be visible: never let the browser store these.
    response->addHeader("Cache-Control", "no-store, must-revalidate");
    request->send(response);
}

/**********************************************************************
**  Function: startMdnsResponder
**  Try to start mDNS only if there is enough internal heap available
**********************************************************************/
static bool startMdnsResponder() {
    RAM_LOG("before MDNS");

    // mDNS costs ~5.5 KB of internal DRAM on this board (measured: 22.4 KB
    // free -> 16.9 KB). The WebUI's sockets come from that same pool, and at
    // 16.9 KB the Wi-Fi link itself stops answering - ping 2/2 before
    // `webui -noAp`, 0/2 right after it started, before a single HTTP request.
    // The page is reachable by IP, so mDNS is the optional half; skip it when
    // starting it would leave the radio without headroom.
    const size_t internalFree = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    const size_t internalLargest = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);
    if (internalFree < 24 * 1024 || internalLargest < 12 * 1024) {
        Serial.printf(
            "[WEBUI] mDNS skipped: internal free %u, largest %u\n",
            (unsigned)internalFree,
            (unsigned)internalLargest
        );
        return false;
    }

    if (!MDNS.begin(host)) {
        RAM_LOG("MDNS failed");
        Serial.printf("Error setting up MDNS responder!\n");
        return false;
    }

    RAM_LOG("after MDNS");
    return true;
}

/**********************************************************************
**  WebUI navigator key injection
**  The press runs on its own task: the async web server must stay free to
**  answer /getscreen while a key is asserted (a 900 ms "Menu" hold used to
**  block the whole navigator).
**********************************************************************/
struct WebNavRequest {
    volatile bool *key;
    uint16_t holdMs;
};
static QueueHandle_t webNavQueue = nullptr;
static TaskHandle_t webNavTask = nullptr;

static void webNavTaskFunc(void *) {
    WebNavRequest req;
    for (;;) {
        if (!webNavQueue || !xQueueReceive(webNavQueue, &req, portMAX_DELAY)) continue;
        volatile bool *key = req.key;
        if (!key) continue;
        AnyKeyPress = true;
        SerialCmdPress = true;
        queueSyntheticPress(*key);
        unsigned long start = millis();
        while (millis() - start < req.holdMs) {
            if (!*key) break; // the UI consumed the press, release it now
            vTaskDelay(pdMS_TO_TICKS(5));
        }
        // If the screen never read it, drop the rotary step queued with it too.
        retractSyntheticPress(*key);
    }
}

static void startWebNavTask() {
    if (!webNavQueue) webNavQueue = xQueueCreate(8, sizeof(WebNavRequest));
    if (webNavQueue && !webNavTask)
        xTaskCreate(webNavTaskFunc, "web_nav", 2560, nullptr, 1, &webNavTask);
}

/**********************************************************************
**  Function: configureWebServer
**  configure web server
**********************************************************************/
void configureWebServer() {
    webUiOverrideFs = nullptr;
    webUiOverrideResolved = false;
    startWebNavTask();
    mdnsRunning = startMdnsResponder();
    DefaultHeaders::Instance().addHeader("Access-Control-Allow-Origin", "*");
    server->onNotFound(notFound);

    // Index
    server->on("/", HTTP_GET, [](AsyncWebServerRequest *request) {
        if (checkUserWebAuth(request, true)) {
            serveWebUIFile(request, "index.html", "text/html", true, index_html, index_html_size);
        }
    });

    // Login
    server->on("/login", HTTP_POST, [](AsyncWebServerRequest *request) {
        if (request->hasParam("username", true) && request->hasParam("password", true)) {
            String username = request->getParam("username", true)->value();
            String password = request->getParam("password", true)->value();

            if (username == bruceConfig.webUI.user && password == bruceConfig.webUI.pwd) {
                String token = generateToken();
                AsyncWebServerResponse *response = request->beginResponse(302);
                response->addHeader("Location", "/");
                response->addHeader("Set-Cookie", "BRUCESESSION=" + token + "; Path=/; HttpOnly");
                request->send(response);
                bruceConfig.addWebUISession(token);
                return;
            }
        }
        AsyncWebServerResponse *response = request->beginResponse(302);
        response->addHeader("Location", "/?failed");
        request->send(response);
    });

    // Logout
    server->on("/logout", HTTP_GET, [](AsyncWebServerRequest *request) {
        if (request->hasHeader("Cookie")) {
            const AsyncWebHeader *cookie = request->getHeader("Cookie");
            String c = cookie->value();
            int idx = c.indexOf("BRUCESESSION=");
            if (idx != -1) {
                int start = idx + 13;
                int end = c.indexOf(';', start);
                if (end == -1) end = c.length();
                String token = c.substring(start, end);
                bruceConfig.removeWebUISession(token);
            }
        }
        AsyncWebServerResponse *response = request->beginResponse(302);
        response->addHeader("Location", "/?loggedout");
        response->addHeader("Set-Cookie", "BRUCESESSION=0; Path=/; Expires=Thu, 01 Jan 1970 00:00:00 GMT");
        request->send(response);
    });

    // Static files
    server->on("/theme.css", HTTP_GET, [](AsyncWebServerRequest *request) {
        serveWebUIFile(request, "theme.css", "text/css");
    });
    server->on("/index.css", HTTP_GET, [](AsyncWebServerRequest *request) {
        serveWebUIFile(request, "index.css", "text/css", true, index_css, index_css_size);
    });
    server->on("/index.js", HTTP_GET, [](AsyncWebServerRequest *request) {
        serveWebUIFile(request, "index.js", "text/javascript", true, index_js, index_js_size);
    });

    // System Info
    server->on("/systeminfo", HTTP_GET, [](AsyncWebServerRequest *request) {
        if (checkUserWebAuth(request)) {
            char response_body[460];
            uint64_t LittleFSTotalBytes = LittleFS.totalBytes();
            uint64_t LittleFSUsedBytes = LittleFS.usedBytes();
            uint64_t SDTotalBytes = SD.totalBytes();
            uint64_t SDUsedBytes = SD.usedBytes();
            snprintf(
                response_body,
                sizeof(response_body),
                "{\"%s\":\"%s\",\"SD\":{\"%s\":\"%s\",\"%s\":\"%s\",\"%s\":\"%s\"},"
                "\"LittleFS\":{\"%s\":\"%s\",\"%s\":\"%s\",\"%s\":\"%s\"},"
                "\"heap\":{\"internal\":\"%u\",\"largest\":\"%u\",\"psram\":\"%u\"}}",
                "BRUCE_VERSION",
                vndVersion(),
                "free",
                humanReadableSize(SDTotalBytes - SDUsedBytes).c_str(),
                "used",
                humanReadableSize(SDUsedBytes).c_str(),
                "total",
                humanReadableSize(SDTotalBytes).c_str(),
                "free",
                humanReadableSize(LittleFSTotalBytes - LittleFSUsedBytes).c_str(),
                "used",
                humanReadableSize(LittleFSUsedBytes).c_str(),
                "total",
                humanReadableSize(LittleFSTotalBytes).c_str(),
                (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
                (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM)
            );
            request->send(200, "application/json", response_body);
        }
    });

    // Get Screen
    server->on("/getscreen", HTTP_GET, [](AsyncWebServerRequest *request) {
        if (checkUserWebAuth(request)) {
            static uint8_t *screenBinBuffer = nullptr;
            static size_t screenBinBufferSize = 0;

            if (!screenBinBuffer) {
                // +32 for the SCREEN_INFO / FRAME_STATE headers, which are
                // written on top of the entries rather than inside the cap.
                size_t desiredSize = MAX_LOG_ENTRIES * MAX_LOG_SIZE + 32;
                if (psramFound()) screenBinBuffer = static_cast<uint8_t *>(ps_malloc(desiredSize));
                if (!screenBinBuffer) screenBinBuffer = static_cast<uint8_t *>(malloc(desiredSize));
                if (!screenBinBuffer) {
                    request->send(503, "text/plain", "Insufficient memory for screen buffer");
                    return;
                }
                screenBinBufferSize = desiredSize;
            }

            // The response copies this buffer onto the heap, and the radio's
            // TX buffers come from the same internal pool: a snapshot served
            // while it is nearly gone parks the socket until the phone hangs
            // up, which is what took the whole Wi-Fi link down (ping 0/2) after
            // a few minutes of navigator use. Answer 503 instead - the page
            // retries once and keeps the frame it has.
            // 4 KB, not 10: measured on the board with a phone page and the
            // navigator open, internal free sits just under 10 KB as a matter of
            // course (the async server and the TCP stack hold the rest), so a
            // 10 KB gate refused every frame and the mirror went black. A frame
            // is 1.3 KB and the response copies it once; 4 KB leaves the copy,
            // the header and the task stacks room while still refusing when the
            // pool is genuinely gone (that is when a send parks the socket).
            if (heap_caps_get_free_size(MALLOC_CAP_INTERNAL) < 4 * 1024) {
                request->send(503, "text/plain", "low memory, retry");
                return;
            }

            // v=2: the client keeps its canvas and asks for "everything after
            // frame N" (since=<sequence>&epoch=<log run>), so this answer
            // depends on the request and cannot come from the 150 ms snapshot
            // below. The board replays only the entries newer than `since` and
            // prefixes a FRAME_STATE packet saying where the client now stands;
            // an idle screen costs a few dozen bytes instead of a full frame.
            if (request->hasArg("v") && request->arg("v") == "2") {
                static uint8_t *deltaBuffer = nullptr;
                static bool deltaBusy = false;
                if (!deltaBuffer) {
                    size_t want = MAX_LOG_ENTRIES * MAX_LOG_SIZE + 32;
                    if (psramFound()) deltaBuffer = static_cast<uint8_t *>(ps_malloc(want));
                    if (!deltaBuffer) deltaBuffer = static_cast<uint8_t *>(malloc(want));
                    if (!deltaBuffer) {
                        request->send(503, "text/plain", "Insufficient memory for screen buffer");
                        return;
                    }
                }
                // Two builds sharing this static buffer would hand the first
                // response a half-overwritten frame - the same tearing the
                // snapshot cache exists to avoid - and a delta is small enough
                // that a retry is free. Refuse instead of tearing.
                if (deltaBusy) {
                    request->send(503, "text/plain", "frames busy, retry");
                    return;
                }
                deltaBusy = true;
                uint32_t since = 0;
                uint16_t epoch = 0xFFFF; // no client state -> whole log
                if (request->hasArg("since"))
                    since = strtoul(request->arg("since").c_str(), nullptr, 10);
                if (request->hasArg("epoch"))
                    epoch = (uint16_t)strtoul(request->arg("epoch").c_str(), nullptr, 10);
                size_t deltaSize = 0;
                tft.getBinLog(deltaBuffer, deltaSize, since, epoch);
                request->send(200, "application/octet-stream", (const uint8_t *)deltaBuffer, deltaSize);
                deltaBusy = false;
                return;
            }
            // One snapshot per 150 ms at most. Auto-reload (2 s) and a manual
            // reload can overlap, and two builds sharing this static buffer
            // hand the first response a half-overwritten frame - exactly the
            // missing chunks this page was reporting. Re-sending the last
            // complete snapshot is cheap and always coherent.
            static uint32_t snapMs = 0;
            static size_t snapLen = 0;
            if (snapLen == 0 || millis() - snapMs >= 150) {
                size_t binSize = 0;
                tft.getBinLog(screenBinBuffer, binSize);
                if (binSize > screenBinBufferSize) {
                    request->send(500, "text/plain", "Screen buffer overflow");
                    return;
                }
                snapLen = binSize;
                snapMs = millis();
            }
            request->send(200, "application/octet-stream", (const uint8_t *)screenBinBuffer, snapLen);
        }
    });

    // Rename file or folder
    server->on("/rename", HTTP_POST, [](AsyncWebServerRequest *request) {
        if (checkUserWebAuth(request)) {
            if (request->hasArg("fileName") && request->hasArg("filePath")) {
                String fs = request->arg("fs").c_str();
                String fileName = request->arg("fileName").c_str();
                String filePath = request->arg("filePath").c_str();
                String filePath2 = filePath.substring(0, filePath.lastIndexOf('/') + 1) + fileName;
                // Rename the file of folder
                if (fs == "SD") {
                    if (SD.rename(filePath, filePath2))
                        request->send(200, "text/plain", filePath + " renamed to " + filePath2);
                    else request->send(200, "text/plain", "Fail renaming file.");
                } else {
                    if (LittleFS.rename(filePath, filePath2))
                        request->send(200, "text/plain", filePath + " renamed to " + filePath2);
                    else request->send(200, "text/plain", "Fail renaming file.");
                }
            }
        }
    });

    // Route to send a generic command (Tasmota compatible API)
    // https://tasmota.github.io/docs/Commands/#with-web-requests
    server->on("/cm", HTTP_POST, [](AsyncWebServerRequest *request) {
        if (!checkUserWebAuth(request)) { return; }
        if (request->hasArg("cmnd")) {
            String cmnd = request->arg("cmnd");
            if (cmnd.startsWith("nav")) {
                volatile bool *var = &SelPress;
                bool hold = false;
                // Page keys first: "nav nextpage" also starts with "nav next",
                // and the old order silently turned a page turn into one row.
                if (cmnd.startsWith("nav nextpage")) var = &NextPagePress;
                else if (cmnd.startsWith("nav prevpage")) var = &PrevPagePress;
                else if (cmnd.startsWith("nav sel")) var = &SelPress;
                // "Menu" on the web pad is the panel's long press: a bare Sel
                // opens a row, holding it opens that row's long-press action.
                else if (cmnd.startsWith("nav hold") || cmnd.startsWith("nav menu")) {
                    var = &SelPress;
                    hold = true;
                }
                else if (cmnd.startsWith("nav esc")) var = &EscPress;
                else if (cmnd.startsWith("nav up")) var = &UpPress;
                else if (cmnd.startsWith("nav down")) var = &DownPress;
                else if (cmnd.startsWith("nav next")) var = &NextPress;
                else if (cmnd.startsWith("nav prev")) var = &PrevPress;
                else var = nullptr;

                if (var == nullptr) {
                    request->send(400, "text/plain", "unknown nav key: " + cmnd);
                    return;
                }

                uint16_t holdMs = 180; // a tap stays asserted long enough to be polled
                if (hold) holdMs = 900;
                else if (cmnd.endsWith("0")) {
                    int requested = cmnd.substring(cmnd.lastIndexOf(' ')).toInt();
                    if (requested > 0) holdMs = requested > 2000 ? 2000 : (uint16_t)requested;
                }
                // The key is injected by webNavTask, not here. This handler used
                // to sleep 190 ms per pass (900 ms for the long press) on the
                // web server's own task, so every tap also stalled /getscreen
                // and the next tap - the navigator felt like it had a second of
                // lag. Reply now; the press lands a few milliseconds later.
                WebNavRequest navReq = {var, holdMs};
                if (!webNavQueue || xQueueSend(webNavQueue, &navReq, 0) != pdTRUE) {
                    request->send(503, "text/plain", "navigator busy");
                } else {
                    request->send(200, "text/plain", "command " + cmnd + " success");
                }
            } else {
                if (parseSerialCommand(cmnd, false)) {
                    request->send(200, "text/plain", "command " + cmnd + " queued");
                } else {
                    request->send(400, "text/plain", "command failed, check the serial log for details");
                }
            }
        } else {
            request->send(400, "text/plain", "http request missing required arg: cmnd");
        }
    });

    // Reboot device
    server->on("/reboot", HTTP_GET, [](AsyncWebServerRequest *request) {
        if (checkUserWebAuth(request)) { ESP.restart(); }
    });

    // List files
    server->on("/listfiles", HTTP_GET, [](AsyncWebServerRequest *request) {
        if (checkUserWebAuth(request)) {
            String folder = "/";
            if (request->hasArg("folder")) { folder = request->arg("folder"); }
            if (strcmp(request->arg("fs").c_str(), "SD") == 0) {
                request->send(200, "text/plain", listFiles(SD, folder));
            } else {
                request->send(200, "text/plain", listFiles(LittleFS, folder));
            }
        }
    });

    // Download, create folder and delete
    server->on("/file", HTTP_GET, [](AsyncWebServerRequest *request) {
        if (checkUserWebAuth(request)) {
            if (request->hasArg("name") && request->hasArg("action")) {
                String fileName = request->arg("name").c_str();
                String fileAction = request->arg("action").c_str();
                String fileSys = request->arg("fs").c_str();
                bool useSD = false;
                if (fileSys == "SD") useSD = true;

                FS *fs;
                if (useSD) {
                    fs = &SD;
                } else fs = &LittleFS;

                log_i("filename: %s\n", fileName.c_str());
                log_i("fileAction: %s\n", fileAction.c_str());

                if (!fs->exists(fileName)) {
                    if (strcmp(fileAction.c_str(), "create") == 0) {
                        if (fs->mkdir(fileName)) {
                            request->send(200, "text/plain", "Created new folder: " + String(fileName));
                        } else {
                            request->send(200, "text/plain", "FAIL creating folder: " + String(fileName));
                        }
                    } else if (strcmp(fileAction.c_str(), "createfile") == 0) {
                        File newFile = fs->open(fileName, FILE_WRITE, true);
                        if (newFile) {
                            newFile.close();
                            request->send(200, "text/plain", "Created new file: " + String(fileName));
                        } else {
                            request->send(200, "text/plain", "FAIL creating file: " + String(fileName));
                        }
                    } else request->send(400, "text/plain", "ERROR: file does not exist");

                } else {
                    if (strcmp(fileAction.c_str(), "download") == 0) {
                        request->send(*fs, fileName, "application/octet-stream", true);
                    } else if (strcmp(fileAction.c_str(), "image") == 0) {
                        String extension = fileName.substring(fileName.lastIndexOf('.') + 1);
                        // https://www.iana.org/assignments/media-types/media-types.xhtml#image
                        if (extension == "jpg") extension = "jpeg"; // www.rfc-editor.org/rfc/rfc2046.html
                        request->send(*fs, fileName, "image/" + extension);
                    } else if (strcmp(fileAction.c_str(), "delete") == 0) {
                        if (deleteFromSd(*fs, fileName)) {
                            request->send(200, "text/plain", "Deleted : " + String(fileName));
                        } else {
                            request->send(200, "text/plain", "FAIL deleting: " + String(fileName));
                        }
                    } else if (strcmp(fileAction.c_str(), "create") == 0) {
                        if (fs->mkdir(fileName)) {
                            request->send(200, "text/plain", "Created new folder: " + String(fileName));
                        } else {
                            request->send(200, "text/plain", "FAIL creating folder: " + String(fileName));
                        }
                    } else if (strcmp(fileAction.c_str(), "createfile") == 0) {
                        File newFile = fs->open(fileName, FILE_WRITE, true);
                        if (newFile) {
                            newFile.close();
                            request->send(200, "text/plain", "Created new file: " + String(fileName));
                        } else {
                            request->send(200, "text/plain", "FAIL creating file: " + String(fileName));
                        }

                    } else if (strcmp(fileAction.c_str(), "edit") == 0) {
                        File editFile = fs->open(fileName, FILE_READ);
                        if (editFile) {
                            String fileContent = editFile.readString();
                            request->send(200, "text/plain", fileContent);
                            editFile.close();
                        } else {
                            request->send(500, "text/plain", "Failed to open file for reading");
                        }

                    } else {
                        request->send(400, "text/plain", "ERROR: invalid action param supplied");
                    }
                }
            } else {
                request->send(400, "text/plain", "ERROR: name and action params required");
            }
        }
    });

    // Edit file
    server->on("/edit", HTTP_POST, [](AsyncWebServerRequest *request) {
        if (checkUserWebAuth(request)) {
            if (request->hasArg("name") && request->hasArg("content") && request->hasArg("fs")) {
                String fileName = request->arg("name");
                String fileContent = request->arg("content");
                bool useSD = false;

                if (strcmp(request->arg("fs").c_str(), "SD") == 0) { useSD = true; }

                fs::FS *fs = useSD ? (fs::FS *)&SD : (fs::FS *)&LittleFS;
                String fsType = useSD ? "SD" : "LittleFS";

                if (useSD) {              // LittleFS is already mounted
                    if (!setupSdCard()) { // only tries to mount SD if editting on SD
                        request->send(500, "text/plain", "Failed to initialize file system: " + fsType);
                        return;
                    }
                }

                File editFile = fs->open(fileName, FILE_WRITE);
                if (editFile) {
                    if (editFile.write((const uint8_t *)fileContent.c_str(), fileContent.length())) {
                        request->send(200, "text/plain", "File edited: " + fileName);
                    } else {
                        request->send(500, "text/plain", "Failed to write to file: " + fileName);
                    }
                    editFile.close();
                } else {
                    request->send(500, "text/plain", "Failed to open file for writing: " + fileName);
                }

            } else {
                request->send(400, "text/plain", "ERROR: name, content, and fs parameters required");
            }
        }
    });

    // File upload
    server->on(
        "/upload",
        HTTP_POST,
        [](AsyncWebServerRequest *request) { request->send(200, "text/plain", "File upload completed"); },
        handleUpload
    );

    // Wi-Fi configuration
    server->on("/wifi", HTTP_GET, [](AsyncWebServerRequest *request) {
        if (checkUserWebAuth(request)) {
            if (request->hasArg("usr") && request->hasArg("pwd")) {
                const char *usr = request->arg("usr").c_str();
                const char *pwd = request->arg("pwd").c_str();
                bruceConfig.setWebUICreds(usr, pwd);
                request->send(
                    200, "text/plain", "User: " + String(usr) + " configured with password: " + String(pwd)
                );
            }
        }
    });
    server->begin();
    Serial.println("Webserver started");
}

/**********************************************************************
**  Function: startWebUi
**  Start the WebUI
**********************************************************************/
void startWebUi(bool mode_ap, bool background) {
    bool keepWifiConnected = false;
    if (!WiFi.isConnected()) {
        if (mode_ap) {
            wifiConnectMenu(WIFI_AP);
        } else {
            // A station start must not park in the scan picker: `webui -noAp`
            // with no link used to call wifiConnectMenu(WIFI_STA), which waits
            // for a menu key press that the serial command task can never
            // deliver - the whole CLI froze with no server up. Connect to a
            // stored network instead and say so when there is none.
            if (!wifiConnecttoKnownNet()) {
                Serial.println(
                    "WebUI: no known Wi-Fi network - use `wifi add <ssid> <pwd>`, `wifi on`, or start without -noAp for AP mode"
                );
                return;
            }
        }
    } else {
        keepWifiConnected = true;
    }

    // Finish a teardown that was deferred because it was asked for from inside a
    // request handler (see stopWebUi). This runs on the UI task, so it is safe.
    if (webUiDestroyPending) {
        webUiDestroyPending = false;
        if (server) destroyWebUi();
        else if (mdnsRunning) {
            MDNS.end();
            mdnsRunning = false;
        }
    }

    // Already serving in the background: there is nothing to start, and
    // re-arming the log would bump its epoch and make every open browser send
    // its whole frame again. A foreground start below still refreshes the info
    // page, which is what that path is for.
    if (background && server) {
        Serial.println("WebUI: already running in the background");
        return;
    }

    // configure web server

    if (!server) {
        // Clear this vector to free stack memory - but only when this page owns
        // the panel. In the background the menu stack is still using `options`,
        // and emptying it under loopOptions() left the grid with nothing to
        // draw: the panel kept its last frame, the navigator mirrored a bare
        // status bar, and no key moved anything (measured on the T-Embed).
        if (!background) options.clear();

        Serial.println("Configuring Webserver ...");
        if (psramFound()) server = (AsyncWebServer *)ps_malloc(sizeof(AsyncWebServer));
        else server = (AsyncWebServer *)malloc(sizeof(AsyncWebServer));

        new (server) AsyncWebServer(default_webserverporthttp);

        configureWebServer();

        isWebUIActive = true;

    }
    tft.setLogging();

    if (background) {
        // The panel keeps the page it is showing (a menu, normally) and the
        // navigator mirrors it, instead of mirroring a static "WebUI" card.
        // The log has just been reset to empty, so a browser connecting now
        // would replay a ring with no frame in it - ask the UI task for one
        // full repaint of the page it owns. webUiRepaintRequest is honoured in
        // loopOptions(), which is where every menu page is drawn and polled.
        webUiRepaintRequest = true;
        Serial.println("WebUI: running in the background, the panel stays live");
        return;
    }

    drawWebUiScreen(mode_ap);
#ifdef HAS_SCREEN // Headless always run in the background!
    while (!check(EscPress)) {
        // Serve what the browser posts to /cm. When `webui` is typed on the
        // console this loop runs on the serial command task, so without this
        // the queue never drains and every Navigator press fails with 400.
        drainSerialCmdQueue();
        vTaskDelay(pdMS_TO_TICKS(70));
    }

    bool closeServer = false;

    options.clear();
    options.emplace_back("Run in background", []() {});
    options.emplace_back("Exit", [&closeServer]() { closeServer = true; });

    loopOptions(options);

    if (closeServer) {
        stopWebUi();
        vTaskDelay(pdMS_TO_TICKS(100));
        if (!keepWifiConnected) { wifiDisconnect(); }
    }
#endif
}
