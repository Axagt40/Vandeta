#include "rf_freq_analyzer.h"
#include "rf_utils.h"
#include "core/display.h"
#include "core/mykeyboard.h"
#include "core/settings.h"
#include "structs.h"
#include <algorithm>
#include <math.h>
#include <string.h>
#include <vector>

 // --------------------------------------------------------------------------
// Frequency Analyzer - Flipper Zero look and behaviour, in Bruce's colours
//
// Faithful reproduction of the Flipper Zero Sub-GHz "Frequency Analyzer":
//
 // * one big frequency readout (000.000 MHz when idle),
 // * the last three frequencies that were detected,
 // * an RSSI meter,
 // * a second page (LEFT/RIGHT) with Flipper's log of detected frequencies.
//
// Flipper's panel is drawn black-on-white and appears BLACK-on-ORANGE on the
// hardware. As requested, every "black" element (title, digits, outlines, the
// bars) is drawn in Bruce's UI colour and the orange background becomes black.
// The inverted highlight Flipper uses while a signal is present (a filled box
// with knocked-out digits) becomes a Bruce-colour box with black digits.
//
// Sweep: a FAST HOP across the three CC1101 bands in 500 kHz steps with the
// widest OOK filter, not the 57-entry preset list with a 2 ms settle per step.
// 500 kHz is the widest grid that still has no gap with the +/-325 kHz filter,
// and 300 us is about the shortest settle a CC1101 RSSI tolerates, so a full
// 300-928 MHz pass is ~0.25 s and every frequency in between is looked at -
// including the 433.42/434.42 MHz keyfobs a preset list only approximates.
//
// The moment a step clears the noise floor the hop STOPS on that frequency: a
// 25 kHz fine pass over +/-300 kHz pins the carrier down, the readout is held
// (Flipper's sample_hold_counter) and the hop resumes from the next step. That
// is the "press a car keyfob and read the number" behaviour, at hop speed.
 // --------------------------------------------------------------------------

#define FA_HOLD_MS 1200    // the readout is held this long once a signal stops
#define FA_NOISE_MARGIN 6  // dB over the running noise floor = a detection
// Flipper's SUBGHZ_FREQUENCY_ANALYZER_THRESHOLD is -93 dBm, and rf_scan() uses
// the same floor. -80 here was the reason a car keyfob pressed a couple of
// metres away never lit the analyzer: an ordinary OOK remote lands around
 // 82..-90 dBm on this antenna, i.e. under the old absolute cut-off, while the
// noise floor (also -80..-90) stayed below it.
#define FA_MIN_ABS (-93) // never treat anything weaker than this as a signal
#define FA_BIG_SIZE 5    // text size of the big number
#define FA_MAIN_ROWS 3   // history lines (Flipper)
#define FA_LOG_ROWS 5    // log rows visible at once
#define FA_LOG_MAX 60    // Flipper: LOG_FREQUENCY_MAX_ITEMS

 // -- fast hop ---------------------------------------------------------------
#define FA_BAND_COUNT 3
static const float FA_BANDS[FA_BAND_COUNT][2] = {
    {300.0f, 348.0f},
    {387.0f, 464.0f},
    {779.0f, 928.0f},
};
#define FA_HOP_STEP 0.5f    // MHz; the 650 kHz filter (+/-325 kHz) leaves no gap
#define FA_HOP_SETTLE_US 300 // RSSI/AGC settle after a retune (Flipper used 2 ms)
#define FA_COARSE_BW 650    // Flipper's Ook650 preset
#define FA_FINE_BW 58       // Flipper's narrow fine-pass filter
#define FA_FINE_STEP 0.025f // 25 kHz
#define FA_FINE_SPAN 0.30f  // +/-300 kHz around the hit
#define FA_FINE_SETTLE_US 700
#define FA_NOISE_SAMPLES 24 // median window for the running noise floor
#define FA_RSSI_REF (-95)   // RSSI -> bar reference (Flipper's threshold)

struct FaLogItem {
    float freq;
    uint8_t count;
    int rssiMax;
    uint32_t seq;
};

 // --------------------------------------------------------------------------
// Small helpers
 // --------------------------------------------------------------------------

// One fast-hop RSSI read. Same shared-SPI handshake as the slow path, but one
// settle and one read: two settled reads cost the same as two settled hops.
// One hop step under a single RF lock. setMHZ()/rfGetRssi() take the same
// (recursive) lock themselves, so the patch slots are still honoured; holding
// it across the settle means the display bus is claimed once per hop instead of
// twice. There is also no tft.drawPixel() handshake: the lock already owns the
// display's bus, and a full TFT transaction per hop was a slice of the step.
static int fa_fastRssiAt(float f) {
    rf_spi_lock();
    setMHZ(f);
    delayMicroseconds(FA_HOP_SETTLE_US);
    int rssi = rfGetRssi();
    rf_spi_unlock();
    return rssi;
}

