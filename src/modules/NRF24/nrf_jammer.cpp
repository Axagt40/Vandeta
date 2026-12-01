#include "nrf_jammer.h"
#include "core/display.h"
#include "core/mykeyboard.h"
#include "nrf_common.h"
#include <cstring>
#include <globals.h>

/*
    Jam types (Sel starts/pauses; hold Sel while paused cycles the type):

      Sequential  - walk the mode's channel list in order, retune every loop
      FHSS        - same, in shuffled order
      Enchanted   - walk the same list in order, but hold a LOCKED carrier on
                    each channel for ENCH_DWELL_US before moving on

    Sequential and FHSS are stock Bruce: same lists, same retune loop, so they
    jam exactly what they jam upstream. The one deliberate difference from
    upstream in the shared path is that the 30 s safety timeout is gone (it is a
    jammer; it runs until Esc).

    Why Enchanted exists: a sweep retunes RF_CH on every loop pass, i.e. every
    few microseconds. The nRF24 PLL needs ~130 us to settle after a channel
    change, so the carrier never fully locks onto a frequency - it chirps across
    the band and only a fraction of the radiated energy lands where the target
    listens. Holding a locked carrier for >= the lock time puts the full PA
    output exactly on that channel for the whole visit.

    Enchanted used to sample the nRF24's RPD bit on every channel before each
    rotation and park longer on the channels that carried energy. That is gone:
    the scan ran with the carrier switched OFF (the receiver cannot hear while
    the PA is up), so on start, and on every mode change, the first thing the
    mode did was stop transmitting for a whole sweep - measured on the board as
    "Enchanted does not jam at all, it listens first". It now transmits from the
    first microsecond and never stops: the visit is ENCH_DWELL_US of locked
    carrier on every channel of the list, in order, which is the same 1/N share
    of the air a sweep gets and is never narrower than one.

    The base dwell used to be 40 us, then 150 us (both below or at the PLL lock,
    so most of every visit was an off-frequency chirp). ENCH_DWELL_US is 15x the
    lock time, so the whole visit radiates on-frequency. A 40-channel rotation is
    ~80 ms, still inside a BLE connection event cadence.

    UI: this is the original single screen - Next/Prev scrolls the target list
    in place, the selection is remembered between visits, and nothing is
    radiated until the user asks for it. The screen opens PAUSED, and Sel is the
    start/pause button. Scrolling while running pauses first, so browsing the
    list can never transmit on the rows passed over (the rows used to retarget
    the running carrier, which radiated every intermediate target). Hold Sel
    while paused to cycle the jam type.
*/

#define ENCH_DWELL_US 2000 // 15x the ~130 us PLL lock: the whole visit is on-air

// How long a Sel press has to repeat before it counts as a hold (the board
// re-asserts SelPress about every 200 ms while the button is down).
#define SEL_HOLD_MS 450

// Enchanted's own BLE coverage, swapped in for the two BLE rows only. BLE data
// channel k sits at 2402 + 2k MHz, i.e. nRF24 channel 2 + 2k, so the 40 data
// channels span 2402-2480 MHz - while stock's `BLEch` list is 2..41 at 1 MHz
// spacing, i.e. 2402-2441 MHz, half the band. These live here and not in the
// mode table on purpose: the sweep types stay stock, the wider map is part of
// what makes Enchanted the improved one.
static byte enchBleChannels[] = {2,  4,  6,  8,  10, 12, 14, 16, 18, 20, 22, 24, 26, 28, 30, 32, 34, 36, 38, 40,
                                 42, 44, 46, 48, 50, 52, 54, 56, 58, 60, 62, 64, 66, 68, 70, 72, 74, 76, 78, 80};
// Advertising channels 37/38/39 are 2402/2426/2480 MHz = nRF 2/26/80; the rest
// are data channels near them, where a connection starts out.
static byte enchAdvChannels[] = {2, 26, 80, 4, 6, 24, 28, 52, 54, 56, 62, 64};

struct NrfJamMode {
    const char *name;
    byte *channels;
    size_t count;
    uint8_t bleKind; // 0: stock list, 1: BLEch, 2: BLE Adv Pri (Enchanted swaps its own map in)
};

static size_t enchRotate = 0;

static void shuffleChannels(uint8_t *arr, size_t count) {
    // count 0 underflows (size_t)-1 and walks off the array; a list that short
    // is not jammable anyway.
    if (count < 2) return;
    for (size_t i = count - 1; i > 0; i--) {
        size_t j = esp_random() % (i + 1);
        uint8_t tmp = arr[i];
        arr[i] = arr[j];
        arr[j] = tmp;
    }
}

