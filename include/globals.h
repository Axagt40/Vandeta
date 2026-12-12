#ifndef __GLOBALS__
#define __GLOBALS__

#include <precompiler_flags.h>

#include <interface.h>

// Globals.h

#define ALCOLOR TFT_RED

#include "SerialDevice.h"
#include "core/USBSerial/USBSerial.h"
#include "core/config.h"
#include "core/configPins.h"
#include "core/serial_commands/cli.h"
#include "core/startup_app.h"
#include <Arduino.h>
#include <ESP32Time.h>
#include <LittleFS.h>
#include <NTPClient.h>
#include <SPI.h>
#include <functional>
#include <io_expander/io_expander.h> //./lib/HAL
#include <vector>
extern io_expander ioExpander;

#if defined(HAS_RTC)
#if defined(HAS_RTC_PCF85063A)
#include "../lib/RTC/pcf85063_RTC.h"
extern pcf85063_RTC _rtc;
#else
#include "../lib/RTC/cplus_RTC.h"
extern cplus_RTC _rtc;
#endif
extern RTC_TimeTypeDef _time;
extern RTC_DateTypeDef _date;
#endif

// Declaração dos objetos TFT
#if defined(HAS_SCREEN)
#include <display/tft.h>
#include <tftLogger.h>
extern tft_logger tft;
extern tft_sprite sprite;
extern tft_sprite draw;
#else
#include <tftLogger.h>
extern tft_logger tft;
extern SerialDisplayClass &sprite;
extern SerialDisplayClass &draw;
#endif

#ifdef USE_BQ27220_VIA_I2C
#include <bq27220.h>
extern BQ27220 bq;
#endif

#ifdef USE_BQ25896
#include <XPowersLib.h>
extern XPowersPPM PPM;
#endif

#ifdef USE_BOOST /// to avoid t embed toggle otg on some codes
#include <XPowersLib.h>
extern XPowersPPM PPM;
#endif

extern int8_t interpreter_state; // 1 - stopped, 0 - background, 1 - waiting for foreground, 2 - foreground

extern BruceConfig bruceConfig;
extern BruceConfigPins bruceConfigPins;
extern SerialCli serialCli;
extern SerialDevice *serialDevice;
extern USBSerial USBserial;
extern StartupApp startupApp;

extern char timeStr[16];
extern SPIClass sdcardSPI;
extern SPIClass AUX_SPI;
extern bool clock_set;
extern time_t localTime;
extern struct tm *timeInfo;
extern ESP32Time rtc;
extern NTPClient timeClient;

extern int prog_handler; // 0 - Flash, 1 - LittleFS, 2 - Download

extern bool sdcardMounted; // inform if SD Cardis active or not

extern bool wifiConnected; // inform if wifi is active or not
extern bool isWebUIActive; // inform if WebUI is active or not

extern volatile int tftWidth;
extern volatile int tftHeight;

extern String wifiIP;

extern bool BLEConnected; // inform if BLE is active or not

extern bool gpsConnected; // inform if GPS is active or not

struct Option {
    String label;
    std::function<void()> operation;
    bool selected = false;
    bool enabled = true;
    bool (*hover)(void *hoverPointer, bool shouldRender);
    void *hoverPointer;
    bool hovered; // return to the remote (webui or app) if it is hovered on the loopoptions

    Option(
        const char *lbl, const std::function<void()> &op, bool sel = false,
        bool (*hov)(void *hoverPointer, bool shouldRender) = nullptr, void *ptr = nullptr, bool hvrd = false,
        bool en = true
    )
        : label(lbl), operation(op), selected(sel), enabled(en), hover(hov), hoverPointer(ptr),
          hovered(hvrd) {}

    Option(
        const String &lbl, const std::function<void()> &op, bool sel = false,
        bool (*hov)(void *hoverPointer, bool shouldRender) =
            nullptr, // hover lambda returns true if it already handled rendering
        void *ptr = nullptr, bool hvrd = false, bool en = true
    )
        : label(lbl), operation(op), selected(sel), enabled(en), hover(hov), hoverPointer(ptr),
          hovered(hvrd) {}
};

struct keyStroke { // DO NOT CHANGE IT!!!!!
    bool pressed = false;
    bool exit_key = false;
    bool fn = false;
    bool del = false;
    bool enter = false;
    bool alt = false;
    bool ctrl = false;
    bool gui = false;
    uint8_t modifiers = 0;
    std::vector<char> word;
    std::vector<uint8_t> hid_keys;
    std::vector<uint8_t> modifier_keys;

