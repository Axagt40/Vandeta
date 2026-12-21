#include "cli.h"
#include "badusb_commands.h"
#include "ble_commands.h"
#include "core/sd_functions.h"
#include "crypto_commands.h"
#include "debug_commands.h"
#include "devflash_commands.h"
#include "modem_commands.h"
#include "rfbits_commands.h"
#include "watch_commands.h"
#include "more_atk_commands.h"
#if defined(T_EMBED_1101)
#include "modules/netwar/netwar.h"
#endif
#include "gpio_commands.h"
#include "i2c_commands.h"
#include "interpreter_commands.h"
#include "ir_commands.h"
#include "mitm_commands.h"
#include "nrf_commands.h"
#include "patch_commands.h"
#include "power_commands.h"
#include "rf_commands.h"
#include "rfid_commands.h"
#include "screen_commands.h"
#include "settings_commands.h"
#include "sound_commands.h"
#include "storage_commands.h"
#include "tune_commands.h"
#include "util_commands.h"
#include "v16_commands.h"
#include "wifi_commands.h"
#include <globals.h>

void cliErrorCallback(cmd_error *e) {
    CommandError cmdError(e); // Create wrapper object

    serialDevice->print("ERROR: ");
    serialDevice->println(cmdError.toString());

    if (cmdError.hasCommand()) {
        serialDevice->print("Did you mean \"");
        serialDevice->print(cmdError.getCommand().toString());
        serialDevice->println("\"?");
    }
}

SerialCli::SerialCli() { setup(); }

void SerialCli::setup() {
    _cli.setOnError(cliErrorCallback);

    createCryptoCommands(&_cli);
    createGpioCommands(&_cli);
    createI2cCommands(&_cli); // Wire Tools I2C scan/read/dump (ported from 1.17)
    createIrCommands(&_cli);
    createPowerCommands(&_cli);
    createRfCommands(&_cli);
    createRfidCommands(&_cli);
    createSettingsCommands(&_cli);
    createStorageCommands(&_cli);
    createUtilCommands(&_cli);
    createWifiCommands(&_cli);
    #if defined(T_EMBED_1101)
    createNetwarCommands(&_cli);
#endif // T-Embed dashboard host (netwar on|off|status)
    createDebugCommands(&_cli); // Developer Options verbs (gated on bruceConfig.usbDebug)
    createTuneCommands(&_cli); // tunables (gated on Developer Mode)
    createPatchCommands(&_cli); // variant tables (same gate)
    createDevFlashCommands(&_cli); // app-only OTA upload (same gate)
    createRfBitsCommands(&_cli); // bit editor + de Bruijn forcer
    createWatchCommands(&_cli); // blue-team dashboard + fingerprints
    createModemCommands(&_cli); // audio FSK modem
    createBleCommands(&_cli);   // headless BLE spam (no mquickjs interpreter)

#ifdef USB_as_HID
    createBadUsbCommands(&_cli);
#endif
#ifndef LITE_VERSION
    createInterpreterCommands(&_cli);
    createMoreCommands(&_cli);  // More-style WiFi attacks (console driver)
    createMitmCommands(&_cli); // DNS Inject / HTML Intercept (console driver)
#endif
    createNrfCommands(&_cli); // NRF24 capture/replay console driver
    createV16Commands(&_cli); // 1.6 session/pos/nrf24 feature verbs
#ifdef HAS_SCREEN
    createScreenCommands(&_cli);
#endif
#if defined(HAS_NS4168_SPKR) || defined(BUZZ_PIN)
    createSoundCommands(&_cli);
#endif
}
