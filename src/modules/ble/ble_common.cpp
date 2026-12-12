#include "ble_common.h"
#include "core/mykeyboard.h"
#include "core/radio_mem.h"
#include "core/ram_profile.h"
#include "core/utils.h"
#include "core/wifi/wifi_common.h"
#include "esp_bt.h"
#include "esp_system.h"
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>
#include <nvs_flash.h>
#include "esp_heap_caps.h"
#include "esp_mac.h"
#include "modules/badusb_ble/ducky_typer.h"
#if !defined(LITE_VERSION)
#include "BLE_Suite.h"
#endif

#define SERVICE_UUID "1bc68b2a-f3e3-11e9-81b4-2a2ae2dbcce4"
#define CHARACTERISTIC_RX_UUID "1bc68da0-f3e3-11e9-81b4-2a2ae2dbcce4"
#define CHARACTERISTIC_TX_UUID "1bc68efe-f3e3-11e9-81b4-2a2ae2dbcce4"

BLEScan *pBLEScan = nullptr;
int scanTime = SCANTIME;

 // --------------------------------------------------------------------------
// BLE bring-up that does not leak the controller's internal RAM on failure
 // --------------------------------------------------------------------------
// See the long note on bleInit() in ble_common.h. The short version: a failed
// NimBLEDevice::init() leaves the BT controller initialised and enabled, and
// NimBLEDevice::deinit() cannot clean that up (it returns immediately while
// m_initialized is false), so the memory has to be unwound at the IDF level.
// The BT controller is pinned to core 0. Called from the core-1 menu task,
// esp_bt_controller_enable() hands the controller bring-up to core 0 through
// esp_ipc_call_blocking(), i.e. it runs in the 1-2 KB IPC task. That task's
// stack canary fired on the Flipper Link page (measured 2026-12-02: "Stack
// canary watchpoint triggered (ipc0)", backtrace ipc_task -> btdm_intr_alloc ->
// esp_intr_alloc -> heap_caps_malloc), the board rebooted mid-subscription and
// the phone was left on "Not Connected". Running the same call on a task
// pinned to core 0 keeps it inline: same core as the controller, no IPC hop and
// a stack that is ours to size.
namespace {
struct BleInitJob {
    const char *name;
    volatile bool ok;
    SemaphoreHandle_t done;
};

void bleInitJobTask(void *arg) {
    BleInitJob *job = (BleInitJob *)arg;
    job->ok = NimBLEDevice::init(job->name == nullptr ? "" : job->name);
    xSemaphoreGive(job->done);
    vTaskDelete(nullptr);
}
} // namespace

/// NimBLEDevice::init() with the controller bring-up on core 0.
static bool bleInitOnCore0(const char *name) {
    BleInitJob job = {name, false, xSemaphoreCreateBinary()};
    if (job.done == nullptr) return NimBLEDevice::init(name == nullptr ? "" : name);
    if (xTaskCreatePinnedToCore(bleInitJobTask, "ble_init", 4096, &job, 5, nullptr, 0) != pdPASS) {
        vSemaphoreDelete(job.done);
        return NimBLEDevice::init(name == nullptr ? "" : name);
    }
    // The job struct lives on this stack: do not return while the task may
    // still touch it.
    bool finished = xSemaphoreTake(job.done, pdMS_TO_TICKS(20000)) == pdTRUE;
    if (finished) vSemaphoreDelete(job.done);
    return finished && job.ok;
}

