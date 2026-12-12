#include "core/bus_HAL.h"
#include "core/powerSave.h"
#include <bq27220.h>
#include <globals.h>
#include <interface.h>

// Rotary encoder
#include <rotary_decoder.h>
extern RotaryDecoder *encoder;
RotaryDecoder *encoder = nullptr;
void pollEncoder(void) { encoder->poll(); }

// Battery libs
#if defined(T_EMBED_1101)
// Power handler for battery detection
#include <Wire.h>
// Charger chip
#define XPOWERS_CHIP_BQ25896
#include <XPowersLib.h>
#include <esp32-hal-dac.h>
XPowersPPM PPM;
#elif defined(T_EMBED)

#endif

#ifdef USE_BQ27220_VIA_I2C
#define BATTERY_DESIGN_CAPACITY 1300
#include <bq27220.h>
BQ27220 bq;
#endif

// True once the BQ25896 charger answered on I2C in _setup_gpio(). The charge
// limit and its readback refuse to touch the bus when this is false (a board
// variant without the chip, or an I2C failure at boot).
#ifdef T_EMBED_1101
static bool chargerReady = false;
#endif

#include "core/i2c_finder.h"
#include "modules/rf/rf_utils.h"
#include <Adafruit_PN532.h>

/***************************************************************************************
** Function name: _setup_gpio()
** Description:   initial setup for the device
***************************************************************************************/
void _setup_gpio() {
    pinMode(PIN_POWER_ON, OUTPUT);
    digitalWrite(PIN_POWER_ON, HIGH);
    pinMode(SEL_BTN, INPUT);
#ifdef T_EMBED_1101
    // T-Embed CC1101 has a antenna circuit optimized to each frequency band, controlled by SW0 and SW1
    // Set antenna frequency settings
    pinMode(CC1101_SW1_PIN, OUTPUT);
    pinMode(CC1101_SW0_PIN, OUTPUT);

    // Chip Select CC1101, SD and TFT to HIGH State to fix SD initialization
    pinMode(CC1101_SS_PIN, OUTPUT);
    digitalWrite(CC1101_SS_PIN, HIGH);
    pinMode(TFT_CS, OUTPUT);
    digitalWrite(TFT_CS, HIGH);
    pinMode(SDCARD_CS, OUTPUT);
    digitalWrite(SDCARD_CS, HIGH);
    pinMode(NRF24_SS_PIN, OUTPUT); // NRF24 on Plus
    digitalWrite(NRF24_SS_PIN, HIGH);

    pinMode(NRF24_CE_PIN, OUTPUT); // put nRF24 in standby
    digitalWrite(NRF24_CE_PIN, LOW);

    // Power chip pin
    pinMode(PIN_POWER_ON, OUTPUT);
    digitalWrite(PIN_POWER_ON, HIGH); // Power on CC1101 and LED
    bool pmu_ret = false;
    setSysI2CBus(&Wire); // PPM/bq27220 live on the default Wire object (GROVE == sys_i2c on this variant)
    Wire.begin(SYS_I2C_SDA, SYS_I2C_SCL);
    pmu_ret = PPM.init(Wire, SYS_I2C_SDA, SYS_I2C_SCL, BQ25896_SLAVE_ADDRESS);
    chargerReady = pmu_ret;
    if (pmu_ret) {
        // https://github.com/Xinyuan-LilyGO/T-Embed-CC1101/blob/3e6df69af51befdbd5c96761aca28b9a784413eb/examples/factory_test/factory_test.ino#L399-L425

        PPM.resetDefault();
        // resetDefault() is a REG_RST write (REG14 bit7): every register goes back
        // to its datasheet default, INCLUDING the I2C watchdog, which initImpl()
        // had disabled just before this. An armed watchdog reloads those defaults
        // within 40 s unless it is fed, and that is what silently undid the charge
        // limit (measured on the board: REG06 read 4032 mV right after applying
        // 80%, and 4208 mV - the default - 75 s later). Disable it again after the
        // reset, before the charge target is written.
        PPM.disableWatchdog();
        PPM.setChargeTargetVoltage(4208);
        PPM.enableMeasure(PowersBQ25896::CONTINUOUS);
    }
    if (bq.getDesignCap() != BATTERY_DESIGN_CAPACITY) { bq.setDesignCap(BATTERY_DESIGN_CAPACITY); }
    // Start with default IR, RF and RFID Configs, replace old
    bruceConfigPins.rfModule = CC1101_SPI_MODULE;
    bruceConfigPins.rfidModule = PN532_I2C_MODULE;
    bruceConfigPins.irRx = 1;
    bruceConfigPins.irTx = 2;
#else
    Wire.begin(SYS_I2C_SDA, SYS_I2C_SCL);
    Wire.beginTransmission(0x40);
    if (Wire.endTransmission() == 0) {
        Serial.println("ES7210 Online, No CC1101 version");
        Wire.end();
    } else {
        Serial.println("Probably CC1101 exists");
        bruceConfigPins.CC1101_bus.cs = GPIO_NUM_17;
        bruceConfigPins.CC1101_bus.io0 = GPIO_NUM_18;
        bruceConfigPins.rfModule = CC1101_SPI_MODULE;

        //* If it does not exist, then the CC1101 shield may exist, so there is no need for Wire to exist.
        Wire.endTransmission();
        Wire.end();
    }
    bruceConfigPins.rfidModule = PN532_SPI_MODULE;

#endif

#ifdef T_EMBED_1101
    pinMode(BK_BTN, INPUT);
#endif
    pinMode(ENCODER_KEY, INPUT);
    pinMode(ENCODER_INA, INPUT_PULLUP);
    pinMode(ENCODER_INB, INPUT_PULLUP);
    encoder = new RotaryDecoder();
    encoder->begin(ENCODER_INA, ENCODER_INB, 2);
}

