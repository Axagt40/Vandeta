#include "core/display.h"
#include "core/scrollableTextArea.h"
#include "countersurv.h"
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <globals.h>

 // the panel half: the same two passes the console exposes, shown on the
// encoder display. Nothing is invented here - the page runs the capture and
// prints its report, so a finding on the screen is a finding `bluewatch` or
// `blecadence` would also print.
namespace CounterSurv {

static void showReport(const String &title, const String &text) {
    ScrollableTextArea area = ScrollableTextArea(title);
    area.fromString(text);
    area.show();
}

// A capture blocks for 15-30 s. The old page returned to the menu and drew
// nothing until the report existed, which read as a freeze. This is a real
// progress screen: it is painted before the scan starts and a small task fills
// the bar while the capture task works. The capture itself never draws, so the
// bar is the only writer to the panel during the wait.
static volatile bool s_progDone = true;
static volatile int s_progSecs = 15;
static volatile uint32_t s_progStart = 0;

static void csProgressTask(void *) {
    const int x = 18, y = 106, w = tftWidth - 36, h = 14;
    while (!s_progDone) {
        const uint32_t elapsed = millis() - s_progStart;
        const uint32_t total = (uint32_t)s_progSecs * 1000u;
        int pct = total ? (int)((uint64_t)elapsed * 100u / total) : 100;
        if (pct > 100) pct = 100;
        tft.fillRect(x, y, w * pct / 100, h, bruceConfig.priColor);
        vTaskDelay(pdMS_TO_TICKS(150));
    }
    vTaskDelete(nullptr);
}

static void csProgressBegin(const char *title, const String &line, int seconds) {
    drawMainBorderWithTitle(title);
    tft.setTextSize(FP);
    tft.setTextColor(bruceConfig.priColor, bruceConfig.bgColor);
    tft.drawString(line, 12, 46);
    tft.setTextColor(bruceConfig.secColor, bruceConfig.bgColor);
    tft.drawString("Capture in progress - the report follows.", 12, 66);
    tft.drawString("Do not press BACK until it finishes.", 12, 82);

    const int x = 18, y = 106, w = tftWidth - 36, h = 14;
    tft.drawRect(x - 1, y - 1, w + 2, h + 2, bruceConfig.secColor);
    tft.fillRect(x, y, w, h, bruceConfig.bgColor);

    s_progSecs = seconds;
    s_progStart = millis();
    s_progDone = false;
    if (xTaskCreate(csProgressTask, "csProgress", 3072, nullptr, 1, nullptr) != pdPASS) {
        s_progDone = true; // no bar is still better than a blocked screen
    }
}

static void csProgressEnd() {
    s_progDone = true;
    vTaskDelay(pdMS_TO_TICKS(200)); // let the task leave the panel
}

void dashboard() {
    int last = 0;
    while (true) {
        std::vector<Option> opts = {
            {"WiFi 15s + BLE 15s",
             []() {
                 csProgressBegin("Blue Team", "WiFi scan, then BLE cadence", 30);
                 String report = run(15, true);
                 report += "\n";
                 report += bleCadence(15);
                 csProgressEnd();
                 showReport("Blue Team", report);
             }                         },
            {"WiFi 15s",
             []() {
                 csProgressBegin("Blue Team", "WiFi capture, 15 seconds", 15);
                 String report = run(15, true);
                 csProgressEnd();
                 showReport("Blue Team", report);
             }},
            {"BLE cadence 20s",
             []() {
                 csProgressBegin("BLE Cadence", "BLE cadence, 20 seconds", 20);
                 String report = bleCadence(20);
                 csProgressEnd();
                 showReport("BLE Cadence", report);
             }},
            {"Back", []() {}},
        };

        const int selected = loopOptions(opts, MENU_TYPE_SUBMENU, "Counter-Surveillance", last);
        if (selected == -1 || selected == (int)opts.size() - 1) return;
        last = selected;
    }
}

// One press: run the BLE pass and show it. Used by BLE > BLE Attacks.
//
// The old version called bleCadence() first and only drew when the 20 s scan
// finished, so the menu looked frozen and the press appeared to do nothing.
// Paint the scan state immediately; the report replaces it when the pass ends.
void blePage() {
    Serial.println("[BLEUI] cadence start 20s");
    drawMainBorderWithTitle("BLE Cadence");
    tft.setTextColor(bruceConfig.priColor, bruceConfig.bgColor);
    tft.drawString("Scanning advertisements...", 10, 44);
    tft.drawString("20 seconds, all BLE channels", 10, 62);
    tft.drawString("Please wait", 10, 80);
    vTaskDelay(pdMS_TO_TICKS(60));
    String report = bleCadence(20);
    // Print before the report takes over: the pass is over, the page stays
    // open until the user leaves it, so a host driving the menu cannot wait
    // for this line after the report is on screen.
    Serial.println("[BLEUI] cadence done");
    showReport("BLE Cadence", report);
}

} // namespace CounterSurv
