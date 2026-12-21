#include "core/dev/iram_patch.h"
#include "rf_utils.h"
#include "core/bus_HAL.h"
#include "core/dev/tunables.h" // rf.spi_hold_us
#include "protocols/rf_config.h" // RF_DBG
#include "core/sd_functions.h"
#include "core/settings.h"
#include <globals.h>
#include <freertos/semphr.h>

// CRC-64-ECMA constants
const uint64_t CRC64_ECMA_POLY = 0x42F0E1EBA9EA3693; // Polynomial for CRC-64-ECMA
const uint64_t CRC64_ECMA_INIT = 0xFFFFFFFFFFFFFFFF; // Initial value

const int range_limits[4][2] = {
    {0,  23}, // 300-348 MHz
    {24, 47}, // 387-464 MHz
    {48, 56}, // 779-928 MHz
    {0,  56}  // All ranges
};
const char *subghz_frequency_ranges[] = {"300-348 MHz", "387-464 MHz", "779-928 MHz", "All ranges"};

String rf_subghz_header(float frequencyMHz) {
    return "Filetype: Bruce SubGhz File\nVersion 1\n" + String("Frequency: ") +
           String(int(frequencyMHz * 1000000)) + "\n";
}
const float subghz_frequency_list[] = {
    /* 300 - 348 MHz Frequency Range */
    300.000f,
    302.757f,
    303.875f,
    303.900f,
    304.250f,
    307.000f,
    307.500f,
    307.800f,
    309.000f,
    310.000f,
    312.000f,
    312.100f,
    312.200f,
    313.000f,
    313.850f,
    314.000f,
    314.350f,
    314.980f,
    315.000f,
    318.000f,
    330.000f,
    345.000f,
    348.000f,
    350.000f,

    /* 387 - 464 MHz Frequency Range */
    387.000f,
    390.000f,
    418.000f,
    430.000f,
    430.500f,
    431.000f,
    431.500f,
    433.075f,
    433.220f,
    433.420f,
    433.657f,
    433.889f,
    433.920f,
    434.075f,
    434.177f,
    434.190f,
    434.390f,
    434.420f,
    434.620f,
    434.775f,
    438.900f,
    440.175f,
    464.000f,
    467.750f,

    /* 779 - 928 MHz Frequency Range */
    779.000f,
    868.350f,
    868.400f,
    868.800f,
    868.950f,
    906.400f,
    915.000f,
    925.000f,
    928.000f
};

uint8_t
cc1101InterpolateFsctrl0(float frequency, float minFreq, float maxFreq, uint8_t minValue, uint8_t maxValue) {
    if (frequency <= minFreq) return minValue;
    if (frequency >= maxFreq) return maxValue;

    const float ratio = (frequency - minFreq) / (maxFreq - minFreq);
    return uint8_t(minValue + (ratio * float(maxValue - minValue)) + 0.5f);
}

void cc1101WaitForIdle() {
    const uint32_t start = millis();
    while ((ELECHOUSE_cc1101.SpiReadStatus(CC1101_MARCSTATE) & 0x1F) != 0x01) {
        if (millis() - start > 20) break;
        delay(1);
    }
}

// ---------------------------------------------------------------------------
// CC1101 state hygiene. The CC1101 obeys a strobe only while it is IDLE, and
// MARCSTATE reports where the synthesizer actually is (0x01 IDLE, 0x08
// STARTCAL, 0x0D RX, 0x11 TX).
//
// Measured on this board (row 343): after a precise-calibration retune the chip
// sat in STARTCAL (0x08) forever, so the `SRX` that followed was ignored - the
// radio never received, RSSI read -138 (an invalid value), CS never asserted
// and GDO0 stayed flat. Every capture path (Record, Scan/copy, wardriver,
// `subghz rx`) therefore heard nothing while the Frequency Analyzer still moved,
// because that page only reads RSSI. A manual SIDLE + SRX reached RX
// (MARCSTATE 0x0D, RSSI -96) immediately, which is the proof.
//
// All callers below already hold rf_spi_lock(), so these helpers do not lock.
// ---------------------------------------------------------------------------
static uint8_t cc1101Marc() { return ELECHOUSE_cc1101.SpiReadStatus(CC1101_MARCSTATE) & 0x1F; }

static bool cc1101WaitMarc(uint8_t want, int ms) {
    const uint32_t start = millis();
    while (millis() - start < (uint32_t)ms) {
        if (cc1101Marc() == want) return true;
        delay(1);
    }
    return false;
}

// True when the chip reached `want`. Otherwise the calibration overrides are
// undone (the datasheet/SmartRF values every other CC1101 driver uses) and the
// chip is left IDLE, so the caller can strobe again and keep the driver's own
// trxstate in sync.
static bool cc1101RecoverIfStuck(uint8_t want, int ms) {
    if (cc1101WaitMarc(want, ms)) return true;
    ELECHOUSE_cc1101.SpiWriteReg(CC1101_FSCTRL0, 0x00);
    ELECHOUSE_cc1101.SpiWriteReg(CC1101_TEST0, 0x0B); // VCO HIGH
    ELECHOUSE_cc1101.SpiStrobe(CC1101_SIDLE);
    cc1101WaitMarc(0x01, 20);
    return false;
}