/***************************************************************************************
** Function name: getBattery()
** Description:   Delivers the battery value from 1-100
***************************************************************************************/
#if defined(USE_BQ27220_VIA_I2C)
int getBattery() {
    int percent = 0;
    percent = bq.getChargePcnt();
    return (percent < 0) ? 1 : (percent >= 100) ? 100 : percent;
}
#endif
/*********************************************************************
**  Function: setBrightness
**  set brightness value
**********************************************************************/
void _setBrightness(uint8_t brightval) {
    if (brightval == 0) {
        analogWrite(TFT_BL, brightval);
    } else if (brightval > 99) {
        analogWrite(TFT_BL, 254);
    } else {
        int bl = MINBRIGHT + round(((255 - MINBRIGHT) * brightval / 100));
        analogWrite(TFT_BL, bl);
    }
}

/*********************************************************************
** Function: InputHandler
** Handles the variables PrevPress, NextPress, SelPress, AnyKeyPress and EscPress
**********************************************************************/
void InputHandler(void) {
    static unsigned long tm = millis();  // debounce for buttons
    static unsigned long tm2 = millis(); // delay between Select and encoder (avoid missclick)
    static int lastPos = 0;
    bool sel = !BTN_ACT;
    bool esc = !BTN_ACT;

    // One detent -> exactly one entry in RotaryNetSteps, published at once.
    //
    // This used to keep a second, slowly drained counter (posDifference: one
    // step per 10 ms pass, silently dropped after 30 ms of quiet) beside the
    // queue. Two counters meant two consumers could apply the same detent: the
    // menu drained the whole queue, then the flags still queued by this loop
    // moved a few more rows, and how many depended on the 10 ms cadence - the
    // "turn once, move twice / move backwards" misinput. There is one counter
    // now (RotaryNetSteps); globals.h check() takes a step out of it, and a
    // flag with nothing pending no longer reports a press. Same idea as the
    // Flipper/Momentum input service: one event per detent, consumed once.
    int newPos = encoder->getPosition();
    int delta = newPos - lastPos;
    if (delta != 0) {
        rotaryAddSteps(delta);
        if (delta > 0) PrevPress = true;
        else NextPress = true;
        lastPos = newPos;
        tm2 = millis(); // a turn must not be read as a SEL click
#ifdef HAS_ENCODER_LED
        EncoderLedChange = (delta > 0) ? -1 : 1;
#endif
    }

    if (millis() - tm > 200 || LongPress) {
        sel = digitalRead(SEL_BTN);
#ifdef T_EMBED_1101
        esc = digitalRead(BK_BTN);
#endif
    }
    if (delta != 0 || sel == BTN_ACT || esc == BTN_ACT) {
        if (!wakeUpScreen()) AnyKeyPress = true;
        else return;
    }

    if (sel == BTN_ACT && millis() - tm2 > 200) {
        SelPress = true;
        tm = millis();
    }
    if (esc == BTN_ACT) {
        AnyKeyPress = true;
        EscPress = true;
        // Serial.println("EscPressed");
        tm = millis();
    }
}