// Narrow pass over +/-300 kHz at 25 kHz. Returns the frequency of the strongest
// bin; `outRssi` gets that bin's level. The caller keeps the coarse result when
// the fine pass cannot confirm it (a short press can end mid-scan).
static float fa_fineScan(float centre, int *outRssi) {
    rfSetRxBW(FA_FINE_BW);
    int best = -127;
    float bestF = centre;
    for (float f = centre - FA_FINE_SPAN; f <= centre + FA_FINE_SPAN + 1e-4f; f += FA_FINE_STEP) {
        if (EscPress) break;
        setMHZ(f);
        delayMicroseconds(FA_FINE_SETTLE_US);
        int r = rfGetRssi();
        if (r > best) {
            best = r;
            bestF = f;
        }
    }
    rfSetRxBW(FA_COARSE_BW);
    *outRssi = best;
    return bestF;
}

// Advance one 500 kHz hop. Returns true when a full pass just finished (the
// band cursor wrapped), which is also when the pass timing is logged.
static bool fa_nextHop(int &band, float &f) {
    f += FA_HOP_STEP;
    while (band < FA_BAND_COUNT && f > FA_BANDS[band][1] + 1e-3f) {
        band++;
        if (band < FA_BAND_COUNT) f = FA_BANDS[band][0];
    }
    if (band >= FA_BAND_COUNT) {
        band = 0;
        f = FA_BANDS[0][0];
        return true;
    }
    return false;
}

// Running noise floor: 25th percentile of the last FA_NOISE_SAMPLES hop
// readings. A percentile cannot be dragged up by a busy part of the band the
// way a median can (a whole-band median sat at -90 dBm here, which put the
// threshold at -82 and hid ordinary keyfobs around -85), and it cannot be
// dragged down by one anomalous bin the way a minimum can. 24 entries, one
// insertion sort per hop.
static int fa_noiseRing[FA_NOISE_SAMPLES];
static int fa_noiseIdx = 0;

static int fa_noiseFloor() {
    int tmp[FA_NOISE_SAMPLES];
    memcpy(tmp, fa_noiseRing, sizeof(tmp));
    for (int i = 1; i < FA_NOISE_SAMPLES; i++) {
        int key = tmp[i];
        int j = i - 1;
        while (j >= 0 && tmp[j] > key) {
            tmp[j + 1] = tmp[j];
            j--;
        }
        tmp[j + 1] = key;
    }
    return tmp[FA_NOISE_SAMPLES / 4];
}

// Flipper's SNPRINTF_FREQUENCY: "%03ld.%03ld" MHz, e.g. 433.920 / 000.000.
static void fa_freqText(char *buf, size_t n, float mhz) {
    long khz = lroundf(mhz * 1000.0f);
    if (khz < 0) khz = 0;
    snprintf(buf, n, "%03ld.%03ld", khz / 1000, khz % 1000);
}

// RSSI (dBm) -> Flipper-style bar count.
static int fa_bar(int rssi) {
    int b = rssi - FA_RSSI_REF;
    return b < 0 ? 0 : b;
}

// Flipper's I_Internal_ant_1_9x11 antenna icon, 16x20 with lines.
static void fa_drawAntenna(int x, int y, uint16_t col) {
    tft.drawFastVLine(x + 8, y + 7, 12, col);
    tft.drawLine(x + 8, y + 7, x + 1, y + 1, col);
    tft.drawLine(x + 8, y + 7, x + 15, y + 1, col);
    tft.drawFastHLine(x + 1, y + 19, 15, col);
}

// Flipper's subghz_frequency_analyzer_draw_rssi: staggered columns.
static void fa_drawRssiMeter(int x, int baseY, int rssi) {
    int n = fa_bar(rssi);
    if (n <= 0) return;
    n = n / 3 + 2;
    if (n > 20) n = 20;
    int col = 0;
    for (int i = 1; i < n; i++) {
        if (i % 4) {
            col++;
            tft.fillRect(x + 5 * i, baseY - col, 4, col, bruceConfig.priColor);
        }
    }
}