/*
    The carrier is one piece of radio state, and the two RF24 calls that drive
    it are not symmetric: startConstCarrier() clears PRIM_RX but never powers the
    chip up, while stopConstCarrier() does power it down (per the datasheet, the
    only reliable way to turn a CONT_WAVE carrier off). So a start that follows
    a stop is a silent no-op - CE goes high on a chip in power-down and nothing
    is radiated. Every transition below therefore goes through these two
    helpers, and the power-up is explicit rather than implied by whichever call
    happened to run before.
*/
static NRF24_MODE jamMode = NRF_MODE_DISABLED;
static bool jamCarrierUp = false;

static void jamCarrierOn(uint8_t ch) {
    if (!CHECK_NRF_SPI(jamMode)) return;
    NRFradio.powerUp(); // required after any stopConstCarrier()
    NRFradio.startConstCarrier(RF24_PA_MAX, ch);
    jamCarrierUp = true;
}

static void jamCarrierOff() {
    if (CHECK_NRF_SPI(jamMode)) NRFradio.stopConstCarrier();
    jamCarrierUp = false;
}

static String enchTargetLine(uint8_t ch, size_t count) {
    if (count == 0) return String("no channels");
    return String("CH ") + String(ch) + " " + String(ENCH_DWELL_US) + "us";
}