void powerDownNFC() {
    Adafruit_PN532 nfc = Adafruit_PN532(17, 45);
    bool i2c_check = check_i2c_address(PN532_I2C_ADDRESS);
    nfc.setInterface(SYS_I2C_SDA, SYS_I2C_SCL);
    nfc.begin();
    uint32_t versiondata = nfc.getFirmwareVersion();
    if (i2c_check || versiondata) {
        nfc.powerDown();
    } else {
        Serial.println("Can't powerDown PN532");
    }
}

void powerDownCC1101() {
    if (!initRfModule("rx", bruceConfigPins.rfFreq)) { Serial.println("Can't init CC1101"); }

    ELECHOUSE_cc1101.goSleep();
}

/*********************************************************************
** Function name: powerOff
** Description:   The one power-off: the Config > Power & Battery row,
**                the `poweroff` console verb and the BACK hold all end
**                up here.
**
** Two measured facts decide its shape:
**  * The power button on the back of this board is the charger's QON
**    input, not an ESP32 pin. The only state it can bring the board
**    back from is the BQ25896's ship mode (BATFET_DIS), and the chip
**    needs that input held for tSHIPMODE, about one second.
**  * Ship mode cannot cut SYS while VBUS is present, but BATFET_DIS
**    still latches - and QON does nothing while VBUS is in. Entering
**    ship mode on USB and then deep-sleeping (which is what this used
**    to do) left a board that looked dead and that no button on it
**    could wake: even with the rail cut refused, the ESP goes to deep
**    sleep, its USB device disappears, and the power button is wired to
**    the charger, not to a pin the sleeping chip listens to.
** So a power-off while USB is attached is refused with the reason on
** screen, and on battery the board cuts the rail and stays in ship mode
** until the power button is held (or USB is plugged in). The deep sleep
** below only runs if the charger refused the write.
**********************************************************************/
void powerOff() {
#ifdef T_EMBED_1101
    if (chargerReady && PPM.isVbusIn()) {
        Serial.println("[PWR] power off refused: VBUS present, unplug USB to power off");
        displayWarning("Unplug USB to power off", true);
        return;
    }
#endif

    powerDownNFC();
    powerDownCC1101();

#ifdef T_EMBED_1101
    Serial.println("[PWR] power off: ship mode, hold the power button (or plug USB) to start");
    if (chargerReady) PPM.shutdown();
    const int wakePin = BK_BTN;
#else
    const int wakePin = DEEPSLEEP_WAKEUP_PIN;
#endif

    tft.sleep(true);
    delay(300);
    digitalWrite(PIN_POWER_ON, LOW);

    // Fallback, and the whole story on USB: a deep sleep the key wakes. Wait
    // for the finger to come off first, or the wake happens instantly. Bounded
    // (3 s) so a pin that reads low cannot hang the shutdown.
    for (int i = 0; i < 300 && digitalRead(wakePin) == LOW; i++) delay(10);
    esp_sleep_enable_ext0_wakeup((gpio_num_t)wakePin, LOW);
    esp_deep_sleep_start();
}