// Flipper's subghz_frequency_analyzer_draw_log_rssi: a dotted horizontal gauge.
static void fa_drawLogRssi(int x, int y, int rssi) {
    int n = fa_bar(rssi);
    if (n <= 0) return;
    if (n > 54) n = 54;
    for (int i = 1; i < n; i++) {
        if (i % 5) tft.fillRect(x + 2 * i, y - 12, 2, 12, bruceConfig.priColor);
    }
}

static const char *fa_orderName(int order) {
    switch (order) {
        case 0: return "seq desc";
        case 1: return "seq asc";
        case 2: return "freq asc";
        default: return "count desc";
    }
}

static bool fa_orderLess(const FaLogItem &a, const FaLogItem &b, int order) {
    switch (order) {
        case 0: return a.seq > b.seq;
        case 1: return a.seq < b.seq;
        case 2: return a.freq < b.freq;
        default: return a.count > b.count;
    }
}

static void fa_sortLog(std::vector<FaLogItem> &log, int order) {
    // Insertion sort: the list is tiny (<= 60) and almost always ordered.
    for (size_t i = 1; i < log.size(); i++) {
        FaLogItem key = log[i];
        size_t j = i;
        while (j > 0 && fa_orderLess(key, log[j - 1], order)) {
            log[j] = log[j - 1];
            j--;
        }
        log[j] = key;
    }
}

 // --------------------------------------------------------------------------
// Layout (Flipper 128x64 scaled to the panel; all in Bruce colours on black)
 // --------------------------------------------------------------------------
#define FA_TITLE_Y 3
#define FA_BOX_X 6
#define FA_BOX_Y 40
#define FA_BOX_W (tftWidth - 12)
#define FA_BOX_H 58
#define FA_HIST_X (tftWidth / 2 + 10)
#define FA_HIST_Y 106
#define FA_HIST_STEP 22
#define FA_RSSI_Y 162

static void fa_drawMainStatic() {
    tft.setTextSize(2);
    tft.setTextColor(bruceConfig.priColor, TFT_BLACK);
    tft.setCursor(3, FA_TITLE_Y);
    tft.print("Frequency Analyzer");
    fa_drawAntenna(tftWidth - 22, 4, bruceConfig.priColor);
    tft.setCursor(3, FA_HIST_Y);
    tft.print("RSSI");
}

static void fa_drawMainDynamic(float shownFreq, int shownRssi, bool highlight, const float *history) {
    char buf[16];

 // --- big readout -------------------------------------------------------
    fa_freqText(buf, sizeof(buf), shownFreq);
    if (highlight) {
        tft.fillRect(FA_BOX_X, FA_BOX_Y, FA_BOX_W, FA_BOX_H, bruceConfig.priColor);
        tft.setTextColor(TFT_BLACK, bruceConfig.priColor);
    } else {
        tft.fillRect(FA_BOX_X, FA_BOX_Y, FA_BOX_W, FA_BOX_H, TFT_BLACK);
        tft.setTextColor(bruceConfig.priColor, TFT_BLACK);
    }
    tft.setTextSize(FA_BIG_SIZE);
    tft.setCursor(FA_BOX_X + 16, FA_BOX_Y + 9);
    tft.print(buf);
    tft.setTextSize(2);
    tft.setCursor(FA_BOX_X + FA_BOX_W - 46, FA_BOX_Y + 21);
    tft.print("MHz");

 // --- history (three lines, like Flipper) -------------------------------
    tft.setTextColor(bruceConfig.priColor, TFT_BLACK);
    tft.setTextSize(2);
    for (int i = 0; i < FA_MAIN_ROWS; i++) {
        int y = FA_HIST_Y + i * FA_HIST_STEP;
        tft.fillRect(FA_HIST_X, y, 96, 18, TFT_BLACK);
        if (history[i] > 0) {
            fa_freqText(buf, sizeof(buf), history[i]);
        } else {
            strcpy(buf, "---.---");
        }
        tft.setCursor(FA_HIST_X + 2, y);
        tft.print(buf);
        tft.fillRect(FA_HIST_X + 98, y, 44, 18, TFT_BLACK);
        tft.setCursor(FA_HIST_X + 100, y);
        tft.print("MHz");
    }

 // --- RSSI meter --------------------------------------------------------
    tft.fillRect(44, FA_RSSI_Y - 46, 130, 50, TFT_BLACK);
    fa_drawRssiMeter(50, FA_RSSI_Y, shownRssi);
}

static void fa_drawLogStatic(int order) {
    tft.setTextSize(2);
    tft.setTextColor(bruceConfig.priColor, TFT_BLACK);
    tft.setCursor(3, FA_TITLE_Y);
    tft.print(String("Frequency Analyzer [") + fa_orderName(order) + "]");
}