void cc1101ApplyPreciseCalibration(float frequency, bool isTx) {
    uint8_t fsctrl0 = 0x00;
    uint8_t test0 = 0x09;
    bool highVco = true;

    if (frequency >= 280.0f && frequency <= 348.0f) {
        fsctrl0 = cc1101InterpolateFsctrl0(frequency, 280.0f, 348.0f, 24, 28);
        highVco = frequency >= 322.88f;
    } else if (frequency >= 387.0f && frequency <= 464.0f) {
        fsctrl0 = cc1101InterpolateFsctrl0(frequency, 387.0f, 464.0f, 31, 38);
        highVco = frequency >= 430.50f;
    } else if (frequency >= 779.0f && frequency <= 899.99f) {
        fsctrl0 = cc1101InterpolateFsctrl0(frequency, 779.0f, 899.99f, 65, 76);
        highVco = frequency >= 861.0f;
    } else if (frequency >= 900.0f && frequency <= 928.0f) {
        fsctrl0 = cc1101InterpolateFsctrl0(frequency, 900.0f, 928.0f, 77, 79);
        highVco = true;
    } else {
        return;
    }

    // TEST0.VCO_SEL: 0 = LOW bank, 1 = HIGH bank. This used to be inverted
    // (0x09 on the high branch), and a wrong bank does not merely detune the
    // receiver: the calibration never completes, MARCSTATE stays at STARTCAL
    // and every later strobe is ignored (see cc1101RecoverIfStuck above).
    // 0x0B is the value Flipper's Ook270/Ook650 async presets use for
    // 387-464 MHz and the value this board was measured to calibrate with at
    // 433.92 MHz; 315 MHz takes the LOW bank.
    test0 = highVco ? 0x0B : 0x09;

    ELECHOUSE_cc1101.SpiWriteReg(CC1101_FSCTRL0, fsctrl0);
    ELECHOUSE_cc1101.SpiWriteReg(CC1101_TEST0, test0);
    if (isTx) {
        ELECHOUSE_cc1101.SpiWriteReg(CC1101_FREND0, 0x11);
        ELECHOUSE_cc1101.setPA(12);
    } else {
        ELECHOUSE_cc1101.SpiWriteReg(CC1101_FREND1, 0xB6);
    }
    ELECHOUSE_cc1101.SpiStrobe(CC1101_SCAL);
    if (!cc1101WaitMarc(0x01, 20)) {
        // Never leave the radio calibrating: try the other VCO bank, then the
        // plain datasheet values. Whichever one lands keeps the radio usable, so
        // a wrong guess costs a retry instead of a deaf receiver.
        ELECHOUSE_cc1101.SpiWriteReg(CC1101_TEST0, highVco ? 0x09 : 0x0B);
        ELECHOUSE_cc1101.SpiStrobe(CC1101_SIDLE);
        ELECHOUSE_cc1101.SpiStrobe(CC1101_SCAL);
        if (!cc1101WaitMarc(0x01, 20)) {
            ELECHOUSE_cc1101.SpiWriteReg(CC1101_FSCTRL0, 0x00);
            ELECHOUSE_cc1101.SpiWriteReg(CC1101_TEST0, 0x0B);
            ELECHOUSE_cc1101.SpiStrobe(CC1101_SIDLE);
            ELECHOUSE_cc1101.SpiStrobe(CC1101_SCAL);
            cc1101WaitMarc(0x01, 20);
        }
    }

    if (highVco) {
        const uint8_t fscal2 = ELECHOUSE_cc1101.SpiReadReg(CC1101_FSCAL2);
        if (fscal2 < 0x20) {
            ELECHOUSE_cc1101.SpiWriteReg(CC1101_FSCAL2, fscal2 + 0x20);
            ELECHOUSE_cc1101.SpiStrobe(CC1101_SCAL);
            cc1101WaitForIdle();
        }
    }
}

void cc1101ApplyFixedFreqOokPreset(bool isTx) {
    ELECHOUSE_cc1101.SpiWriteReg(CC1101_FSCTRL1, 0x06);
    ELECHOUSE_cc1101.SpiWriteReg(CC1101_MDMCFG0, 0x00);
    ELECHOUSE_cc1101.SpiWriteReg(CC1101_MDMCFG1, 0x00);
    ELECHOUSE_cc1101.SpiWriteReg(CC1101_MDMCFG2, 0x30);
    ELECHOUSE_cc1101.SpiWriteReg(CC1101_MDMCFG3, 0x32);
    ELECHOUSE_cc1101.SpiWriteReg(CC1101_MDMCFG4, 0x67);
    ELECHOUSE_cc1101.SpiWriteReg(CC1101_MCSM0, 0x18);
    ELECHOUSE_cc1101.SpiWriteReg(CC1101_FOCCFG, 0x18);
    ELECHOUSE_cc1101.SpiWriteReg(CC1101_FREND0, 0x11);
    if (isTx) {
        ELECHOUSE_cc1101.SpiWriteReg(CC1101_FIFOTHR, 0x47);
        ELECHOUSE_cc1101.setPA(12);
    } else {
        ELECHOUSE_cc1101.SpiWriteReg(CC1101_FIFOTHR, 0x07);
        ELECHOUSE_cc1101.SpiWriteReg(CC1101_AGCCTRL0, 0x40);
        ELECHOUSE_cc1101.SpiWriteReg(CC1101_AGCCTRL1, 0x01);
        ELECHOUSE_cc1101.SpiWriteReg(CC1101_AGCCTRL2, 0xC7);
        ELECHOUSE_cc1101.SpiWriteReg(CC1101_FREND1, 0xB6);
    }
}

// Circular buffer (FIFO eviction) of the last RF signals sent/scanned, capped at
// RECENT_RFCODES_MAX so it survives navigating back to the Main menu (unlike the
// previous refcounted alloc-on-enter/free-on-exit scheme). An empty std::vector
// costs only the container header, so this stays cheap when RF is unused.
// TODO: save/load in EEPROM.
static constexpr size_t RECENT_RFCODES_MAX = 15;
std::vector<RfCodes> recent_rfcodes;

bool rmtInstalled = true;
volatile int rfRxSessions = 0;

bool rfRadioReceiving() { return rfRxSessions > 0; }

static bool cc1101_spi_ready = false;
static uint8_t cc1101_mode_hint = 0;

// See rf_spi_lock() in rf_utils.h for why this exists. The recursive mutex makes
// nested locks free; the depth counter means only the outermost pair takes (and
// releases) the display's SPI transaction, so a render task can never be inside
// a draw while another task is talking to the CC1101.
static StaticSemaphore_t rf_spi_buf;
static SemaphoreHandle_t rf_spi_mutex = xSemaphoreCreateRecursiveMutexStatic(&rf_spi_buf);
static int rf_spi_depth = 0;