/*********************************************************************
** Function: checkReboot
** location: mykeyboard.cpp
** Btn logic to restart the device (ESP.restart) or deep sleep
**********************************************************************/
void checkReboot() {
#ifdef T_EMBED_1101
    // Early exit if button not pressed
    if (digitalRead(BK_BTN) != BTN_ACT) return;

    // Constants for better readability
    const int SLEEP_TIMEOUT = 3;
    const int RESTART_TIMEOUT = 5;
    const int DISPLAY_DELAY = 500;
    const char *SLEEP_TEXT = "DEEP SLEEP IN 3/3";
    const char *RESTART_TEXT = "RESTART IN 5/5";
    // Config > Power Menu > Back Hold Act picks what this countdown does:
    // 0 = the stock deep sleep, 1 = cut the rail through the charger chip.
    const bool powerOffHold = (bruceConfig.backHoldAction == 1);

    // Calculate banner dimensions once
    const int maxTextWidth = tft.textWidth(SLEEP_TEXT, 1);
    const int bannerX = tftWidth / 2 - maxTextWidth / 2 - 5;
    const int bannerY = 12;
    const int bannerWidth = maxTextWidth + 10;
    const int bannerHeight = tft.fontHeight(1);

    // Helper function to clear banner area
    auto clearBanner = [&]() { tft.fillRect(bannerX, 7, bannerWidth, 18, bruceConfig.bgColor); };

    // Helper function to clear text line only
    auto clearTextLine = [&]() {
        tft.fillRect(bannerX, bannerY, bannerWidth, bannerHeight, bruceConfig.bgColor);
    };

    uint32_t time_count = millis();
    bool isRestartMode = false;
    bool previousMode = false;
    int countDown = 0;
    bool bannerInitialized = false;

    while (digitalRead(BK_BTN) == BTN_ACT) {
        // Check if SEL_BTN is pressed for restart mode
        isRestartMode = (digitalRead(SEL_BTN) == BTN_ACT);

        // Handle mode change: reset timer and clear display
        if (isRestartMode != previousMode && bannerInitialized) {
            clearBanner();
            time_count = millis();
            countDown = 0;
            bannerInitialized = false;
            previousMode = isRestartMode;
            delay(50);
            continue;
        }

        previousMode = isRestartMode;

        // Only show countdown after initial delay
        if (millis() - time_count <= DISPLAY_DELAY) {
            delay(10);
            continue;
        }

        // Initialize banner on first display
        if (!bannerInitialized) {
            clearBanner();
            bannerInitialized = true;
        }

        // Calculate current countdown value
        int newCountDown = (millis() - time_count - DISPLAY_DELAY) / 1000 + 1;

        // Only update display if countdown changed OR mode just initialized
        if (newCountDown != countDown || !bannerInitialized) {
            countDown = newCountDown;

            // Initialize banner on first display
            if (!bannerInitialized) {
                clearBanner();
                bannerInitialized = true;
            }

            tft.setTextSize(1);

            if (isRestartMode) {
                // RESTART MODE: 5 seconds
                if (countDown >= RESTART_TIMEOUT + 1) {
                    // Execute restart
                    tft.fillScreen(bruceConfig.bgColor);
                    tft.setTextColor(bruceConfig.secColor, bruceConfig.bgColor);
                    tft.drawCentreString("RESTARTING...", tftWidth / 2, tftHeight / 2, 2);
                    delay(1000);
                    ESP.restart();
                }

                // Display countdown
                tft.setTextColor(bruceConfig.secColor, bruceConfig.bgColor);
                clearTextLine();
                tft.drawCentreString(
                    "RESTART IN " + String(countDown) + "/" + String(RESTART_TIMEOUT),
                    tftWidth / 2,
                    bannerY,
                    1
                );

            } else {
                // HOLD MODE: the stock deep sleep, or a power off when the user
                // picked it in Config > Power Menu > Back Hold Act.
                if (countDown >= SLEEP_TIMEOUT + 1) {
                    tft.fillScreen(bruceConfig.bgColor);
                    if (powerOffHold) {
                        tft.setTextColor(bruceConfig.secColor, bruceConfig.bgColor);
                        tft.drawCentreString("POWERING OFF...", tftWidth / 2, tftHeight / 2, 2);
                    }
                    if (powerOffHold) {
                        // One power-off, shared with the Config row and the
                        // console verb. It returns only when it refused (USB
                        // attached); nothing below may sleep then, or the
                        // warning would be swallowed by the state it warns
                        // about.
                        powerOff();
                        drawStatusBar();
                        return;
                    }
                    while (digitalRead(BK_BTN) == BTN_ACT);
                    delay(200);
                    powerDownNFC();
                    powerDownCC1101();
                    tft.sleep(true);
                    delay(1000); // Delay for debouncing;)
                    digitalWrite(PIN_POWER_ON, LOW);
                    esp_sleep_enable_ext0_wakeup(GPIO_NUM_6, LOW);
                    esp_deep_sleep_start();
                }

                // Display countdown
                tft.setTextColor(bruceConfig.priColor, bruceConfig.bgColor);
                clearTextLine();
                tft.drawCentreString(
                    String(powerOffHold ? "POWER OFF IN " : "DEEP SLEEP IN ") + String(countDown) + "/" +
                        String(SLEEP_TIMEOUT),
                    tftWidth / 2,
                    bannerY,
                    1
                );
            }
        }

        delay(10);
    }

    // Clear banner after button release
    delay(30);
    if (millis() - time_count > DISPLAY_DELAY) {
        clearBanner();
        drawStatusBar();
    }
#endif
}