bool bleInit(const char *name) {
    if (NimBLEDevice::isInitialized()) return true;
    Serial.printf("[BLE] bleInit(%s)\n", name == nullptr ? "" : name);

    // NimBLE keeps bonds (LTK/IRK, the keys a phone needs to reconnect to this
    // peripheral) in NVS. Nothing else in the firmware initialises NVS at boot,
    // so the store failed, the security manager terminated the link right after
    // pairing (HCI 0x16) and every phone showed "bonding failed" - measured on
    // the Android test phone as: pairing done, bonded=1, bonds stored=0, drop.
    esp_err_t nvs = nvs_flash_init();
    Serial.printf("[BLE] nvs init rc=%d (%s)\n", (int)nvs, esp_err_to_name(nvs));

    // Memory BEFORE the controller: asked here, not only by the callers, because
    // every BLE page and the headless `ble spam` loop come through this function
    // and a bring-up on a heap that cannot hold it is not a cheap failure. Since
    // `wifi off` keeps its driver initialised (wifi.deinit_on_off=0, row 341) the
    // normal heap after a Wi-Fi page is ~20 KB internal / ~9 KB contiguous DMA,
    // and on 2026-12-08 that state produced, in one run: BLE_INIT: Malloc failed
    // -> esp_bt_controller_init -2, three times over, and then `assert failed:
    // npl_freertos_mutex_pend npl_os_freertos.c:265 (mu->handle)` with a reboot -
    // while the Wi-Fi scan the next command had started was running on top of it.
    // radioEnsureMemForBle() is the documented answer: it deinitialises Wi-Fi and
    // the web UI and re-checks, and when it still says no nothing has been
    // touched yet, so this refusal is free.
    if (!radioEnsureMemForBle()) {
        Serial.printf(
            "[BLE] no memory for a bring-up (internal %u, dma %u); controller not touched\n",
            (unsigned)radioFreeInternal(),
            (unsigned)radioLargestDmaBlock()
        );
        return false;
    }

    // A cold controller refuses the first bring-up transiently - either HCI
    // MEM_CAPACITY ("519" plus "BLE_INIT: Malloc failed") or
    // ESP_ERR_INVALID_STATE - while the heap still holds ~17 KB of contiguous
    // DMA-capable internal DRAM, and the same call succeeds a moment later.
    // Retry before giving up, releasing the controller between attempts so the
    // next one starts from a clean state; callers see one failure only when all
    // attempts are refused.
    for (int attempt = 0; attempt < 3; attempt++) {
        if (bleInitOnCore0(name)) return true;
        esp_bt_controller_disable();
        esp_bt_controller_deinit();
        // The retry above is for the transient cold-start refusal, and it is
        // only cheap at plenty of memory. Below the guard's "worth attempting"
        // floor every further attempt is a guaranteed refusal plus another
        // controller teardown - measured 2026-12-08 (internal 15,267 / dma 7,603):
        // the third teardown tripped `npl_freertos_mutex_pend` and rebooted the
        // board. One unwind, then report. The floor is the TRY threshold, not the
        // comfortable one: at 45-55 KB the first attempt can still be the
        // transient one, and row 308 is the evidence that retrying there works.
        if (radioFreeInternal() < RADIO_BLE_MIN_INTERNAL_TRY ||
            radioLargestDmaBlock() < RADIO_BLE_MIN_DMA_BLOCK) {
            Serial.printf(
                "[BLE] bring-up refused for lack of memory (internal %u, dma %u); not retrying\n",
                (unsigned)radioFreeInternal(),
                (unsigned)radioLargestDmaBlock()
            );
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(120));
    }

    Serial.printf(
        "[BLE] init failed; controller released, internal free=%u dma free=%u\n",
        (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
        (unsigned)heap_caps_get_free_size(MALLOC_CAP_DMA)
    );
    return false;
}

bool bleNotifyRetry(NimBLECharacteristic *chr, const uint8_t *value, size_t length, uint8_t retries) {
    if (chr == nullptr) return false;
    if (chr->notify(value, length)) return true;
    for (uint8_t i = 0; i < retries; i++) {
        vTaskDelay(1);
        if (chr->notify(value, length)) return true;
    }
    return false;
}

bool bleNotifyRetry(NimBLECharacteristic *chr, uint8_t retries) {
    if (chr == nullptr) return false;
    if (chr->notify()) return true;
    for (uint8_t i = 0; i < retries; i++) {
        vTaskDelay(1);
        if (chr->notify()) return true;
    }
    return false;
}

#define ENDIAN_CHANGE_U16(x) ((((x) & 0xFF00) >> 8) + (((x) & 0xFF) << 8))

BLEServer *pServer = NULL;
BLEService *pService = NULL;
BLECharacteristic *pTxCharacteristic;
BLECharacteristic *pRxCharacteristic;
bool bleDataTransferEnabled = false;

bool deviceConnected = false;
bool oldDeviceConnected = false;

class MyServerCallbacks : public BLEServerCallbacks {
    void onConnect(BLEServer *pServer) { deviceConnected = true; };

    void onDisconnect(BLEServer *pServer) { deviceConnected = false; }
};

class MyCallbacks : public BLECharacteristicCallbacks {
    NimBLEAttValue data;
    void onWrite(NimBLECharacteristic *pCharacteristic) { data = pCharacteristic->getValue(); }
};

uint8_t sta_mac[6];
char strID[18];
char strAddl[200];

void ble_info(const String &name, const String &address, const String &signal) {
    drawMainBorder();
    tft.setTextColor(bruceConfig.priColor);
    tft.drawCentreString("-=Information=-", tftWidth / 2, 28, SMOOTH_FONT);
    tft.drawString("Name: " + name, 10, 48);
    tft.drawString("Adresse: " + address, 10, 66);
    tft.drawString("Signal: " + String(signal) + " dBm", 10, 84);
    tft.drawCentreString("   Press " + String(BTN_ALIAS) + " to act", tftWidth / 2, tftHeight - 20, 1);

    delay(300);
    // Wait for a key without burning a core: the old nested
    // `while (!check(SelPress)) yield();` spun at 100 % just to wait for a
    // button, and BACK could not leave the page at all - only SEL could.
    while (!check(SelPress) && !check(EscPress)) { vTaskDelay(pdMS_TO_TICKS(20)); }
    returnToMenu = true;
}

class AdvertisedDeviceCallbacks : public NimBLEScanCallbacks {};

static AdvertisedDeviceCallbacks g_scanCallbacks;

static bool is_ble_inited = false;

void stopBLEStack() {
    // Temporary diagnostic: the Flipper link is torn down ~10 s after a phone
    // pairs (HCI 0x16 = local terminate) and none of the page's own teardown
    // lines print, so something else deinits the stack. Print the caller.
    if (NimBLEDevice::isInitialized()) {
        Serial.printf("[BLE] stopBLEStack called from %p\n", __builtin_return_address(0));
    }
    if (pBLEScan) {
        pBLEScan->stop();
        pBLEScan->clearResults();
        pBLEScan = nullptr;
    }

    // Deinit whenever the stack is really up, NOT only when this file's
    // `is_ble_inited` flag happens to be set. BLE capture (ble_capture.cpp), the
    // iBeacon and the JS bindings all bring NimBLE up through bleInit() WITHOUT
    // setting that flag, so the old test skipped the teardown entirely and left
    // the controller holding ~56 KB of internal DRAM. That is why Wi-Fi (and so
    // NetCut) could not start after one of those features even though
    // ensureMemForWifi() had just called stopBLEStack() to "release BLE".
    if (NimBLEDevice::isInitialized()) {
#if !defined(LITE_VERSION)
        if (BLEStateManager::isBLEActive() || BLEStateManager::getActiveClientCount() > 0) {
            BLEStateManager::deinitBLE(true);
        } else
#endif
        {
            NimBLEDevice::deinit(true);
        }
    }

    pServer = nullptr;
    pService = nullptr;
    pTxCharacteristic = nullptr;
    pRxCharacteristic = nullptr;
    deviceConnected = false;
    oldDeviceConnected = false;
    bleDataTransferEnabled = false;
    is_ble_inited = false;
    BLEConnected = false;
#if !defined(LITE_VERSION)
    if (hid_ble) {
        delete hid_ble;
        hid_ble = nullptr;
    }
#endif

    // Proof that the teardown actually gave the RAM back. BLE bring-up costs
    // ~56 KB of internal DRAM (see radio_mem.h), so this line should read close
    // to the `ble-scan pre-init` value that preceded it.
    RAM_LOG("ble-stack teardown");
}

bool ble_scan_setup() {
    if (FORCE_RADIO_TEARDOWN_ON_SWITCH) {
        if (WiFi.getMode() != WIFI_MODE_NULL || wifiConnected) {
            wifiDisconnect();
            delay(200);
        }

        stopBLEStack();
        delay(100);
    }

    RAM_LOG("ble-scan pre-init");

    // FIX: Always try to init - if already init'd, it's a no-op.
    // The memory guard therefore only makes sense for a REAL bring-up: with the
    // stack already up, its own buffers are what the guard would be measuring,
    // so it would refuse a scan that needs no memory at all.
    if (!NimBLEDevice::isInitialized() && !radioEnsureMemForBle()) {
        displayError("Low RAM: free WiFi/SD first", true);
        returnToMenu = true;
        return false;
    }

    if (!bleInit("")) {
        // A half-initialised stack is worse than no stack: the next call would
        // hit ESP_ERR_INVALID_STATE or trip a NimBLE assert.
        displayError("BLE init failed (low internal RAM)", true);
        returnToMenu = true;
        return false;
    }
    is_ble_inited = true;

    RAM_LOG("ble-scan post-init");
    pBLEScan = BLEDevice::getScan();
    if (!pBLEScan) {
        displayError("Failed to get scan object", true);
        return false;
    }

    pBLEScan->setScanCallbacks(&g_scanCallbacks);
    pBLEScan->setActiveScan(true);
    pBLEScan->setInterval(SCAN_INT);
    pBLEScan->setWindow(SCAN_WINDOW);
    pBLEScan->setDuplicateFilter(false);

    esp_read_mac(sta_mac, ESP_MAC_BT);

    sprintf(
        strID,
        "%02X:%02X:%02X:%02X:%02X:%02X",
        sta_mac[0],
        sta_mac[1],
        sta_mac[2],
        sta_mac[3],
        sta_mac[4],
        sta_mac[5]
    );
    vTaskDelay(100 / portTICK_PERIOD_MS);
    return true;
}

void ble_scan() {
    displayTextLine("Scanning..");

    options = {};
    options.reserve(MAX_DISPLAY_DEVICES);

    bool bleWasActiveBefore = BLEConnected || (BLEDevice::getServer() != nullptr);
#if !defined(LITE_VERSION)
    bleWasActiveBefore =
        bleWasActiveBefore || BLEStateManager::isBLEActive() || BLEStateManager::getActiveClientCount() > 0;
#endif

    if (!ble_scan_setup() || pBLEScan == nullptr) {
        displayError("Failed to init BLE scan");
        return;
    }

    pBLEScan->clearResults();

    try {
        BLEScanResults foundDevices = pBLEScan->getResults(scanTime * 1000, false);
        int deviceCount = foundDevices.getCount();
        int processedCount = 0;
        int maxToProcess = min(deviceCount, MAX_DISPLAY_DEVICES);

        for (int i = 0; i < maxToProcess && processedCount < MAX_DISPLAY_DEVICES; i++) {
            const NimBLEAdvertisedDevice *advertisedDevice = foundDevices.getDevice(i);
            if (!advertisedDevice) continue;

            String bt_title = "";
            String bt_name;
            String bt_address;
            String bt_signal;

            bt_name = advertisedDevice->getName().c_str();
            bt_address = advertisedDevice->getAddress().toString().c_str();
            bt_signal = String(advertisedDevice->getRSSI());

            if (bt_name.isEmpty()) bt_name = "<no name>";
            else bt_title = bt_name;
            if (bt_title.isEmpty()) bt_title = bt_address;

            if (options.size() < MAX_DISPLAY_DEVICES) {
                options.emplace_back(bt_title.c_str(), [=]() { ble_info(bt_name, bt_address, bt_signal); });
                processedCount++;
            }
        }

        if (options.size() >= MAX_DISPLAY_DEVICES) { options.emplace_back("... and more devices", nullptr); }
    } catch (...) {
        displayError("BLE scan error");
        pBLEScan->clearResults();
        return;
    }

    if (pBLEScan) { pBLEScan->stop(); }

    if (!bleWasActiveBefore) {
#if !defined(LITE_VERSION)
        if (!BLEStateManager::isBLEActive()) { stopBLEStack(); }
#else
        stopBLEStack();
#endif
    }

    if (!options.empty()) {
        addOptionToMainMenu();
        loopOptions(options);
        options.clear();
    } else {
        displayError("No devices found");
        delay(1000);
    }
}

bool initBLEServer() {
    uint64_t chipid = ESP.getEfuseMac();
    String blename = "Bruce-" + String((uint8_t)(chipid >> 32), HEX);

    if (!is_ble_inited) {
        if (!bleInit(blename.c_str())) {
            displayError("BLE init failed (low internal RAM)", true);
            return false;
        }
        is_ble_inited = true;
    }

    pServer = BLEDevice::createServer();
    if (!pServer) {
        displayError("Failed to create BLE server");
        return false;
    }

    pServer->setCallbacks(new MyServerCallbacks());
    pService = pServer->createService(SERVICE_UUID);
    if (!pService) {
        displayError("Failed to create BLE service");
        return false;
    }

    pTxCharacteristic = pService->createCharacteristic(CHARACTERISTIC_RX_UUID, NIMBLE_PROPERTY::NOTIFY);
    if (!pTxCharacteristic) {
        displayError("Failed to create TX characteristic");
        return false;
    }

    pTxCharacteristic->addDescriptor(new NimBLE2904());
    pRxCharacteristic = pService->createCharacteristic(
        CHARACTERISTIC_TX_UUID, NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::WRITE_NR
    );
    if (!pRxCharacteristic) {
        displayError("Failed to create RX characteristic");
        return false;
    }
    pRxCharacteristic->setCallbacks(new MyCallbacks());

    return true;
}

void disPlayBLESend() {
    uint8_t senddata[2] = {0};
    tft.fillScreen(bruceConfig.bgColor);
    drawMainBorder();
    tft.setTextSize(1);

    if (!pServer) {
        if (!initBLEServer()) {
            displayError("Failed to init BLE server");
            return;
        }
    }

    pServer->getAdvertising()->start();

    uint64_t chipid = ESP.getEfuseMac();
    String blename = "Bruce-" + String((uint8_t)(chipid >> 32), HEX);

    BLEConnected = true;

    bool wasConnected = false;
    bool first_run = true;
    while (!check(EscPress)) {
        if (deviceConnected) {
            if (!wasConnected) {
                tft.fillRect(10, 26, tftWidth - 20, tftHeight - 36, TFT_BLACK);
                drawBLE_beacon(180, 28, TFT_BLUE);
                tft.setTextColor(bruceConfig.priColor, bruceConfig.bgColor);
                tft.setTextSize(FM);
                tft.setCursor(12, 50);
                tft.printf("BLE Send\n");
                tft.setTextSize(FM);
            }
            tft.fillRect(10, 100, tftWidth - 20, 28, TFT_BLACK);
            tft.setCursor(12, 100);
            if (senddata[0] % 4 == 0) {
                tft.printf("0x%02X>    ", senddata[0]);
            } else if (senddata[0] % 4 == 1) {
                tft.printf("0x%02X>>   ", senddata[0]);
            } else if (senddata[0] % 4 == 2) {
                tft.printf("0x%02X >>  ", senddata[0]);
            } else if (senddata[0] % 4 == 3) {
                tft.printf("0x%02X  >  ", senddata[0]);
            }

            senddata[1]++;
            if (senddata[1] > 3) {
                senddata[1] = 0;
                senddata[0]++;
                pTxCharacteristic->setValue(senddata, 1);
                pTxCharacteristic->notify();
            }
            wasConnected = true;
        } else {
            if (wasConnected or first_run) {
                first_run = false;
                tft.fillRect(10, 26, tftWidth - 20, tftHeight - 36, TFT_BLACK);
                tft.setTextSize(FM);
                tft.setCursor(12, 50);
                tft.setTextColor(TFT_RED);
                tft.printf("BLE disconnect\n");
                tft.setCursor(12, 75);
                tft.setTextColor(tft.color565(18, 150, 219));

                tft.printf(String("Name:" + blename + "\n").c_str());
                tft.setCursor(12, 100);
                tft.printf("UUID:1bc68b2a\n");
                drawBLE_beacon(180, 40, TFT_DARKGREY);
            }
            wasConnected = false;
        }
        vTaskDelay(pdMS_TO_TICKS(1));
    }

    tft.setTextColor(TFT_WHITE);
    pServer->getAdvertising()->stop();
    BLEConnected = false;
}

void ble_test() {
    printf("ble test\n");

    if (!is_ble_inited) {
        printf("Init ble server\n");
        if (!initBLEServer()) {
            displayError("Failed to init BLE server");
            return;
        }
        delay(100);
    }

    disPlayBLESend();

    if (pServer) { pServer->getAdvertising()->stop(); }
    stopBLEStack();

    printf("Quit ble test\n");
}