void rf_spi_lock() {
    // Static storage: the mutex exists before any task runs, so a lock can no
    // longer race its own lazy allocation (two tasks used to be able to create
    // two mutexes, one of which then guarded nothing).
    if (rf_spi_mutex == nullptr) return; // cannot fail with static storage
    xSemaphoreTakeRecursive(rf_spi_mutex, portMAX_DELAY);
    if (rf_spi_depth == 0) {
#ifdef HAS_SCREEN
        // Takes the display's SPI mutex only (no transaction, no CS change), so
        // the render task finishes whatever it is drawing and cannot start a new
        // transaction until rf_spi_unlock(). The CC1101 driver is then free to
        // begin/end its own transactions on the shared instance: no display
        // transaction is open, so `endTransaction()` inside the driver can no
        // longer release a mutex owned by another task.
        // Qualified call: `tft` is a tft_display that inherits TFT_eSPI privately,
        // but the bus lock lives on the TFT_eSPI singleton's shared mutex.
        TFT_eSPI::busLock();
#endif
    }
    rf_spi_depth++;
}

void rf_spi_unlock() {
    if (rf_spi_mutex == nullptr) return;
    if (rf_spi_depth > 0) {
        rf_spi_depth--;
        if (rf_spi_depth == 0) {
#ifdef HAS_SCREEN
            TFT_eSPI::busUnlock();
#endif
        }
    }
    xSemaphoreGiveRecursive(rf_spi_mutex);
}

 // patchable slot rf_get_rssi. The public name is the thunk;
// the body below is what the cell points at until a payload is applied. 12
// bytes of code, noinline so LTO cannot inline the thunk into its callers and
// quietly bypass a patch.
__attribute__((noinline)) int rfGetRssi() {
    return ((int (*)())vndPatchTarget(VND_SLOT_RF_GET_RSSI))();
}

__attribute__((noinline, used)) int rfGetRssi_body() {
    rf_spi_lock();
 // tunable `rf.spi_hold_us`: extra settling time before the burst.
    // Default 0 is exactly the old behaviour; raise it when a marginal wiring
    // shows up as an RSSI that jumps around between reads.
    const int hold = (int)tuneGetByName("rf.spi_hold_us", nullptr);
    if (hold > 0) delayMicroseconds((unsigned)hold);
    int rssi = ELECHOUSE_cc1101.getRssi();
    rf_spi_unlock();
    return rssi;
}

void rfSetRxBW(float bandwidth) {
    rf_spi_lock();
    ELECHOUSE_cc1101.setRxBW(bandwidth);
    rf_spi_unlock();
}

bool RfCodes::keeloq_check_decrypt(uint32_t decrypt) {
    uint16_t end_serial = serial & 0xFF;

    if ((decrypt >> 28 == btn) && (((((uint16_t)(decrypt >> 16)) & 0xFF) == end_serial) ||
                                   ((((uint16_t)(decrypt >> 16)) & 0xFF) == 0))) {
        cnt = decrypt & 0xFFFF;

        return true;
    }

    return false;
}

bool RfCodes::keeloq_check_decrypt_centurion(uint32_t decrypt) {
    if ((decrypt >> 28 == btn) && ((((uint16_t)(decrypt >> 16)) & 0x3FF) == 0x1CE)) {
        cnt = decrypt & 0xFFFF;

        return true;
    }

    return false;
}

void RfCodes::keeloq_step(uint16_t step) {
    cnt += step;

    // Hop framing (per-manufacturer serial masking) lives in protocols/rf_keeloq
    // so it can be unit-tested without the SD keystore (see rf_keeloq_selftest).
    hop = keeloq_build_hop(mf_name, btn, serial, cnt);

    // A null fs is fine: the keystore falls back to the encrypted built-in keys.
    KeeloqKeystore keystore{keeloq_mfcodes_fs()};

    KeeloqKey current_key;

    for (const auto &key : keystore.get_keys()) {
        if (key.mf_name == mf_name) { current_key = key; }
    }

    // Derive the manufacturer key for this learning type and encrypt the hop.
    // `man` comes from `fix` (button|serial) — matching the decode path in
    // keeloq_identify and the reference encoder; deriving it from `hop` (the
    // previous behavior) broke the round-trip because hop carries the counter.
    // Secure/Erreka need a seed; fall back to the serial-derived seed as the
    // reference does when none was captured.
    uint32_t seed_eff = seed ? seed : (fix & 0x0FFFFFFF);
    uint64_t man = keeloq_derive_man(current_key.type, fix, seed_eff, current_key.key);

    encrypted = keeloq_encrypt(hop, man);

    key = reverse_bits(encrypted, 32) << 32 | reverse_bits(fix, 32);
}

// split_string + KeeloqKeystore moved to protocols/rf_keeloq.cpp.