/***************************************************************************************
** Function name: isCharging()
** Description:   Determines if the device is charging
***************************************************************************************/
#ifdef USE_BQ27220_VIA_I2C
bool isCharging() {
    return bq.getIsCharging(); // Return the charging status from BQ27220
}
#else
bool isCharging() { return false; }
#endif

/***************************************************************************************
** Function name: setChargeLimitPercent()
** Description:   Applies a charge limit to the BQ25896. The chip's charge-target
**                voltage steps in 16 mV and its minimum is 3.84 V, so the percent
**                is mapped to a nearest allowed value:
**                  100% -> 4208 mV (the factory target)
**                   90% -> 4128 mV
**                   80% -> 4032 mV
**                   70% -> 3936 mV
**                Returns false when the charger was not initialised, or when the
**                chip refused the write.
***************************************************************************************/
bool setChargeLimitPercent(int percent) {
#ifdef T_EMBED_1101
    if (!chargerReady) return false;
    int mv;
    if (percent >= 100) mv = 4208;
    else if (percent >= 90) mv = 4128;
    else if (percent >= 80) mv = 4032;
    else mv = 3936;
    // The limit only survives while the chip's I2C watchdog is off: an armed
    // watchdog reloads the datasheet defaults (4208 mV) on its own, which is
    // exactly how a limit that read back correctly could still be gone a minute
    // later. Clearing it here means a limit set from Config or the console
    // cannot be undone by a watchdog that something else re-armed.
    if (PPM.isEnableWatchdog()) PPM.disableWatchdog();
    return PPM.setChargeTargetVoltage(mv);
#else
    return false;
#endif
}

/***************************************************************************************
** Function name: getChargeLimitVoltage()
** Description:   Reads the BQ25896's charge-target voltage back off the chip (mV),
**                which is how a host can confirm the limit really landed.
***************************************************************************************/
int getChargeLimitVoltage() {
#ifdef T_EMBED_1101
    return chargerReady ? (int)PPM.getChargeTargetVoltage() : 0;
#else
    return 0;
#endif
}

/***************************************************************************************
** Function name: setChargeEnabled()
** Description:   Turns the BQ25896's charging FET on or off without touching the
**                charge-target voltage. Used by two callers in settings.cpp:
**                  - the charge limit, which stops charging at the limit and
**                    restarts a few percent below it (a target voltage alone
**                    leaves the charger topping off in a loop), and
**                  - Charging Optimization, which pauses charging while the
**                    board is hot.
**                VBUS keeps powering the board while charging is off, so this
**                never forces a run from the battery. Returns false when the
**                charger is absent or refused the write.
***************************************************************************************/
bool setChargeEnabled(bool on) {
#ifdef T_EMBED_1101
    if (!chargerReady) return false;
    // An armed watchdog would reload the defaults - including CHG_CONFIG - on
    // its own, silently undoing this within 40 s.
    if (PPM.isEnableWatchdog()) PPM.disableWatchdog();
    if (on)
        PPM.enableCharge();
    else
        PPM.disableCharge();
    return PPM.isEnableCharge() == on;
#else
    (void)on;
    return false;
#endif
}

/// Readback of CHG_CONFIG. The charge-limit cutoff uses this to prove that the
/// pause really landed on the chip instead of trusting its own flag.
bool isChargeEnabled() {
#ifdef T_EMBED_1101
    return chargerReady ? PPM.isEnableCharge() : false;
#else
    return false;
#endif
}

/// The charger chip's own charge status (not the gauge's). `battery` prints it
/// next to the gauge value so a stale gauge reading cannot look like a failure.
bool chargerIsCharging() {
#ifdef T_EMBED_1101
    return chargerReady ? PPM.isCharging() : false;
#else
    return false;
#endif
}

bool chargerVbusPresent() {
#ifdef T_EMBED_1101
    return chargerReady ? PPM.isVbusIn() : false;
#else
    return false;
#endif
}