static void fa_drawLogDynamic(const std::vector<FaLogItem> &log, int scroll) {
    char buf[16];
    const int y0 = 34;
    const int step = 26;
    tft.setTextSize(2);
    tft.setTextColor(bruceConfig.priColor, TFT_BLACK);

    if (log.empty()) {
        tft.fillRect(0, y0, tftWidth, step * FA_LOG_ROWS, TFT_BLACK);
        int bx = tftWidth / 2 - 84;
        tft.drawRoundRect(bx, y0 + 8, 168, 26, 6, bruceConfig.priColor);
        tft.setCursor(bx + 58, y0 + 14);
        tft.print("No records");
        return;
    }

    for (int i = 0; i < FA_LOG_ROWS; i++) {
        int y = y0 + i * step;
        tft.fillRect(0, y, tftWidth - 14, 20, TFT_BLACK);
        int idx = scroll + i;
        if (idx >= (int)log.size()) continue;
        const FaLogItem &it = log[idx];
        fa_freqText(buf, sizeof(buf), it.freq);
        tft.setCursor(6, y);
        tft.print(buf);
        tft.setCursor(FA_HIST_X - 40, y);
        tft.print(String(it.count));
        fa_drawLogRssi(FA_HIST_X - 40 + 70, y + 18, it.rssiMax);
    }

    // Scrollbar, like Flipper's elements_scrollbar_pos.
    tft.fillRect(tftWidth - 10, y0, 8, step * FA_LOG_ROWS, TFT_BLACK);
    if ((int)log.size() > FA_LOG_ROWS) {
        int trackH = step * FA_LOG_ROWS;
        int maxScroll = (int)log.size() - FA_LOG_ROWS;
        int barH = trackH * FA_LOG_ROWS / (int)log.size();
        if (barH < 10) barH = 10;
        int barY = y0 + (trackH - barH) * scroll / (maxScroll > 0 ? maxScroll : 1);
        tft.drawFastVLine(tftWidth - 6, y0, trackH, TFT_DARKGREY);
        tft.fillRect(tftWidth - 8, barY, 5, barH, bruceConfig.priColor);
    }
}

 // --------------------------------------------------------------------------
// Main
 // --------------------------------------------------------------------------