bool initRfModule(String mode, float frequency) {
    // use default frequency if no one is passed
    if (!frequency) frequency = bruceConfigPins.rfFreq;

    if (bruceConfigPins.rfModule == CC1101_SPI_MODULE) { // CC1101 in use
        // Every register write below goes over the shared SPI instance; hold the
        // RF lock for the whole configuration pass so the render task cannot slip
        // a display transaction in between two CC1101 strobes.
        rf_spi_lock();
        SPIClass *ccSpi = acquireSPIBus(
            bruceConfigPins.CC1101_bus.sck, bruceConfigPins.CC1101_bus.miso, bruceConfigPins.CC1101_bus.mosi
        );
        if (ccSpi) {
            ELECHOUSE_cc1101.setBeginEndLogic(false);
            initCC1101once(ccSpi);
        } else {
            // No hardware SPI controller left for these pins (or the display has no SPI bus at
            // all): let the driver manage the default SPI object itself around each transaction.
            ELECHOUSE_cc1101.setBeginEndLogic(true);
            initCC1101once(NULL);
        }
        ELECHOUSE_cc1101.Init();
        if (ELECHOUSE_cc1101.getCC1101()) { // Check the CC1101 Spi connection.
#if RF_DEBUG
            Serial.println("cc1101 Connection OK");
#endif
        } else {
            // Release the RF lock before the (possibly blocking) banner, otherwise the
            // render task stays locked out of SPI and the error screen never draws.
            rf_spi_unlock();
            displayError("CC1101 not found");
            Serial.println("cc1101 Connection Error");
            return false;
        }

        // make sure it is in idle state when changing frequency and other parameters
        // "If any frequency programming register is altered when the frequency synthesizer is running, the
        // synthesizer may give an undesired response. Hence, the frequency programming should only be updated
        // when the radio is in the IDLE state." https://github.com/LSatan/SmartRC-CC1101-Driver-Lib/issues/65
        // ELECHOUSE_cc1101.setSidle();
        // Serial.println("cc1101 setSidle();");

        if (!((frequency >= 280 && frequency <= 350) || (frequency >= 387 && frequency <= 468) ||
              (frequency >= 779 && frequency <= 928))) {
            Serial.println("Invalid Frequency, setting default");
            frequency = 433.92;
            displayWarning("Wrong freq, set to 433.92", true);
        }
        // else
 // rfSetRxBW(812.50); // reset to default
        const bool fixedFreq = bruceConfigPins.rfFxdFreq;
        if (!fixedFreq) {
            rfSetRxBW(256); // generic profile for scan/hopping
            ELECHOUSE_cc1101.setDRate(50);
        }
        ELECHOUSE_cc1101.setClb(1, 24, 28); // Keep upstream 315 MHz FSCTRL0 range
        ELECHOUSE_cc1101.setClb(2, 31, 38); // Keep upstream 433 MHz FSCTRL0 range
        ELECHOUSE_cc1101.setClb(3, 65, 76); // Keep upstream 868 MHz FSCTRL0 range
        ELECHOUSE_cc1101.setClb(4, 77, 79); // Keep upstream 915 MHz FSCTRL0 range
        // set modulation mode. 0 = 2-FSK, 1 = GFSK, 2 = ASK/OOK, 3 = 4-FSK, 4 = MSK.
        ELECHOUSE_cc1101.setModulation(2);
        // Format of RX and TX data.
 // 0 = Normal mode, use FIFOs for RX and TX.
 // 1 = Synchronous serial mode, Data in on GDO0 and data out on either of the GDOx pins.
 // 2 = Random TX mode; sends random data using PN9 generator. Used for test. Works as normal mode,
        // setting 0 (00), in RX.
 //. 3 = Asynchronous serial mode, Data in on GDO0 and data out on either of the GDOx pins.
        ELECHOUSE_cc1101.setPktFormat(3);
        setMHZ(frequency);
        cc1101_mode_hint = 0;
#if RF_DEBUG
        Serial.println("cc1101 setMHZ(frequency);");
#endif
        if (fixedFreq) {
            cc1101_mode_hint = (mode == "tx") ? 1 : ((mode == "rx") ? 2 : 0);
            cc1101ApplyFixedFreqOokPreset(cc1101_mode_hint == 1);
        }

        /* MEMO: cannot change other params after this is executed */
        if (mode == "tx") {
            ioExpander.turnPinOnOff(IO_EXP_CC_RX, LOW);
            ioExpander.turnPinOnOff(IO_EXP_CC_TX, HIGH);
            pinMode(bruceConfigPins.CC1101_bus.io0, OUTPUT);
            ELECHOUSE_cc1101.setPA(12); // set TxPower. The following settings are possible depending
#if RF_DEBUG
            Serial.println("cc1101 setPA();");
#endif
            ELECHOUSE_cc1101.SetTx();
            if (!cc1101RecoverIfStuck(0x11, 30)) {
                ELECHOUSE_cc1101.SetTx();
                if (!cc1101WaitMarc(0x11, 30))
                    Serial.println("[RF] CC1101 refused the TX strobe (marcstate != TX)");
            }
#if RF_DEBUG
            Serial.println("cc1101 SetTx();");
#endif
        } else if (mode == "rx") {
            ioExpander.turnPinOnOff(IO_EXP_CC_RX, HIGH);
            ioExpander.turnPinOnOff(IO_EXP_CC_TX, LOW);
            pinMode(bruceConfigPins.CC1101_bus.io0, INPUT);
            ELECHOUSE_cc1101.SetRx();
            // Same check as in setMHZ(): the RX strobe is only obeyed in IDLE.
            // Without this, a refused strobe left the whole receive side dead
            // while initRfModule() still reported success.
            if (!cc1101RecoverIfStuck(0x0D, 30)) {
                ELECHOUSE_cc1101.SetRx();
                if (!cc1101WaitMarc(0x0D, 30))
                    Serial.println("[RF] CC1101 refused the RX strobe (marcstate != RX)");
            }
#if RF_DEBUG
            Serial.println("cc1101 SetRx();");
#endif
        }
        // else if mode is unspecified wont start TX/RX mode here -> done by the caller
        cc1101_spi_ready = true;
        rf_spi_unlock();
    } else {
        // single-pinned module
        if (abs(frequency - bruceConfigPins.rfFreq) > 1) {
            Serial.print("warn: unsupported frequency, trying anyway...");
            // return false;
        }

        if (mode == "tx") {
            gsetRfTxPin(false);
            if (bruceConfigPins.SDCARD_bus.checkConflict(bruceConfigPins.rfTx)) sdcardSPI.end();
            gpio_reset_pin((gpio_num_t)bruceConfigPins.rfTx);
            pinMode(bruceConfigPins.rfTx, OUTPUT);
            digitalWrite(bruceConfigPins.rfTx, LOW);

        } else if (mode == "rx") {
            // Rx Mode
            gsetRfRxPin(false);
            if (bruceConfigPins.SDCARD_bus.checkConflict(bruceConfigPins.rfRx)) sdcardSPI.end();
            gpio_reset_pin((gpio_num_t)bruceConfigPins.rfRx);
            pinMode(bruceConfigPins.rfRx, INPUT);
        }
    }
    // no error
    return true;
}

