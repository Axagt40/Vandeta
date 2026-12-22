#include "settings_commands.h"
#include "core/led_control.h"
#include <globals.h>

uint32_t settingsCallback(cmd *c) {
    Command cmd(c);

    Argument setting_name_arg = cmd.getArgument("setting_name");
    Argument setting_value_arg = cmd.getArgument("setting_value");
    String setting_name = setting_name_arg.getValue();
    String setting_value = setting_value_arg.getValue();
    setting_name.trim();
    setting_value.trim();

    JsonDocument jsonDoc = bruceConfig.toJson();
    JsonObject setting = jsonDoc.as<JsonObject>();

    if (setting_name.length() == 0 && setting_value.length() == 0) {
        // no args, just prints current config
        serializeJsonPretty(jsonDoc, Serial);
        serialDevice->println("");
        return true;
    }

    // Pin/device settings live in bruceConfigPins, which is not part of
    // bruceConfig.toJson(); handle them before the bruceConfig whitelist check
    // below (otherwise they are wrongly rejected as "Invalid field name").
    {
        // A read must not write. With no value this block used to fall through to
        // setXxx("".toInt()) == 0, so `settings irTxRepeats` zeroed the very field
        // it was asked to report (found while testing the phase 2 IR repeat
        // variants). Report the current pin value instead, and apply nothing.
        if (setting_value.length() == 0) {
            JsonDocument pinsDoc;
            JsonObject pinRoot = pinsDoc.to<JsonObject>();
            bruceConfigPins.toJson(pinRoot);
            // toJson() writes the pin keys flat into the object it is given;
            // the loop below also accepts a MAC-keyed (file-layout) object, so
            // this keeps working if that layout ever changes.
            JsonVariant cur = pinRoot[setting_name];
            for (JsonPair kv : pinRoot) {
                if (cur.isNull() && kv.value().is<JsonObject>()) cur = kv.value()[setting_name];
            }
            if (!cur.isNull()) {
                serialDevice->println(setting_name + " = " + cur.as<String>());
                return true;
            }
        }
        bool isPinField = true;
        if (setting_name == "bleName") bruceConfigPins.setBleName(setting_value);
        else if (setting_name == "irTx") bruceConfigPins.setIrTxPin(setting_value.toInt());
        else if (setting_name == "irTxRepeats")
            bruceConfigPins.setIrTxRepeats(static_cast<uint8_t>(setting_value.toInt()));
        else if (setting_name == "irRx") bruceConfigPins.setIrRxPin(setting_value.toInt());
        else if (setting_name == "rfTx") bruceConfigPins.setRfTxPin(setting_value.toInt());
        else if (setting_name == "rfRx") bruceConfigPins.setRfRxPin(setting_value.toInt());
        else if (setting_name == "rfModule")
            bruceConfigPins.setRfModule(static_cast<RFModules>(setting_value.toInt()));
        else if (setting_name == "rfFreq") bruceConfigPins.setRfFreq(setting_value.toFloat());
        else if (setting_name == "rfFxdFreq") bruceConfigPins.setRfFxdFreq(setting_value.toInt());
        else if (setting_name == "rfScanRange") bruceConfigPins.setRfScanRange(setting_value.toInt());
        else if (setting_name == "rfidModule")
            bruceConfigPins.setRfidModule(static_cast<RFIDModules>(setting_value.toInt()));
        else isPinField = false;
        if (isPinField) {
            serialDevice->println(setting_name + " = " + setting_value);
            return true;
        }
    }

    if (setting[setting_name].isNull()) {
        serialDevice->println("Invalid field name: " + setting_name);
        return false;
    }

    if (setting_value.length() == 0) {
        serialDevice->print(setting_name + " = ");
        serialDevice->println(setting[setting_name].as<String>());
        return true;
    }

    // TODO: improve this logic and move to BruceConfig
    if (setting_name == "priColor") bruceConfig.setUiColor(setting_value.toInt());
    if (setting_name == "rot") bruceConfigPins.setRotation(setting_value.toInt());
    if (setting_name == "dimmerSet") bruceConfig.setDimmer(setting_value.toInt());
    if (setting_name == "bright") bruceConfig.setBright(setting_value.toInt());
    if (setting_name == "tmz") bruceConfig.setTmz(setting_value.toFloat());
    if (setting_name == "soundEnabled") bruceConfig.setSoundEnabled(setting_value.toInt());
    if (setting_name == "wifiAtStartup") bruceConfig.setWifiAtStartup(setting_value.toInt());
    if (setting_name == "webUI") {
        bruceConfig.setWebUICreds(
            setting_value.substring(0, setting_value.indexOf(",")),
            setting_value.substring(setting_value.indexOf(",") + 1)
        );
    }
    if (setting_name == "wifiAp") {
        bruceConfig.setWifiApCreds(
            setting_value.substring(0, setting_value.indexOf(",")),
            setting_value.substring(setting_value.indexOf(",") + 1)
        );
    }
    if (setting_name == "wifi") {
        bruceConfig.addWifiCredential(
            setting_value.substring(0, setting_value.indexOf(",")),
            setting_value.substring(setting_value.indexOf(",") + 1)
        );
    }
    if (setting_name == "wigleBasicToken") bruceConfig.setWigleBasicToken(setting_value);
    if (setting_name == "wdgwarsApiKey") bruceConfig.setWdgwarsApiKey(setting_value);
    if (setting_name == "devMode") bruceConfig.setDevMode(setting_value.toInt());
    if (setting_name == "usbDebug") bruceConfig.setUsbDebug(setting_value.toInt());
    if (setting_name == "usbDebugDevMode") bruceConfig.setUsbDebugDevMode(setting_value.toInt());
    if (setting_name == "usbDebugBinary") bruceConfig.setUsbDebugBinary(setting_value.toInt());
    if (setting_name == "safetyTimeout") bruceConfig.setSafetyTimeout(setting_value.toInt());
    if (setting_name == "batterySaver") bruceConfig.setBatterySaver(setting_value.toInt());
    if (setting_name == "chargeLimit") bruceConfig.setChargeLimit(setting_value.toInt());
    if (setting_name == "chargeOptimize") bruceConfig.setChargeOptimize(setting_value.toInt());
    if (setting_name == "disabledMenus") bruceConfig.addDisabledMenu(setting_value);

    return true;
}