void nrf_jammer() {
    int OnX = 0;
    uint8_t jamType = 0; // 0: Sequential, 1: FHSS, 2: Enchanted
    NRF24_MODE mode = nrf_setMode();
    int NRFOnline = 1;

    static const char *typeNames[] = {"Sequential", "FHSS", "Enchanted"};

    // Remembered between visits so the screen opens on the row that was used
    // last instead of always at the top of the list.
    static int jamLastTarget = 0;
    static int jamLastType = 0;

    // Test used to walk 2, 4, 6 ... 80 - only the even channels. That is the
    // BLE 2 MHz grid, so BLE got jammed and classic Bluetooth did not: it hops
    // on every 1 MHz channel, and half of them (the odd ones) were never
    // visited. Test is a broad check, so it now covers the whole 2402-2480 MHz
    // band at 1 MHz, high half first to keep the original starting point.
    byte Test_channels[] = {50, 51, 52, 53, 54, 55, 56, 57, 58, 59, 60, 61, 62, 63, 64, 65, 66, 67, 68, 69,
                            70, 71, 72, 73, 74, 75, 76, 77, 78, 79, 80, 2,  3,  4,  5,  6,  7,  8,  9,  10,
                            11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30,
                            31, 32, 33, 34, 35, 36, 37, 38, 39, 40, 41, 42, 43, 44, 45, 46, 47, 48, 49};

    byte wifi_channels[] = {2, 7, 12, 17, 22, 27, 32, 37, 42, 47, 52, 57, 62, 67, 72, 77};

    // Stock Bruce, unchanged (2..41 at 1 MHz spacing). The wider whole-band map
    // is Enchanted's alone - see enchBleChannels above.
    byte ble_channels[] = {2,  3,  4,  5,  6,  7,  8,  9,  10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21,
                           22, 23, 24, 25, 26, 27, 28, 29, 30, 31, 32, 33, 34, 35, 36, 37, 38, 39, 40, 41};

    byte ble_adv_priority[] = {37, 38, 39, 1, 2, 3, 25, 26, 27, 79, 80, 81};

    byte bluetooth_channels[] = {2,  3,  4,  5,  6,  7,  8,  9,  10, 11, 12, 13, 14, 15, 16, 17,
                                 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31, 32, 33,
                                 34, 35, 36, 37, 38, 39, 40, 41, 42, 43, 44, 45, 46, 47, 48, 49,
                                 50, 51, 52, 53, 54, 55, 56, 57, 58, 59, 60, 61, 62, 63, 64, 65,
                                 66, 67, 68, 69, 70, 71, 72, 73, 74, 75, 76, 77, 78, 79, 80};
    byte usb_channels[] = {32, 34, 36, 38, 40, 42, 44, 46, 48, 50, 52, 54, 56, 58, 60, 62, 64, 66, 68, 70};
    byte video_channels[] = {60, 62, 64, 66,  68,  70,  72,  74,  76,  78,  80,  82,  84,  86,  88,  90, 92,
                             94, 96, 98, 100, 102, 104, 106, 108, 110, 112, 114, 116, 118, 120, 122, 124};
    byte rc_channels[] = {1, 3, 5, 7, 9, 11, 13, 15, 17, 19, 21, 23, 25, 27, 29, 31, 33, 35, 37, 39};

    byte full_channels[] = {1,   2,   3,   4,   5,   6,   7,   8,   9,   10,  11,  12,  13,  14,  15,  16,
                            17,  18,  19,  20,  21,  22,  23,  24,  25,  26,  27,  28,  29,  30,  31,  32,
                            33,  34,  35,  36,  37,  38,  39,  40,  41,  42,  43,  44,  45,  46,  47,  48,
                            49,  50,  51,  52,  53,  54,  55,  56,  57,  58,  59,  60,  61,  62,  63,  64,
                            65,  66,  67,  68,  69,  70,  71,  72,  73,  74,  75,  76,  77,  78,  79,  80,
                            81,  82,  83,  84,  85,  86,  87,  88,  89,  90,  91,  92,  93,  94,  95,  96,
                            97,  98,  99,  100, 101, 102, 103, 104, 105, 106, 107, 108, 109, 110, 111, 112,
                            113, 114, 115, 116, 117, 118, 119, 120, 121, 122, 123, 124};
    byte zigbee_channels[] = {
        4,  5,  6,  // ch11
        9,  10, 11, // ch12
        14, 15, 16, // ch13
        19, 20, 21, // ch14
        24, 25, 26, // ch15
        29, 30, 31, // ch16
        34, 35, 36, // ch17
        39, 40, 41, // ch18
        44, 45, 46, // ch19
        49, 50, 51, // ch20
        54, 55, 56, // ch21
        59, 60, 61, // ch22
        64, 65, 66, // ch23
        69, 70, 71, // ch24
        74, 75, 76, // ch25
        79, 80, 81  // ch26
    };

    NrfJamMode modes[] = {
        {"Test        ", Test_channels,      sizeof(Test_channels) / sizeof(Test_channels[0]), 0          },
        {"WiFi        ", wifi_channels,      sizeof(wifi_channels) / sizeof(wifi_channels[0]), 0          },
        {"BLEch       ", ble_channels,       sizeof(ble_channels) / sizeof(ble_channels[0]), 1            },
        {"BLE Adv Pri ", ble_adv_priority,   sizeof(ble_adv_priority) / sizeof(ble_adv_priority[0]), 2    },
        {"Bluetooth   ", bluetooth_channels, sizeof(bluetooth_channels) / sizeof(bluetooth_channels[0]), 0},
        {"USB         ", usb_channels,       sizeof(usb_channels) / sizeof(usb_channels[0]), 0            },
        {"Video Stream", video_channels,     sizeof(video_channels) / sizeof(video_channels[0]), 0        },
        {"RC          ", rc_channels,        sizeof(rc_channels) / sizeof(rc_channels[0]), 0              },
        {"Zigbee      ", zigbee_channels,    sizeof(zigbee_channels) / sizeof(zigbee_channels[0]), 0      },
        {"Full        ", full_channels,      sizeof(full_channels) / sizeof(full_channels[0]), 0          }
    };
    const int modeCount = (int)(sizeof(modes) / sizeof(modes[0]));

    if (nrf_start(mode)) {
        jamMode = mode;

        int modeIndex = jamLastTarget;
        if (modeIndex < 0 || modeIndex >= modeCount) modeIndex = 0;
        jamType = (uint8_t)(jamLastType % 3);

        int hopIndex = 0;
        bool redraw = true;
        bool need_reshuffle = true;
        uint8_t shuffled_idx[128];
        int targetY = -1;
        uint32_t lastTargetDraw = 0;
        uint8_t parkedCh = 0;

        // The screen opens paused: no carrier, nothing radiated until Sel.
        bool paused = true;
        bool need_restart = false;

        if (CHECK_NRF_SPI(mode)) {
            // PA, address, payload and rate BEFORE the carrier. setDataRate()
            // masks RF_SETUP with 0b11000111, which clears the CONT_WAVE and
            // PLL_LOCK bits startConstCarrier() sets - doing it afterwards
            // quietly left the carrier unlocked on every entry.
            NRFradio.setPALevel(RF24_PA_MAX);
            NRFradio.setAddressWidth(5);
            NRFradio.setPayloadSize(2);
            if (!NRFradio.setDataRate(RF24_2MBPS)) {
                Serial.println("Failed to set data rate to 2Mbps, trying 1Mbps");
                if (!NRFradio.setDataRate(RF24_1MBPS)) {
                    Serial.println("Failed to set data rate to 1Mbps, trying 250kbps");
                    if (!NRFradio.setDataRate(RF24_250KBPS)) {
                        Serial.println("Failed to set data rate to 250kbps, giving up");
                    }
                }
            }
        }

        drawMainBorder();

        NRFSerial.println("RADIOS");
        vTaskDelay(50 / portTICK_PERIOD_MS);

        while (true) {

            if ((CHECK_NRF_UART(mode)) || (CHECK_NRF_BOTH(mode))) {
                if (OnX == 0) {
                    NRFSerial.println("RADIOS");
                    vTaskDelay(50 / portTICK_PERIOD_MS);
                }

                if (NRFSerial.available()) {
                    String incomingNRFs = NRFSerial.readStringUntil('\n');
                    incomingNRFs.trim();
                    if (incomingNRFs.length() == 1 && isDigit(incomingNRFs.charAt(0))) {
                        OnX = 1;
                        NRFOnline = (incomingNRFs.toInt());
                        if (CHECK_NRF_BOTH(mode)) { NRFOnline = (incomingNRFs.toInt()) + 1; }
                        redraw = true;
                    }
                }
            }

            // The list this tick runs on. Enchanted swaps its own whole-band BLE
            // maps in, so the improvement stays inside that type.
            NrfJamMode view = modes[modeIndex];
            if (view.bleKind == 1) {
                view.channels = enchBleChannels;
                view.count = sizeof(enchBleChannels) / sizeof(enchBleChannels[0]);
            } else if (view.bleKind == 2) {
                view.channels = enchAdvChannels;
                view.count = sizeof(enchAdvChannels) / sizeof(enchAdvChannels[0]);
            }

            // --- keys -------------------------------------------------------
            bool navNext = check(NextPress);
            bool navPrev = !navNext && check(PrevPress);
            if (navNext || navPrev) {
                // Scrolling is a pause-and-choose, never a live retarget: the
                // carrier goes off first, so no row passed over radiates.
                if (!paused) {
                    paused = true;
                    jamCarrierOff();
                    if (bruceConfig.usbDebug) {
                        Serial.printf("[nrfjam] pause tx=%d\n", jamCarrierUp ? 1 : 0);
                    }
                }
                modeIndex += navNext ? 1 : -1;
                if (modeIndex >= modeCount) modeIndex = 0;
                if (modeIndex < 0) modeIndex = modeCount - 1;
                jamLastTarget = modeIndex;
                hopIndex = 0;
                need_reshuffle = true;
                enchRotate = 0;
                parkedCh = 0;
                redraw = true;
                continue;
            }

            if (check(SelPress)) {
                if (!paused) {
                    paused = true;
                    jamCarrierOff();
                    if (bruceConfig.usbDebug) {
                        Serial.printf("[nrfjam] pause tx=%d\n", jamCarrierUp ? 1 : 0);
                    }
                } else {
                    // A short press starts; a held press cycles the jam type.
                    // The board re-asserts SelPress while the button is down,
                    // so a second assertion inside the hold window is the hold.
                    bool hold = false;
                    unsigned long heldAt = millis();
                    while (millis() - heldAt < SEL_HOLD_MS) {
                        if (SelPress) {
                            hold = true;
                            break;
                        }
                        delay(10);
                    }
                    if (hold) {
                        // Drain the repeats so the release is not read as a
                        // second click. Wait for 300 ms with no assertion
                        // instead of only for a false flag: the repeats arrive
                        // every ~200 ms and a gap between two of them would
                        // otherwise end this loop while the button is still
                        // down, and the next repeat would toggle the jammer.
                        unsigned long lastRepeat = millis();
                        while (millis() - lastRepeat < 300) {
                            if (SelPress) {
                                SelPress = false;
                                lastRepeat = millis();
                            }
                            delay(10);
                        }
                        jamType = (uint8_t)((jamType + 1) % 3);
                        jamLastType = jamType;
                        hopIndex = 0;
                        need_reshuffle = true;
                        enchRotate = 0;
                        parkedCh = 0;
                        if (bruceConfig.usbDebug) {
                            Serial.printf(
                                "[nrfjam] type=%s paused tx=%d\n", typeNames[jamType], jamCarrierUp ? 1 : 0
                            );
                        }
                    } else {
                        paused = false;
                        need_restart = true;
                    }
                }
                redraw = true;
            }

            if (check(EscPress)) break;

            // --- engine -----------------------------------------------------
            if (!paused) {
                if (need_restart) {
                    // One place that puts the radio into a known state: carrier
                    // off, per-type state cleared, carrier back up on the new
                    // list's first channel.
                    jamCarrierOff();
                    enchRotate = 0;
                    hopIndex = 0;
                    need_reshuffle = true;
                    parkedCh = view.count ? view.channels[0] : 0;
                    if (view.count) jamCarrierOn(parkedCh);
                    if (bruceConfig.usbDebug) {
                        Serial.printf(
                            "[nrfjam] start mode=%s type=%s list=%u ch=%u tx=%d\n",
                            view.name,
                            typeNames[jamType],
                            (unsigned)view.count,
                            (unsigned)parkedCh,
                            jamCarrierUp ? 1 : 0
                        );
                    }
                    need_restart = false;
                    redraw = true;
                }

                if (jamType == 2) {
                    // Enchanted: a locked carrier on every channel of the list,
                    // in order, with no listening and no gap. Transmitting
                    // starts in the restart block above, so the first tick
                    // already radiates.
                    if (view.count) {
                        uint8_t ch = view.channels[enchRotate % view.count];
                        enchRotate++;
                        NRFradio.setChannel(ch);
                        parkedCh = ch;
                        delayMicroseconds(ENCH_DWELL_US);
                    }

                    if (targetY >= 0 && (millis() - lastTargetDraw) >= 250) {
                        String t = "TGT    : " + enchTargetLine(parkedCh, view.count);
                        tft.fillRect(0, targetY, tftWidth, tft.fontHeight(FP) + 2, bruceConfig.bgColor);
                        tft.setTextColor(bruceConfig.priColor, bruceConfig.bgColor);
                        tft.setTextSize(FP);
                        tft.setCursor(BORDER_PAD_X, targetY);
                        tft.print(t);
                        lastTargetDraw = millis();
                    }
                } else {
                    hopIndex++;
                    if (hopIndex >= (int)view.count) {
                        hopIndex = 0;
                        need_reshuffle = true;
                    }
                    uint8_t ch_idx;
                    if (jamType == 1) {
                        if (need_reshuffle) {
                            for (size_t i = 0; i < view.count; i++) shuffled_idx[i] = i;
                            shuffleChannels(shuffled_idx, view.count);
                            need_reshuffle = false;
                        }
                        ch_idx = shuffled_idx[hopIndex];
                    } else {
                        ch_idx = hopIndex;
                    }
                    if (CHECK_NRF_SPI(mode) && view.count) {
                        parkedCh = view.channels[ch_idx];
                        NRFradio.setChannel(parkedCh);
                    }
                }
            } else {
                // Belt and braces: a paused screen never leaves the carrier up.
                jamCarrierOff();
            }

            // --- screen -----------------------------------------------------
            if (redraw) {
                drawMainBorderWithTitle("NRF JAMMER", false);
                printSubtitle("NRF function Jammer");
                padprintln("STATUS : " + String(NRFOnline) + " ACTIVE");
                padprintln("STATE  : " + String(paused ? "PAUSED" : "RUNNING"));
                String _modeName = String(modes[modeIndex].name);
                _modeName.trim();
                padprintln("MODE   : " + _modeName);
                padprintln("TYPE   : " + String(typeNames[jamType]));
                // Remember the y of the target line so Enchanted can refresh it
                // in place (one line per second, not a full-page redraw).
                targetY = tft.getCursorY();
                tft.fillRect(0, targetY, tftWidth, tft.fontHeight(FP) + 2, bruceConfig.bgColor);
                padprintln(
                    "TGT    : " +
                    (paused ? String("-") : (jamType == 2 ? enchTargetLine(parkedCh, view.count) : String("sweep")))
                );
                padprintln("");
                padprintln(paused ? "> Start/Pause: Sel" : "> Pause: Sel");
                padprintln("> Switch Mode: Next/Prev");
                padprintln("> Type: hold Sel");
                padprintln("> Exit: Esc");

                tft.drawRoundRect(5, 5, tftWidth - 10, tftHeight - 10, 5, bruceConfig.priColor);
                if ((CHECK_NRF_UART(mode)) || (CHECK_NRF_BOTH(mode))) {
                    String Mode = modes[modeIndex].name;
                    Mode.replace(" ", "");
                    NRFSerial.println(Mode);
                }
                redraw = false;
                lastTargetDraw = millis();
            }
        }

        jamCarrierOff();
        if (bruceConfig.usbDebug) {
            Serial.printf("[nrfjam] stop tx=%d\n", jamCarrierUp ? 1 : 0);
        }
        if ((CHECK_NRF_UART(mode)) || (CHECK_NRF_BOTH(mode))) { NRFSerial.println("OFF"); }
        jamMode = NRF_MODE_DISABLED;

    } else {
        displayError("NRF24 not found", true);
    }
}