void deinitRfModule() {
    if (bruceConfigPins.rfModule == CC1101_SPI_MODULE) {
        // setSidle() is a register write on the display's SPI instance; hold the
        // RF lock so it cannot open a transaction while the render task is
        // drawing (same assert class as the other entry points).
        rf_spi_lock();
        if (cc1101_spi_ready) {
            ELECHOUSE_cc1101.setSidle();
            cc1101_spi_ready = false;
        }
        rf_spi_unlock();
        digitalWrite(bruceConfigPins.CC1101_bus.io0, LOW);
        digitalWrite(bruceConfigPins.CC1101_bus.cs, HIGH);
        ioExpander.turnPinOnOff(IO_EXP_CC_RX, LOW);
        ioExpander.turnPinOnOff(IO_EXP_CC_TX, LOW);
    } else digitalWrite(bruceConfigPins.rfTx, LED_OFF);
}

void initCC1101once(SPIClass *SSPI) {
    // the init (); command may only be executed once in the entire program sequence. Otherwise problems can
 // arise. https://github.com/LSatan/SmartRC-CC1101-Driver-Lib/issues/65

    // derived from
    // https://github.com/LSatan/SmartRC-CC1101-Driver-Lib/blob/master/examples/Rc-Switch%20examples%20cc1101/ReceiveDemo_Advanced_cc1101/ReceiveDemo_Advanced_cc1101.ino
    if (SSPI != NULL) ELECHOUSE_cc1101.setSPIinstance(SSPI); // New, to use the SPI instance we want.
    else ELECHOUSE_cc1101.setSPIinstance(nullptr);
    ELECHOUSE_cc1101.setSpiPin(
        bruceConfigPins.CC1101_bus.sck,
        bruceConfigPins.CC1101_bus.miso,
        bruceConfigPins.CC1101_bus.mosi,
        bruceConfigPins.CC1101_bus.cs
    );
    ELECHOUSE_cc1101.setGDO0(bruceConfigPins.CC1101_bus.io0); // use Gdo0 for both Tx and Rx

    return;
}

 // patchable slot rf_set_freq (see rfGetRssi above).
__attribute__((noinline)) void setMHZ(float frequency) {
    ((void (*)(float))vndPatchTarget(VND_SLOT_RF_SET_FREQ))(frequency);
}

__attribute__((noinline, used)) void setMHZ_body(float frequency) {
    if (frequency > 928 || frequency < 280) {
        frequency = 433.92;
        Serial.println("Frequency out of band");
    }
    if (bruceConfigPins.rfModule == CC1101_SPI_MODULE) {
#if defined(T_EMBED)
        // Antenna switch first, and deliberately OUTSIDE rf_spi_lock() below:
        // SW0/SW1 are plain GPIO writes on their own pins, not SPI traffic, and
        // the 10 ms settle must not be spent holding the bus against the render
        // task. Only calibration and setMHZ touch the CC1101 over SPI, so those
        // stay inside the lock.
        static uint8_t antenna =
            200; // 0=(<300), 1=(350-468), 2=(>778), 200=start to settle at the fisrt time
        bool change = true;
#if !defined(T_EMBED_1101)
        // there's one version of T-Embed (White whith orange wheel) that has CC1101
        // which antenna has the same circuit as the new CC1101 version with different pinouts
        // this device uses 17 for CS
        if (bruceConfigPins.CC1101_bus.cs != 17) change = false;
#endif

 // SW1:1 SW0:0 --- 315MHz
 // SW1:0 SW0:1 --- 868/915MHz
 // SW1:1 SW0:1 --- 434MHz
        if (frequency <= 350 && antenna != 0 && change) {
            digitalWrite(CC1101_SW1_PIN, HIGH);
            digitalWrite(CC1101_SW0_PIN, LOW);
            antenna = 0;
            vTaskDelay(10 / portTICK_PERIOD_MS); // time to settle the antenna signal
        } else if (frequency > 350 && frequency < 468 && antenna != 1 && change) {
            digitalWrite(CC1101_SW1_PIN, HIGH);
            digitalWrite(CC1101_SW0_PIN, HIGH);
            antenna = 1;
            vTaskDelay(10 / portTICK_PERIOD_MS); // time to settle the antenna signal
        } else if (frequency > 778 && antenna != 2 && change) {
            digitalWrite(CC1101_SW1_PIN, LOW);
            digitalWrite(CC1101_SW0_PIN, HIGH);
            antenna = 2;
            vTaskDelay(10 / portTICK_PERIOD_MS); // time to settle the antenna signal
        }
#endif
        const bool preciseCalibration = (bruceConfigPins.rfFxdFreq);
        const uint8_t previousMode = preciseCalibration ? ELECHOUSE_cc1101.getMode() : 0;
        const uint8_t targetMode =
            preciseCalibration ? (previousMode != 0 ? previousMode : cc1101_mode_hint) : 0;
        const bool isTxProfile = (targetMode == 1);

        // One CC1101 burst, serialized against the display's SPI transactions (see
        // rf_spi_lock). Without this a scan driven from the console shared the
        // display's SPI instance with the render task and tripped the FreeRTOS
        // assert inside SPIClass::endTransaction().
        rf_spi_lock();
        if (preciseCalibration && previousMode != 0) ELECHOUSE_cc1101.setSidle();

        ELECHOUSE_cc1101.setMHZ(frequency);

        if (preciseCalibration) {
            cc1101ApplyPreciseCalibration(frequency, isTxProfile);

            // Re-entering RX/TX after the calibration is the step that used to
            // be assumed rather than checked: a synthesizer left in STARTCAL
            // ignores the strobe and the radio goes deaf (row 343). Verify, and
            // retry once from a clean calibration.
            const uint8_t want = (previousMode == 1) ? 0x11 : 0x0D;
            if (previousMode == 1) ELECHOUSE_cc1101.SetTx();
            else if (previousMode == 2) ELECHOUSE_cc1101.SetRx();
            if (previousMode != 0 && !cc1101RecoverIfStuck(want, 30)) {
                if (previousMode == 1) ELECHOUSE_cc1101.SetTx();
                else ELECHOUSE_cc1101.SetRx();
                cc1101WaitMarc(want, 30);
            }
        }
        rf_spi_unlock();
    }
}

