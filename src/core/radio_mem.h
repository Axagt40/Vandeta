#ifndef __RADIO_MEM_H__
#define __RADIO_MEM_H__
/*
    Internal-DRAM contiguous-block guard for radio bring-up on no-PSRAM boards.

    On boards without PSRAM (e.g. m5stack-cardputer) the Wi-Fi and BLE stacks —
    plus the SD/SPI DMA buffers — all compete for the SAME internal DRAM. What
    actually gates them is not total free heap but the LARGEST CONTIGUOUS
    DMA-capable block. When that block is exhausted, esp_wifi_init /
    esp_bt_controller_init fail deep inside the SDK and leave the driver in a
    half-initialized state, which then crashes (LoadProhibited / abort()) on the
    next operation.

    These helpers let callers refuse to start a radio *before* touching it when
    there isn't enough contiguous DMA memory, turning an unavoidable crash into a
    clean, user-visible error.
*/
#include <esp_heap_caps.h>
#include <stddef.h>
#include "core/wifi/wifi_common.h"
#include <WiFi.h>

// Declared here instead of including core/wifi/webInterface.h: that header has
// no include guard, so pulling it in from the shared pin-out header tripped
// "default argument given twice" in every TU that also includes it directly.
void cleanlyStopWebUiForWiFiFeature();

// Largest contiguous DMA-capable internal block, in bytes. This is the number
// that gates Wi-Fi/BLE controller init.
static inline size_t radioLargestDmaBlock() { return heap_caps_get_largest_free_block(MALLOC_CAP_DMA); }

// Minimum contiguous DMA block required BEFORE bringing Wi-Fi up (checked at the
// scan/menu entry, i.e. before esp_wifi is touched at all).
constexpr size_t RADIO_WIFI_MIN_DMA_BLOCK = 15 * 1024;

// Minimum contiguous DMA block required before bringing the BLE stack up.
// NimBLE still has single DMA allocations, so this stays a necessary condition
 // but on its own it is NOT sufficient (see below).
constexpr size_t RADIO_BLE_MIN_DMA_BLOCK = 15 * 1024;

// TOTAL free internal DRAM NimBLE needs before its bring-up can succeed.
//
// Measured on a T-Embed CC1101 with `RAM_LOG()` around `bleInit()` in
// ble_common.cpp: the scan menu reported heap free 73819 before the call and
// 16459 after it, i.e. controller + host + HCI buffers consume ~56 KB. Note that
// the largest *contiguous* block was only 31732 in that same successful run, so
// the old "15 KB contiguous DMA" test was testing the wrong quantity: it said
// "yes" in states (a running script leaves ~54 KB free internal) where the
// bring-up can never fit, and the user only found out from a generic failure.
//
// The number below is deliberately below the measured 56 KB: a borderline
// attempt that still fails is now cheap, because `bleInit()` (ble_common.cpp)
// unwinds a failed controller bring-up and returns its RAM instead of leaking
// it. Guessing high here would refuse BLE where it would have worked.
constexpr size_t RADIO_BLE_MIN_INTERNAL_FREE = 60 * 1024;

// Below the comfortable figure but above this one the bring-up is still worth
// ATTEMPTING. Several apps in a row (SubGHz wardriver + a script + a scan) can
// leave ~45-55 KB free internal, where the old guard refused before even trying
// and the user only saw "Low RAM: free WiFi/SD first" for a board that would
// have worked. A failed attempt is cheap: bleInit() unwinds the controller and
// gives the RAM back (DISCOVERIES 64), so the floor only stops the clearly
// hopeless case.
constexpr size_t RADIO_BLE_MIN_INTERNAL_TRY = 38 * 1024;

static inline size_t radioFreeInternal() { return heap_caps_get_free_size(MALLOC_CAP_INTERNAL); }

static inline bool radioHasMemForWifi() {
    // return true; // uncomment to disable it
    return radioLargestDmaBlock() >= RADIO_WIFI_MIN_DMA_BLOCK;
}

// Is the Wi-Fi driver already initialised? RADIO_WIFI_MIN_DMA_BLOCK answers
// "can a NEW bring-up fit?" - once the driver is up it already owns that
// memory, so the question no longer applies. Measured on the T-Embed with Wi-Fi
// associated: internal free 21,199 B, largest DMA block 9,204 B, i.e. always
// below the 15,360 B gate. updates.cpp reached the same conclusion for OTA and
// worked around it there; this is the shared answer.
static inline bool radioWifiDriverUp() { return WiFi.getMode() != WIFI_MODE_NULL; }