/// `led off` / `led on [bright]` / `led <0-100>`
///
/// The LED settings live behind the Config menu and had no console verb, which
/// makes an unattended run (or a bring-up on the bench) turn the front LED on at
/// every boot with no way to switch it off over serial. This persists the value,
/// so the next boot comes up with the same brightness.
uint32_t ledCallback(cmd *c) {
    Command cmd(c);
    String state = cmd.getArgument(0).getValue();
    String value = cmd.getArgument(1).getValue();
    state.trim();
    state.toLowerCase();
    value.trim();

    int bright = bruceConfig.ledBright;
    if (state == "off") {
        bright = 0;
    } else if (state == "on") {
        bright = value.length() ? value.toInt() : (bruceConfig.ledBright > 0 ? bruceConfig.ledBright : 50);
    } else if (state.length() && isDigit(state[0])) {
        bright = state.toInt();
    }
    bright = constrain(bright, 0, 100);

#ifdef HAS_RGB_LED
    // The LED Colour "OFF" entry stores black, and brightness cannot light a
    // black strip: `led on` restored the brightness but the LED stayed dark
    // (ledBright=0 and ledColor=0 were both stored on the board).
    if (bright > 0) ledEnsureColor();
#endif
    bruceConfig.setLedBright(bright);
    bruceConfig.saveFile();
    beginLed();
    setLedBrightness(bright);
    serialDevice->println(
        String("led bright=") + String(bruceConfig.ledBright) + " color=0x" + String(bruceConfig.ledColor, 16)
    );
    return true;
}

uint32_t factoryResetCallback(cmd *c) {
    bruceConfig.factoryReset();
    serialDevice->println("Factory reset done");
    return true;
}

void createSettingsCommands(SimpleCLI *cli) {
    cli->addCommand("factory_reset", factoryResetCallback);

    Command cmd = cli->addCommand("set/tings", settingsCallback);
    cmd.addPosArg("setting_name", "");
    cmd.addPosArg("setting_value", "");

    Command led = cli->addCommand("led", ledCallback);
    led.addPosArg("state", "");
    led.addPosArg("value", "");
}