int find_pulse_index(const std::vector<int> &indexed_durations, int duration) {
    int abs_duration = abs(duration);
    int closest_index = -1;
    int closest_diff = 999999; // Large number to find minimum difference

    for (size_t i = 0; i < indexed_durations.size(); i++) {
        int diff = abs(indexed_durations[i] - abs_duration);
        if (diff <= 50) { // ±50µs tolerance
            return i;     // Found a close match, return its index
        }
        if (diff < closest_diff) {
            closest_diff = diff;
            closest_index = i; // Store closest match
        }
    }

    // If there's space for a new duration, return -1 to signal adding it
    if (indexed_durations.size() < 4) { return -1; }

    return closest_index; // Otherwise, return the closest match
}

uint64_t reverse_bits(uint64_t num, uint8_t bits) {
    uint64_t res = 0;

    for (uint8_t i = 0; i < bits; ++i) {
        res <<= 1;
        res |= bitAt(num, i);
    }

    return res;
}

// Function to compute CRC-64-ECMA
uint64_t crc64_ecma(const std::vector<int> &data) {
    uint64_t crc = CRC64_ECMA_INIT;

    for (int value : data) {
        crc ^= (uint64_t)value << 56; // Use the value as the high byte
        for (int i = 0; i < 8; i++) {
            if (crc & 0x8000000000000000) {
                crc = (crc << 1) ^ CRC64_ECMA_POLY;
            } else {
                crc <<= 1;
            }
        }
    }

    return crc;
}

void addToRecentCodes(struct RfCodes rfcode) {
    recent_rfcodes.push_back(rfcode);
    if (recent_rfcodes.size() > RECENT_RFCODES_MAX) {
        recent_rfcodes.erase(recent_rfcodes.begin()); // evict oldest
    }
}

struct RfCodes selectRecentRfMenu() {
    options = {};
    struct RfCodes selected_code;

    for (size_t i = 0; i < recent_rfcodes.size(); i++) {
        if (recent_rfcodes[i].filepath == "") continue; // not inited

        options.emplace_back(recent_rfcodes[i].filepath.c_str(), [i, &selected_code]() {
            selected_code = recent_rfcodes[i];
        });
    }
    if (!recent_rfcodes.empty()) {
        options.emplace_back("Clear Recent", []() { recent_rfcodes.clear(); });
    }
    options.emplace_back("Main Menu", []() {});

    loopOptions(options);
    options.clear();

    return selected_code;
}
// RX callback for rfDiagReport(): hands the done event to a queue, nothing else.
static bool rf_diag_rx_cb(rmt_channel_handle_t, const rmt_rx_done_event_data_t *edata, void *user) {
    BaseType_t wake = pdFALSE;
    xQueueSendFromISR((QueueHandle_t)user, edata, &wake);
    return wake == pdTRUE;
}

rmt_channel_handle_t setup_rf_rx(int memSymbols, float frequency) {
    // The RMT driver only accepts a block count that is even and at least 48
    // ("mem_block_symbols must be even and at least 48"). A caller that handed
    // over anything else used to get NULL here, and NULL is the same answer as
    // "CC1101 missing" - so the capture path reported a dead radio while the
    // chip was perfectly fine. RfRxSession::begin() passed its `radioReady`
    // bool straight into this parameter, i.e. 0 or 1, which is exactly how
    // Scan/copy, `subghz rx` and the JS subghzRead() came to hear nothing at
    // all. Clamp instead of refusing: the block count only sizes the hardware
    // buffer, callers keep their own (larger) user buffer.
    if (memSymbols < RMT_MIN_BLOCK_SYMBOLS || (memSymbols % 2) != 0) memSymbols = RMT_DEFAULT_BLOCK_SYMBOLS;
    // 128 (3 hardware blocks) is the most this board's RMT pool gives a single
    // channel; a bigger request is clamped rather than refused.
    if (memSymbols > RMT_MAX_BLOCK_SYMBOLS) memSymbols = RMT_MAX_BLOCK_SYMBOLS;
    const float freq = frequency > 0 ? frequency : bruceConfigPins.rfFreq;
    if (!initRfModule("rx", freq)) return NULL;
    setMHZ(freq);
    rmt_rx_channel_config_t rx_channel_cfg = {};
    rx_channel_cfg.gpio_num = bruceConfigPins.rfModule == CC1101_SPI_MODULE
                                  ? gpio_num_t(bruceConfigPins.CC1101_bus.io0)
                                  : gpio_num_t(bruceConfigPins.rfRx); // GPIO number
    rx_channel_cfg.clk_src = RMT_CLK_SRC_DEFAULT;                     // select source clock
    rx_channel_cfg.resolution_hz = 1 * 1000 * 1000; // 1 MHz tick resolution, i.e., 1 tick = 1 µs
    rx_channel_cfg.mem_block_symbols = memSymbols;  // buffer size, memSymbols * 4 Bytes
    rx_channel_cfg.intr_priority = 0;               // interrupt priority
    rx_channel_cfg.flags.invert_in = false;         // do not invert input signal
    rx_channel_cfg.flags.with_dma = false;          // do not need DMA backend
    rx_channel_cfg.flags.allow_pd = false;     // do not allow power domain to be powered off in sleep mode
    rx_channel_cfg.flags.io_loop_back = false; // do not loop back output to input

    rmt_channel_handle_t rx_channel = NULL;
    esp_err_t err = rmt_new_rx_channel(&rx_channel_cfg, &rx_channel);
    if (err != ESP_OK) {
        // A caller that asked for a buffer larger than the RMT pool can provide
        // gets NULL and decides (the wardriver falls back to the default size);
        // the old ESP_ERROR_CHECK() aborted the whole firmware instead.
        RF_DBG("rmt_new_rx_channel(%d symbols) failed: %d", memSymbols, (int)err);
        return NULL;
    }
    return rx_channel;
}