    // Clear function
    void Clear() {
        pressed = false;
        exit_key = false;
        fn = false;
        del = false;
        enter = false;
        alt = false;
        ctrl = false;
        gui = false;
        modifiers = 0;
        word.clear();
        hid_keys.clear();
        modifier_keys.clear();
    }
};

struct TouchPoint {
    bool pressed = false;
    uint16_t x;
    uint16_t y;

    // clear touch to better handle tasks
    void Clear(void) {
        pressed = false;
        x = 0;
        y = 0;
    }
};

extern TouchPoint touchPoint;
extern keyStroke KeyStroke;
extern std::vector<Option> options;
// The options vector of the menu that is actually on screen right now. Menus may
// use a local vector (which shadows the global `options`), so serial readback
// (ui/move/press, UISTATE, ui watch) must read this instead of the global one.
// Set by loopOptions() on entry and restored to the caller's menu on exit;
// nullptr when no menu is being drawn.
extern std::vector<Option> *activeOptions;

template <typename R, typename... Args>
std::function<void()> lambdaHelper(R (*callback)(Args...), std::decay_t<Args>... args) {
    return [=]() { (void)callback(args...); };
}

extern String fileToCopy;

extern const int bufSize;

extern bool returnToMenu; // variable to check and break loops to return to main menu

extern String cachedPassword;

extern int currentScreenBrightness;

// Screen sleep control variables
extern unsigned long previousMillis;
extern bool isSleeping;
extern bool isScreenOff;
extern bool dimmer;

extern volatile bool NextPress;

extern volatile bool PrevPress;

extern volatile bool UpPress;

extern volatile bool DownPress;

extern volatile bool SelPress;

extern volatile bool EscPress;
// Latched BACK request. taskInputHandler drops the key flags after ~75 ms, so a
// blocking operation (the card copy in Config > Backup) cannot rely on the flag
// itself still being set when it next looks. The input task sets this as it
// clears EscPress; whoever handles the cancel takes and clears it.
extern volatile bool CancelRequested;

extern volatile bool AnyKeyPress;

extern volatile bool NextPagePress;

extern volatile bool PrevPagePress;

extern volatile bool LongPress;

extern volatile bool SerialCmdPress;

extern volatile int forceMenuOption;

// One-shot: the WebUI was started in the background while a page was already on
// screen. Its draw log began empty, so the page has to be repainted once (on the
// task that owns the panel) before a browser can replay it. loopOptions() takes
// and clears this.
extern volatile bool webUiRepaintRequest;

extern volatile uint8_t menuOptionType; // updates when drawing loopoptions, to send to remote controller

extern String menuOptionLabel;

#ifdef HAS_ENCODER_LED
extern volatile int EncoderLedChange;
#endif

// Net pending rotary encoder steps, independent from NextPress/PrevPress,
// so a consumer can apply a whole backlog at once instead of one per redraw.
extern volatile int32_t RotaryNetSteps;

#ifdef HAS_ENCODER
// One lock for the queue. RotaryNetSteps is WRITTEN by the board's
// InputHandler() task and READ-DRAINED by the render task (loopOptions and the
// other drainRotarySteps() callers), so a bare `+=` / `-=` is a read-modify-write
// that two tasks can interleave: drain reads 3, the input task adds a detent
// (4), drain writes 3-3=0 and the detent is gone - a turn that silently did
// nothing, which is what "better but not perfect" felt like on the wheel.
// Both sides go through this mux, so a detent is always applied exactly once.
extern portMUX_TYPE rotaryMux;

static inline void rotaryAddSteps(int32_t delta) {
    portENTER_CRITICAL(&rotaryMux);
    RotaryNetSteps += delta;
    portEXIT_CRITICAL(&rotaryMux);
}

static inline int32_t drainRotarySteps() {
    portENTER_CRITICAL(&rotaryMux);
    int32_t steps = RotaryNetSteps;
    RotaryNetSteps -= steps;
    portEXIT_CRITICAL(&rotaryMux);
    return steps;
}
#endif