// Pure: can this board hold a BLE bring-up right now? It reads the heap and
// decides - nothing is torn down, nothing is logged, so it is safe to call from
// a path that must not drop an association (a render callback, a JS binding).
static inline bool radioHasMemForBle() {
    // return true; // uncomment to disable it

    // BOTH conditions matter: total free internal DRAM (NimBLE's many buffers)
    // and one contiguous DMA block for its largest single allocation.
    return radioFreeInternal() >= RADIO_BLE_MIN_INTERNAL_FREE &&
           radioLargestDmaBlock() >= RADIO_BLE_MIN_DMA_BLOCK;
}

// Destructive: same question, but when the answer is no it first disconnects and
// deinitialises Wi-Fi and stops the web UI, then re-checks. Call this from a
// menu or console entry that is willing to lose the association; never from a
// path that must keep it - those call radioHasMemForBle() and refuse instead.
static inline bool radioEnsureMemForBle() {
    if (radioHasMemForBle()) return true;
    
    // Not enough memory - try to free WiFi
    Serial.printf(
        "[RAM] Low memory for BLE (free internal %u, DMA block %u), attempting to free WiFi...\n",
        (unsigned)radioFreeInternal(),
        (unsigned)radioLargestDmaBlock()
    );
    
    // Disconnect AND deinitialise WiFi. wifiDisconnect() alone only drops the
    // association and stops the driver; the esp_wifi driver itself stays
    // initialised and keeps ~46 KB of internal DRAM, which is exactly what BLE
    // then cannot get: on the board, leaving WiFi > Channel Analyzer and opening
    // BLE Detector showed "RAM 24K/15K - restart" even though this guard is
    // documented as releasing WiFi first. `WiFi.mode(WIFI_OFF)` is the Arduino
    // path for stop + esp_wifi_deinit(), so its own bookkeeping stays correct and
    // a later WiFi feature re-initialises cleanly (checked on the board: WiFi
    // page -> BLE detector -> WiFi page again all work). It used to sit behind
    // WIFI_DEINIT_ON_DISCONNECT, which no build defines, so it never ran.
    if (WiFi.getMode() != WIFI_MODE_NULL || wifiConnected) {
        wifiDisconnect();
        delay(200);
        // disconnect(true, ...) is the Arduino path that STOPS and DEINITIALISES
        // the driver through the object's own bookkeeping, so a later
        // WiFi.mode(WIFI_MODE_STA) re-initialises cleanly. mode(WIFI_OFF) alone
        // was measured to free ~200 B instead of the driver's ~32 KB once the
        // station had been disconnected first (2026-12-08, `wifi off` with the
        // driver kept -> `ble spam`: the BLE bring-up was then refused while the
        // memory sat in the driver), and a raw esp_wifi_deinit() from here is
        // worse: it leaves the Arduino object believing it is still up, and every
        // later mode() answers ESP_ERR_WIFI_NOT_INIT until the next boot.
        WiFi.disconnect(true, true);
        delay(200);
        WiFi.mode(WIFI_OFF);
        delay(300);
    }
    
    // Recheck after freeing WiFi
    if (radioHasMemForBle()) {
        Serial.printf(
            "[RAM] WiFi freed, free internal %u, DMA block %u\n",
            (unsigned)radioFreeInternal(),
            (unsigned)radioLargestDmaBlock()
        );
        return true;
    }

    // The web UI keeps its own socket buffers alive even when WiFi is off.
    cleanlyStopWebUiForWiFiFeature();
    delay(60);

    // Last chance: one contiguous DMA block is what the controller needs for
    // its largest single allocation. With that present, try anyway - bleInit()
    // returns the memory if the host side does not fit.
    if (radioFreeInternal() >= RADIO_BLE_MIN_INTERNAL_TRY &&
        radioLargestDmaBlock() >= RADIO_BLE_MIN_DMA_BLOCK) {
        Serial.printf(
            "[RAM] tight but attempting BLE: free internal %u, DMA block %u\n",
            (unsigned)radioFreeInternal(),
            (unsigned)radioLargestDmaBlock()
        );
        return true;
    }

    // Still not enough - return false, caller shows error
    Serial.printf(
        "[RAM] Still not enough for BLE: free internal %u (need %u), DMA block %u (need %u)\n",
        (unsigned)radioFreeInternal(),
        (unsigned)RADIO_BLE_MIN_INTERNAL_FREE,
        (unsigned)radioLargestDmaBlock(),
        (unsigned)RADIO_BLE_MIN_DMA_BLOCK
    );
    return false;
}

#endif // __RADIO_MEM_H__