// One-line answer to "why does nothing get captured": what the CC1101 thinks it
// is doing, and whether GDO0 is actually delivering pulses into the RMT. Every
// receive feature in this firmware sits on exactly those two things, so this
// splits a silent receiver into "radio not in RX" / "GDO0 silent" / "RMT/pin"
// without needing a second instrument.
String rfDiagReport(float frequency) {
    if (bruceConfigPins.rfModule != CC1101_SPI_MODULE) return "diag: this board has no CC1101";
    if (frequency <= 0) frequency = bruceConfigPins.rfFreq;
    if (!initRfModule("rx", frequency)) return "diag: CC1101 not found";
    setMHZ(frequency);

    rf_spi_lock();
    const uint8_t marc = ELECHOUSE_cc1101.SpiReadStatus(CC1101_MARCSTATE) & 0x1F;
    const uint8_t pktctrl0 = ELECHOUSE_cc1101.SpiReadReg(CC1101_PKTCTRL0);
    const uint8_t iocfg0 = ELECHOUSE_cc1101.SpiReadReg(CC1101_IOCFG0);
    const uint8_t pktstatus = ELECHOUSE_cc1101.SpiReadStatus(CC1101_PKTSTATUS);
    const uint8_t partnum = ELECHOUSE_cc1101.SpiReadStatus(CC1101_PARTNUM);
    const uint8_t version = ELECHOUSE_cc1101.SpiReadStatus(CC1101_VERSION);
    const int rssi = ELECHOUSE_cc1101.getRssi();
    rf_spi_unlock();

    String out = "diag freq=" + String(frequency, 2) + " partnum=0x";
    out += String(partnum, HEX);
    out += " version=0x" + String(version, HEX);
    out += " marcstate=0x";
    if (marc < 0x10) out += "0";
    out += String(marc, HEX);
    out += (marc == 0x0D) ? "(RX)" : ((marc == 0x01) ? "(IDLE)" : "(NOT-RX)");
    out += " pktctrl0=0x";
    if (pktctrl0 < 0x10) out += "0";
    out += String(pktctrl0, HEX);
    out += (pktctrl0 == 0x32) ? "(async)" : "(NOT-async)";
    out += " iocfg0=0x";
    if (iocfg0 < 0x10) out += "0";
    out += String(iocfg0, HEX);
    out += (iocfg0 == 0x0D) ? "(gdo0=data)" : "(gdo0!=data)";
    out += " cs=";
    out += String((pktstatus & 0x40) ? 1 : 0);
    out += " rssi=" + String(rssi);

    // State trace: which step leaves the synthesizer calibrating instead of in
    // RX. MARCSTATE 0x08 = STARTCAL, 0x0D = RX, 0x01 = IDLE. A chip that never
    // reaches 0x0D receives nothing at all, whatever the RMT does.
    rf_spi_lock();
    ELECHOUSE_cc1101.SpiStrobe(CC1101_SIDLE);
    vTaskDelay(pdMS_TO_TICKS(2));
    const uint8_t traceIdle = ELECHOUSE_cc1101.SpiReadStatus(CC1101_MARCSTATE) & 0x1F;
    ELECHOUSE_cc1101.SpiWriteReg(CC1101_FSCTRL0, 0x00); // no synthesizer offset
    ELECHOUSE_cc1101.SpiWriteReg(CC1101_TEST0, 0x0B);   // VCO HIGH, per the datasheet
    ELECHOUSE_cc1101.SpiWriteReg(CC1101_MCSM0, 0x08);   // no FS_AUTOCAL
    ELECHOUSE_cc1101.SpiStrobe(CC1101_SCAL);
    vTaskDelay(pdMS_TO_TICKS(5));
    const uint8_t traceCal = ELECHOUSE_cc1101.SpiReadStatus(CC1101_MARCSTATE) & 0x1F;
    ELECHOUSE_cc1101.SpiStrobe(CC1101_SIDLE);
    ELECHOUSE_cc1101.SpiStrobe(CC1101_SRX);
    vTaskDelay(pdMS_TO_TICKS(10));
    const uint8_t traceRx = ELECHOUSE_cc1101.SpiReadStatus(CC1101_MARCSTATE) & 0x1F;
    const int traceRssi = ELECHOUSE_cc1101.getRssi();
    rf_spi_unlock();
    out += "\ndiag trace: sidle=0x" + String(traceIdle, HEX) + " after-cal=0x" + String(traceCal, HEX) +
           " after-srx=0x" + String(traceRx, HEX) + " rssi=" + String(traceRssi);

    // Now the other half: does the pin produce pulses at all? A live OOK
    // receiver always shows slicer chatter in a normal band, so "0 bursts" is
    // the witness that GDO0 (or its pin) is dead rather than "no remote here".
    rmt_channel_handle_t ch = setup_rf_rx(RMT_MAX_BLOCK_SYMBOLS);
    if (ch == nullptr) {
        deinitRfModule();
        return out + "\ndiag gdo0: RMT channel refused";
    }
    QueueHandle_t q = xQueueCreate(2, sizeof(rmt_rx_done_event_data_t));
    if (q == nullptr) {
        rmt_del_channel(ch);
        deinitRfModule();
        return out + "\ndiag gdo0: no RAM for the queue";
    }
    rmt_rx_event_callbacks_t cbs = {};
    cbs.on_recv_done = rf_diag_rx_cb;
    rmt_rx_register_event_callbacks(ch, &cbs, q);
    rmt_enable(ch);
    rmt_receive_config_t cfg = {};
    cfg.signal_range_min_ns = 1000;
    cfg.signal_range_max_ns = 4000000; // 4 ms of silence ends a burst
    static rmt_symbol_word_t buf[RMT_MAX_BLOCK_SYMBOLS];
    rmt_receive(ch, buf, sizeof(buf), &cfg);

    uint32_t bursts = 0, symbols = 0;
    int firstDurations[4] = {0, 0, 0, 0};
    rmt_rx_done_event_data_t rx;
    const uint32_t t0 = millis();
    while (millis() - t0 < 2000 && bursts < 4) {
        if (xQueueReceive(q, &rx, pdMS_TO_TICKS(50)) == pdPASS) {
            if (bursts == 0 && rx.num_symbols > 0) {
                firstDurations[0] = rx.received_symbols[0].duration0;
                firstDurations[1] = rx.received_symbols[0].duration1;
            }
            bursts++;
            symbols += rx.num_symbols;
            rmt_receive(ch, buf, sizeof(buf), &cfg);
        }
    }
    rmt_disable(ch);
    rmt_del_channel(ch);
    vQueueDelete(q);
    deinitRfModule();

    out += "\ndiag gdo0: bursts=" + String(bursts) + " symbols=" + String(symbols) + " (2s window)";
    if (bursts > 0)
        out += " first=" + String(firstDurations[0]) + "us/" + String(firstDurations[1]) + "us";

    // Electrical self-test of the GDO0 line that needs no transmitter at all:
    // IOCFG0 can drive a divided crystal clock (0x30..0x3B = CLK_XOSC/1../1024)
    // instead of demodulated data. A wired-up GDO0 must show raw edges on a
    // silent band, so this separates "pin/wire fault" from "nothing on air" —
    // the one question an empty band could never answer.
    const int gdo = (int)bruceConfigPins.CC1101_bus.io0;
    rf_spi_lock();
    ELECHOUSE_cc1101.SpiWriteReg(CC1101_IOCFG0, 0x39); // CLK_XOSC/256 ~= 101 kHz
    rf_spi_unlock();
    int clkEdges = 0;
    {
        int last = digitalRead(gdo);
        const uint32_t cstart = millis();
        while (millis() - cstart < 50) {
            const int v = digitalRead(gdo);
            if (v != last) {
                clkEdges++;
                last = v;
            }
        }
    }
    rf_spi_lock();
    ELECHOUSE_cc1101.SpiWriteReg(CC1101_IOCFG0, 0x0D); // back to async data
    rf_spi_unlock();
    out += "\ndiag gdo0-clock: edges=" + String(clkEdges) + "/50ms ";
    out += (clkEdges > 0) ? "(line alive)" : "(LINE DEAD: pin/wire fault)";

    // Second witness, with no RMT in the path: poll the pin itself. If the pin
    // toggles but the RMT saw nothing, the fault is the RMT/GPIO-matrix setup;
    // if neither sees anything while carrier sense asserts, the chip is hearing
    // the band but GDO0 is not driving its pin at all.
    int edges = 0;
    int csSeen = 0;
    {
        rf_spi_lock();
        int last = digitalRead(gdo);
        const uint32_t pstart = millis();
        uint32_t lastCs = 0;
        while (millis() - pstart < 400) {
            const int v = digitalRead(gdo);
            if (v != last) {
                edges++;
                last = v;
            }
            if (millis() - lastCs >= 20) {
                lastCs = millis();
                if (ELECHOUSE_cc1101.SpiReadStatus(CC1101_PKTSTATUS) & 0x40) csSeen++;
            }
        }
        rf_spi_unlock();
    }
    out += "\ndiag pin" + String(gdo) + " raw-edges=" + String(edges) + "/400ms level=" + String(digitalRead(gdo)) +
           " cs-samples=" + String(csSeen);
    out += " | ";
    if (clkEdges == 0)
        out += "GDO0 dead even with clock output -> wrong pin or broken wire";
    else if (edges > 0)
        out += "GDO0 toggles";
    else if (csSeen > 0)
        out += "carrier seen but GDO0 flat -> GDO0 output/pin fault";
    else
        out += "no carrier and no edges -> band quiet (press a remote) or RX path dead";
    Serial.println(out);
    return out;
}