// A synthetic press (`press`/`nav` on the console, `move`, the WebUI navigator)
// used to only set the flag. On an encoder board that is not a press at all:
// check() takes NextPress/PrevPress out of RotaryNetSteps and reports "no press"
// when nothing is queued, so an injected Next moved nothing while an injected
// Prev worked - display.cpp reads PrevPress raw before check(). Publish the same
// one-detent event the wheel publishes (one step plus the wakeup flag), so the
// menu's drain loop, check() and the apps all see exactly one press, and a real
// detent and an injected one cannot be told apart or applied twice.
static inline void queueSyntheticPress(volatile bool &btn) {
    btn = true;
#ifdef HAS_ENCODER
    if (&btn == &NextPress) rotaryAddSteps(-1);
    else if (&btn == &PrevPress) rotaryAddSteps(1);
#endif
}

// The press was never read by the screen it was aimed at: drop the queued step
// with it, or the next menu would consume the leftover and move by itself.
// A consumed press has already cleared the flag, so this is a no-op for it.
static inline void retractSyntheticPress(volatile bool &btn) {
    if (!btn) return;
#ifdef HAS_ENCODER
    portENTER_CRITICAL(&rotaryMux);
    if (&btn == &NextPress) {
        if (RotaryNetSteps < 0) RotaryNetSteps += 1;
    } else if (&btn == &PrevPress) {
        if (RotaryNetSteps > 0) RotaryNetSteps -= 1;
    }
    portEXIT_CRITICAL(&rotaryMux);
#endif
    btn = false;
}

extern TaskHandle_t xHandle;
extern inline bool check(volatile bool &btn, bool resetButtonStatus = true) {

#ifndef USE_TFT_eSPI_TOUCH
    if (!btn) return false;
#ifdef HAS_ENCODER
    // NextPress/PrevPress here are rotary-encoder-derived, not raw mechanical
    // button reads -- the encoder's own quadrature decode already rejects
    // bounce, so the extra software debounce delay below is redundant for
    // these two flags and only adds latency to every scroll step. Skip it
    // for them; every other flag (SelPress, EscPress, etc.) keeps the
    // original suspend+delay+resume debounce untouched.
    //
    // Rotary steps have exactly ONE source of truth: RotaryNetSteps. The
    // PrevPress/NextPress flags are only a wakeup, and this read is what takes
    // a step out of that queue - so a step can never be applied twice.
    //
    // That is what made the encoder feel wrong before. The board InputHandler()
    // publishes a flag per step it has NOT yet published, while loopOptions()
    // applies the whole backlog from RotaryNetSteps in one pass. With two
    // consumers of two counters a fast spin was applied up to twice (the menu
    // drained N steps, then the flags still queued by the InputHandler moved
    // another N-1), and how much extra arrived depended on the 10 ms task
    // cadence - the "sometimes it jumps two rows, sometimes it goes backwards"
    // misinput. Reading a flag now means "take one pending step of this sign";
    // with nothing pending it reports no press instead of inventing one.
    // PrevPress = positive/clockwise step, NextPress = negative (same convention
    // as the board InputHandler()).
    if (&btn == &NextPress || &btn == &PrevPress) {
        if (!resetButtonStatus) return true; // query form: do not consume
        // "Test and take one step" has to be ONE atomic operation for the same
        // reason as the queue itself: a separate test followed by a decrement
        // can consume a detent the input task has just published, or miss one
        // that arrived in between.
        bool took = false;
        portENTER_CRITICAL(&rotaryMux);
        if (&btn == &PrevPress) {
            if (RotaryNetSteps > 0) { RotaryNetSteps -= 1; took = true; }
        } else {
            if (RotaryNetSteps < 0) { RotaryNetSteps += 1; took = true; }
        }
        portEXIT_CRITICAL(&rotaryMux);
        btn = false;
        if (!took) return false;
        AnyKeyPress = false;
        SerialCmdPress = false;
        return true;
    }
#endif
    vTaskSuspend(xHandle);
    if (resetButtonStatus) {
        btn = false;
        AnyKeyPress = false;
        SerialCmdPress = false;
    }
    delay(10);
    vTaskResume(xHandle);
    return true;
#else

    InputHandler();
    if (!btn) return false;
    btn = false;
    AnyKeyPress = false;
    SerialCmdPress = false;
    return true;

#endif
}

extern gpio_num_t mic_bclk_pin; // used to configure Cardputer ADV Microphone

#endif