void rf_freq_analyzer() {
    if (bruceConfigPins.rfModule != CC1101_SPI_MODULE) {
        displayError("Frequency Analyzer needs a CC1101!", true);
        return;
    }

    if (!initRfModule("rx", 433.92f)) {
        displayError("CC1101 not found!", true);
        return;
    }
    rfSetRxBW(FA_COARSE_BW);

    std::vector<FaLogItem> log;
    float history[3] = {0, 0, 0};
    float shownFreq = 0;
    float lastHitFreq = 0;
    int shownRssi = 0;
    bool locked = false;    // a signal is present right now
    bool highlight = false; // Flipper's inverted readout box
    uint32_t holdUntil = 0; // millis() at which the readout falls back to 000.000
    int fragment = 0;       // 0 = main (Flipper), 1 = log page
    int scroll = 0;
    int order = 0;
    uint32_t lastFreqKhz = 0;
    uint32_t seqCounter = 0;
    bool fullRedraw = true;
    uint32_t lastPaint = 0;

    // Fast-hop cursor: persists across the loop so a detection resumes from the
    // next step instead of restarting the band.
    int hopBand = 0;
    float hopFreq = FA_BANDS[0][0];
    for (int i = 0; i < FA_NOISE_SAMPLES; i++) fa_noiseRing[i] = -105;
    fa_noiseIdx = 0;
    uint32_t passStart = millis();
    uint16_t passSteps = 0;

    while (true) {
        if (check(EscPress)) break;

 // --- page switching / log controls ---------------------------------
        if (fragment == 0) {
            if (check(PrevPress) || check(NextPress) || check(DownPress)) {
                fragment = 1;
                scroll = 0;
                fullRedraw = true;
            }
        } else {
            if (check(SelPress)) {
                order = (order + 1) % 4;
                fa_sortLog(log, order);
                fullRedraw = true;
            }
            if (check(UpPress)) {
                if (scroll > 0) scroll--;
                fullRedraw = true;
            }
            if (check(DownPress)) {
                if (scroll + FA_LOG_ROWS < (int)log.size()) scroll++;
                fullRedraw = true;
            }
            if (check(PrevPress) || check(NextPress)) {
                fragment = 0;
                fullRedraw = true;
            }
        }
        if (fullRedraw) {
            tft.fillScreen(TFT_BLACK);
            fullRedraw = false;
            lastPaint = 0;
        }

 // --- one fast-hop step ---------------------------------------------
        // The cursor advances first, so a hit is analysed here and the sweep
        // carries on from the NEXT frequency rather than re-testing this one.
        const float hopF = hopFreq;
        const bool passDone = fa_nextHop(hopBand, hopFreq);
        passSteps++;
        int rssi = fa_fastRssiAt(hopF);

        fa_noiseRing[fa_noiseIdx] = rssi;
        fa_noiseIdx = (fa_noiseIdx + 1) % FA_NOISE_SAMPLES;
        int threshold = fa_noiseFloor() + FA_NOISE_MARGIN;
        if (threshold < FA_MIN_ABS) threshold = FA_MIN_ABS;

        bool signal = rssi > threshold;
        if (signal) {
            // STOP on this frequency: pin it down with the narrow filter before
            // hopping on. The hint must survive the fine pass - a 300 us hop
            // read can catch an unsettled AGC spike, and a real carrier is
            // still there 20 ms later - so an unconfirmed hint is noise, not a
            // frequency to hold on screen. A short press that ends inside the
            // fine pass is the one that can be lost this way, and a press is
            // 50-300 ms, far longer than the pass.
            int fineRssi = rssi;
            float fineF = fa_fineScan(hopF, &fineRssi);
            if (fineRssi > threshold) {
                rssi = fineRssi;
            } else {
                signal = false;
            }

            shownFreq = fineF;
            lastHitFreq = fineF;
            shownRssi = rssi;
            highlight = true;
            holdUntil = millis() + FA_HOLD_MS;
            locked = true;
            lastPaint = 0; // paint the detection immediately

 // --- log update (Flipper's log_frequency_update) ---------------
            uint32_t khz = (uint32_t)lroundf(fineF * 1000.0f);
            bool needInsert = khz != lastFreqKhz;
            int found = -1;
            for (size_t i = 0; i < log.size(); i++) {
                if ((uint32_t)lroundf(log[i].freq * 1000.0f) == khz) {
                    found = (int)i;
                    break;
                }
            }
            if (found >= 0) {
                if (rssi > log[found].rssiMax) log[found].rssiMax = rssi;
                if (needInsert && log[found].count < 255) {
                    log[found].count++;
                    fa_sortLog(log, order);
                }
            } else if (needInsert && log.size() < FA_LOG_MAX) {
                log.push_back({fineF, 1, rssi, seqCounter++});
                fa_sortLog(log, order);
            }
            lastFreqKhz = khz;
        } else {
            highlight = false;
            // The number stays on screen, un-highlighted, until the hold runs
            // out; then it falls back to 000.000 (Flipper's sample_hold_counter).
            if ((int32_t)(millis() - holdUntil) >= 0) {
                shownFreq = 0;
                shownRssi = 0;
                if (locked) {
                    // Signal ended: push the last hit into the three-line
                    // history (Flipper). Use the hit itself - shownFreq has just
                    // been cleared.
                    history[2] = history[1];
                    history[1] = history[0];
                    history[0] = lastHitFreq;
                    locked = false;
                }
            }
        }

        if (passDone) {
            if (bruceConfig.usbDebug) {
                Serial.printf(
                    "[FA] fast hop pass %lums, %u steps, floor %d dBm, threshold %d dBm\n",
                    (unsigned long)(millis() - passStart),
                    (unsigned)passSteps,
                    fa_noiseFloor(),
                    threshold
                );
            }
            passStart = millis();
            passSteps = 0;
        }

 // --- paint ---------------------------------------------------------
        // The hop is the whole point, so the panel is refreshed on a timer
        // instead of on every step; a detection and a page change force it.
        const uint32_t now = millis();
        if (lastPaint == 0 || (uint32_t)(now - lastPaint) >= 200) {
            if (fragment == 0) {
                fa_drawMainStatic();
                fa_drawMainDynamic(shownFreq, shownRssi, highlight, history);
            } else {
                fa_drawLogStatic(order);
                fa_drawLogDynamic(log, scroll);
            }
            lastPaint = now;
        }

        // Yield to the rest of the system every so often: a 1 ms delay per hop
        // would cut the sweep to a quarter of its speed for no reason, and this
        // loop is the only task that needs the render lock.
        if ((passSteps & 31) == 0) vTaskDelay(pdMS_TO_TICKS(1));
    }

    returnToMenu = true;
    deinitRfModule();
}