bool setMHZMenu() {
    if (bruceConfigPins.rfModule != CC1101_SPI_MODULE) return false;
    if (check(SelPress)) {
        options = {};
        int ind = 0;
        int arraySize = sizeof(subghz_frequency_list) / sizeof(subghz_frequency_list[0]);
        for (int i = 0; i < arraySize; i++) {
            if (subghz_frequency_list[i] - bruceConfigPins.rfFreq < 0.1) ind = i;
            String tmp = String(subghz_frequency_list[i], 2) + "Mhz";
            options.push_back({tmp.c_str(), [=]() { bruceConfigPins.rfFreq = subghz_frequency_list[i]; }});
        }
        loopOptions(options, ind);
        options.clear();
        setMHZ(bruceConfigPins.rfFreq);
        return true;
    }
    return false;
}

void rf_range_selection(float currentFrequency) {
    int option = 0;
    float freq = currentFrequency > 0 ? currentFrequency : bruceConfigPins.rfFreq;
    int idx = bruceConfigPins.rfFxdFreq ? 0 : 2 + constrain(bruceConfigPins.rfScanRange, 0, 3);
    options = {
        {String("Fixed [" + String(bruceConfigPins.rfFreq) + "]").c_str(),
         [=]() { bruceConfigPins.setRfFreq(bruceConfigPins.rfFreq, 1); }                                               },
        {String("Choose Fixed").c_str(),                                   [&]() { option = 1; }                       },
        {subghz_frequency_ranges[0],                                       [=]() { bruceConfigPins.setRfScanRange(0); }},
        {subghz_frequency_ranges[1],                                       [=]() { bruceConfigPins.setRfScanRange(1); }},
        {subghz_frequency_ranges[2],                                       [=]() { bruceConfigPins.setRfScanRange(2); }},
        {subghz_frequency_ranges[3],                                       [=]() { bruceConfigPins.setRfScanRange(3); }},
    };

    loopOptions(options, idx);
    options.clear();

    if (option == 1) { // Fixed Frequency Selector
        options = {};
        int ind = 0;
        int arraySize = sizeof(subghz_frequency_list) / sizeof(subghz_frequency_list[0]);
        for (int i = 0; i < arraySize; i++) {
            String tmp = String(subghz_frequency_list[i], 2) + "Mhz";
            if (int(freq * 100) == int(subghz_frequency_list[i] * 100)) ind = i;
            options.push_back({tmp.c_str(), [=]() {
                                   bruceConfigPins.setRfFreq(subghz_frequency_list[i], 1);
                               }});
        }
        loopOptions(options, ind);
        options.clear();
    }

    if (bruceConfigPins.rfFxdFreq) displayTextLine("Scan freq set to " + String(bruceConfigPins.rfFreq));
    else displayTextLine("Range set to " + String(subghz_frequency_ranges[bruceConfigPins.rfScanRange]));
}

// keeloq_encrypt / keeloq_decrypt / keeloq_normal_learning moved to
// protocols/rf_keeloq.cpp (declared via protocols/rf_keeloq.h, included by
// rf_utils.h). reverse_bits stays here since it is a general bit helper.
