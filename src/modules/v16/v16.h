#ifndef __VANDETA_V16_H
#define __VANDETA_V16_H

// Vandeta 1.6 official feature set (tasknew).
//
// Everything here is additive: the existing radios, menus and jammer stay as
// they are. New buffers are allocated from PSRAM; helpers log internal/PSRAM
// free heap before and after each operation so `mem` stays auditable.

#include <Arduino.h>

struct V16MemMark {
    size_t internalBefore;
    size_t psramBefore;
};

V16MemMark v16MemBegin(const char *feature);
void v16MemEnd(const char *feature, const V16MemMark &mark);

// ── 2. Correlated session log + bundle ─────────────────────────────────────
bool v16SessionStart(const char *label);
bool v16SessionStop(String &outPath);
void v16SessionFlush();
void v16SessionTick();
bool v16SessionActive();
String v16SessionStatus();
bool v16SessionBundle(String &outDir, String &outSummary, String &err);
void v16SessionLog(const char *source, int channel, int rssi, const char *label, const char *text);
void v16SessionNoteCapture(const char *path);

// ── 7. Optional position sources ───────────────────────────────────────────
bool v16PosManual(double lat, double lon, double alt);
bool v16PosParseNmea(const char *line, bool *gotFix = nullptr);
bool v16PosI2c(bool on);
bool v16PosFeed(uint32_t waitMs, String &outSummary, String &err);
bool v16PosStatus(String &out);
bool v16PosLive(double *lat, double *lon, double *alt, const char **source);
void v16PosTick();

// ── 3. nRF24 waterfall + proximity ────────────────────────────────────────
int v16NrfWaterfall(uint32_t seconds, bool draw);
bool v16NrfProx(const char *addr, uint32_t seconds, String &outSummary);

// ── 4/5. Sub-GHz relay + RSSI-gated recorder ───────────────────────────────
bool v16ParseBandMHz(const String &token, float &mhz);
bool v16SubghzRelay(float fromMhz, float toMhz, int reps, String &outSummary);
bool v16Recgate(float thresholdDb, uint32_t seconds, String &outSummary);

// ── 6. WiFi PMKID / handshake harvest ──────────────────────────────────────
bool v16WifiPmkid(const String &bssid, String &outSummary, String &err);
bool v16WifiHarvest(const String &bssid, String &outSummary, String &err);

// ── 8. BLE advertisement clone ─────────────────────────────────────────────
bool v16BleClone(int index, bool rotate, uint32_t durationMs, String &outSummary, String &err);

// ── Menu rows ──────────────────────────────────────────────────────────────
void v16SessionMenu();
void v16PosMenu();
void v16NrfWaterfallMenu();
void v16NrfProxMenu();
void v16SubghzRelayMenu();
void v16RecgateMenu();
void v16WifiPmkidMenu();
void v16BleCloneMenu();
void v16IrLoopbackMenu();

#endif
