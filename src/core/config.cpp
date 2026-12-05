#include "core/dev/iram_patch.h"
#include "config.h"
#include "core/sound_theme.h" // SOUND_THEME_COUNT for the theme clamp
#include "core/dev/tunables.h" // tunables, stored under "tuning"
#include "core/settings.h"            // applyBatterySaver/applyChargeLimit on change
#include "core/usb_debug/usbdebug.h" // applyEnabled/releaseResources on toggle
#include "core/i18n.h"
#include "mifare_keys_manager.h"
#include "sd_functions.h"
#include <algorithm>

JsonDocument BruceConfig::toJson() const {
    JsonDocument jsonDoc;
    JsonObject setting = jsonDoc.to<JsonObject>();

    setting["priColor"] = String(priColor, HEX);
    setting["secColor"] = String(secColor, HEX);
    setting["bgColor"] = String(bgColor, HEX);
    setting["themeFile"] = themePath;
    setting["themeOnSd"] = theme.fs;

    setting["dimmerSet"] = dimmerSet;
    setting["bright"] = bright;
    setting["automaticTimeUpdateViaNTP"] = automaticTimeUpdateViaNTP;
    setting["tmz"] = tmz;
    setting["dst"] = dst;
    setting["clock24hr"] = clock24hr;
    setting["soundEnabled"] = soundEnabled;
    setting["soundVolume"] = soundVolume;
    setting["soundTheme"] = soundTheme;
    setting["wifiAtStartup"] = wifiAtStartup;
    setting["wifiHopPlan"] = wifiHopPlan;
    setting["instantBoot"] = instantBoot;
    setting["keyboardLang"] = keyboardLang;
    setting["language"] = language;

#ifdef HAS_RGB_LED
    setting["ledBright"] = ledBright;
    setting["ledColor"] = String(ledColor, HEX);
    setting["ledBlinkEnabled"] = ledBlinkEnabled;
    setting["ledEffect"] = ledEffect;
    setting["ledEffectSpeed"] = ledEffectSpeed;
    setting["ledEffectDirection"] = ledEffectDirection;
#endif

    JsonObject _webUI = setting["webUI"].to<JsonObject>();
    _webUI["user"] = webUI.user;
    _webUI["pwd"] = webUI.pwd;
    JsonObject _webUISessions = setting["webUISessions"].to<JsonObject>();
    for (size_t i = 0; i < webUISessions.size(); i++) { _webUISessions[String(i + 1)] = webUISessions[i]; }

    JsonObject _wifiAp = setting["wifiAp"].to<JsonObject>();
    _wifiAp["ssid"] = wifiAp.ssid;
    _wifiAp["pwd"] = wifiAp.pwd;
    setting["wifiMAC"] = wifiMAC; //@IncursioHack
    setting["TerminalLog"] = TerminalLog;

    JsonArray _evilWifiNames = setting["evilWifiNames"].to<JsonArray>();
    for (auto key : evilWifiNames) _evilWifiNames.add(key);

    JsonObject _evilWifiEndpoints = setting["evilWifiEndpoints"].to<JsonObject>();
    _evilWifiEndpoints["getCredsEndpoint"] = evilPortalEndpoints.getCredsEndpoint;
    _evilWifiEndpoints["setSsidEndpoint"] = evilPortalEndpoints.setSsidEndpoint;
    _evilWifiEndpoints["showEndpoints"] = evilPortalEndpoints.showEndpoints;
    _evilWifiEndpoints["allowSetSsid"] = evilPortalEndpoints.allowSetSsid;
    _evilWifiEndpoints["allowGetCreds"] = evilPortalEndpoints.allowGetCreds;
    _evilWifiEndpoints["gatewayIp"] = evilPortalGatewayIp;

    setting["evilWifiPasswordMode"] = evilPortalPasswordMode;

    JsonObject _wifi = setting["wifi"].to<JsonObject>();
    for (const auto &pair : wifi) { _wifi[pair.first] = pair.second; }

    setting["startupApp"] = startupApp;
    setting["startupAppJSInterpreterFile"] = startupAppJSInterpreterFile;
    setting["wigleBasicToken"] = wigleBasicToken;
    setting["wdgwarsApiKey"] = wdgwarsApiKey;
    setting["devMode"] = devMode;
    setting["usbDebug"] = usbDebug;
    setting["usbDebugDevMode"] = usbDebugDevMode;
    setting["usbDebugBinary"] = usbDebugBinary;
    setting["jamNoTimeout"] = jamNoTimeout;
    setting["batterySaver"] = batterySaver;
    setting["chargeLimit"] = chargeLimit;
    setting["chargeOptimize"] = chargeOptimize;
    setting["backHoldAction"] = backHoldAction;
    setting["uiGradient"] = uiGradient;
    setting["colorInverted"] = colorInverted;

    setting["badUSBBLEKeyboardLayout"] = badUSBBLEKeyboardLayout;
    setting["badUSBBLEKeyDelay"] = badUSBBLEKeyDelay;
    setting["badUSBBLEShowOutput"] = badUSBBLEShowOutput;
    setting["badUSBBLEHidType"] = badUSBBLEHidType;
    setting["badUSBBLEVid"] = badUSBBLEVid;
    setting["badUSBBLEPid"] = badUSBBLEPid;
    setting["badUSBBLEManufacturer"] = badUSBBLEManufacturer;
    setting["badUSBBLEProduct"] = badUSBBLEProduct;
    setting["badUSBBLESerial"] = badUSBBLESerial;
    setting["badUSBBLEStringDelay"] = badUSBBLEStringDelay;
    setting["badUSBBLEPayloadDir"] = badUSBBLEPayloadDir;
    setting["badUSBBLEDefaultPayload"] = badUSBBLEDefaultPayload;
    setting["badUSBBLECustomLayoutFile"] = badUSBBLECustomLayoutFile;
    setting["badUSBBLEApplePatch"] = badUSBBLEApplePatch;
    setting["rfWardriverFreq"] = rfWardriverFreq;
    setting["rfWardriverDedupeMs"] = rfWardriverDedupeMs;
    setting["rfWardriverMinPulses"] = rfWardriverMinPulses;
    setting["rfWardriverMode"] = rfWardriverMode;

 // Developer tunables. One object, fed by one table. Entries
    // flagged TUNE_BACKED are already written above under their own keys - a
    // second copy of one value is exactly how two settings for one thing appear,
    // so they are skipped here.
    JsonObject tuning = setting["tuning"].to<JsonObject>();
    for (int i = 0; i < tuneCount(); i++) {
        const tune_entry *e = tuneAt(i);
        if (e == nullptr || (e->flags & TUNE_BACKED)) continue;
        tuning[e->name] = tuneGet(e);
    }

    JsonArray dm = setting["disabledMenus"].to<JsonArray>();
    for (size_t i = 0; i < disabledMenus.size(); i++) { dm.add(disabledMenus[i]); }

    JsonArray qrArray = setting["qrCodes"].to<JsonArray>();
    for (const auto &entry : qrCodes) {
        JsonObject qrEntry = qrArray.add<JsonObject>();
        qrEntry["menuName"] = entry.menuName;
        qrEntry["content"] = entry.content;
    }

    return jsonDoc;
}

void BruceConfig::fromFile(bool checkFS) {
    FS *fs;
    if (checkFS) {
        if (!getFsStorage(fs)) {
            log_i("Fail getting filesystem for config");
            return;
        }
    } else {
        if (checkLittleFsSize()) fs = &LittleFS;
        else return;
    }

    if (!fs->exists(filepath)) {
        log_i("Config file not found. Creating default config");
        return saveFile();
    }

    File file;
    file = fs->open(filepath, FILE_READ);
    if (!file) {
        log_i("Config file not found. Using default values");
        return;
    }

    // Deserialize the JSON document
    JsonDocument jsonDoc;
    if (deserializeJson(jsonDoc, file)) {
        Serial.println("Failed to read config file, using default configuration");
        return;
    }
    file.close();

    JsonObject setting = jsonDoc.as<JsonObject>();
    int count = 0;

    // Colours are hex strings in a config the firmware saved, but a config
    // written by a script may carry them as numbers; strtoul() on a numeric
    // variant returns null and used to fault the boot, so accept both.
    auto readColor = [&](const char *key, auto &out) {
        JsonVariant value = setting[key];
        if (value.isNull()) return false;
        if (value.is<const char *>()) out = strtoul(value.as<const char *>(), nullptr, 16);
        else out = value.as<uint32_t>();
        return true;
    };

    if (!readColor("priColor", priColor)) {
        count++;
        log_e("Fail");
    }
    if (!readColor("secColor", secColor)) {
        count++;
        log_e("Fail");
    }
    if (!readColor("bgColor", bgColor)) {
        count++;
        log_e("Fail");
    }

    if (!setting["themeFile"].isNull()) {
        themePath = setting["themeFile"].as<String>();
    } else {
        count++;
        log_e("Fail");
    }
    if (!setting["themeOnSd"].isNull()) {
        theme.fs = setting["themeOnSd"].as<int>();
    } else {
        count++;
        log_e("Fail");
    }

    if (!setting["dimmerSet"].isNull()) {
        dimmerSet = setting["dimmerSet"].as<int>();
    } else {
        count++;
        log_e("Fail");
    }
    if (!setting["bright"].isNull()) {
        bright = setting["bright"].as<int>();
    } else {
        count++;
        log_e("Fail");
    }
    if (!setting["automaticTimeUpdateViaNTP"].isNull()) {
        automaticTimeUpdateViaNTP = setting["automaticTimeUpdateViaNTP"].as<bool>();
    } else {
        count++;
        log_e("Fail");
    }
    if (!setting["tmz"].isNull()) {
        tmz = setting["tmz"].as<float>();
    } else {
        count++;
        log_e("Fail");
    }
    if (!setting["dst"].isNull()) {
        dst = setting["dst"].as<bool>();
    } else {
        count++;
        log_e("Fail");
    }
    if (!setting["clock24hr"].isNull()) {
        clock24hr = setting["clock24hr"].as<bool>();
    } else {
        count++;
        log_e("Fail");
    }
    if (!setting["soundEnabled"].isNull()) {
        soundEnabled = setting["soundEnabled"].as<int>();
    } else {
        count++;
        log_e("Fail");
    }
    if (!setting["soundVolume"].isNull()) {
        soundVolume = setting["soundVolume"].as<int>();
    } else {
        count++;
        log_e("Fail");
    }
    // A config written before the theme existed has no such key: keep those
    // users on the old blips rather than changing how the device sounds
    // without being asked. Fresh configs get VANDETA from the default.
    if (!setting["soundTheme"].isNull()) {
        soundTheme = setting["soundTheme"].as<int>();
    } else {
        soundTheme = 1; // CLASSIC
    }
    if (!setting["wifiAtStartup"].isNull()) {
        wifiAtStartup = setting["wifiAtStartup"].as<int>();
    } else {
        count++;
        log_e("Fail");
    }
    // A config written before the plan existed keeps the 1-11 sweep, which is
    // exactly what the page used to do.
    if (!setting["wifiHopPlan"].isNull()) {
        wifiHopPlan = setting["wifiHopPlan"].as<int>();
    } else {
        wifiHopPlan = 0;
    }
    if (!setting["instantBoot"].isNull()) {
        instantBoot = setting["instantBoot"].as<int>();
    } else {
        count++;
        log_e("Fail");
    }
    if (!setting["keyboardLang"].isNull()) {
        keyboardLang = setting["keyboardLang"].as<String>();
    } else {
        keyboardLang = "QWERTY";
    }
    // A bruce.conf written before the language existed keeps English.
    if (!setting["language"].isNull()) {
        language = setting["language"].as<int>();
    } else {
        language = 0;
    }

#ifdef HAS_RGB_LED
    if (!setting["ledBright"].isNull()) {
        ledBright = setting["ledBright"].as<int>();
    } else {
        count++;
        log_e("Fail");
    }
    if (!readColor("ledColor", ledColor)) {
        count++;
        log_e("Fail");
    }
    if (!setting["ledBlinkEnabled"].isNull()) {
        ledBlinkEnabled = setting["ledBlinkEnabled"].as<int>();
    } else {
        count++;
        log_e("Fail");
    }
    if (!setting["ledEffect"].isNull()) {
        ledEffect = setting["ledEffect"].as<int>();
    } else {
        count++;
        log_e("Fail");
    }
    if (!setting["ledEffectSpeed"].isNull()) {
        ledEffectSpeed = setting["ledEffectSpeed"].as<int>();
    } else {
        count++;
        log_e("Fail");
    }
    if (!setting["ledEffectDirection"].isNull()) {
        ledEffectDirection = setting["ledEffectDirection"].as<int>();
    } else {
        count++;
        log_e("Fail");
    }
#endif

    if (!setting["webUI"].isNull()) {
        JsonObject webUIObj = setting["webUI"].as<JsonObject>();
        webUI.user = webUIObj["user"].as<String>();
        webUI.pwd = webUIObj["pwd"].as<String>();
    } else {
        count++;
        log_e("Fail");
    }
    // The shipped WebUI password became "vandt". A config written before that
    // still carries the old default, which would leave an existing install
    // refusing the password the login page now suggests; move that one value
    // once, on load. A password the user chose is never touched.
    if (webUI.pwd == "bruce" || webUI.pwd == "brucenet") webUI.pwd = "vandt";

    if (!setting["webUISessions"].isNull()) {
        webUISessions.clear();
        JsonObject webUISessionsObj = setting["webUISessions"].as<JsonObject>();
        for (JsonPair kv : webUISessionsObj) { webUISessions.push_back(kv.value().as<String>()); }
    } else {
        count++;
        log_e("Fail");
    }

    if (!setting["wifiAp"].isNull()) {
        JsonObject wifiApObj = setting["wifiAp"].as<JsonObject>();
        wifiAp.ssid = wifiApObj["ssid"].as<String>();
        wifiAp.pwd = wifiApObj["pwd"].as<String>();
    } else {
        count++;
        log_e("Fail");
    }
    // Same as the WebUI password: the old AP default is migrated once, and only
    // when the stored SSID is exactly that default, so a name the user picked
    // survives the rename.
    if (wifiAp.ssid == "BruceNet") wifiAp.ssid = "VndtNet";

    //@IncursioHack
    if (!setting["wifiMAC"].isNull()) {
        wifiMAC = setting["wifiMAC"].as<String>();
    } else {
        wifiMAC = "";
        count++;
        log_e("wifiMAC not found, using default");
    }
    if (!setting["TerminalLog"].isNull()) {
        TerminalLog = setting["TerminalLog"].as<bool>();
    } else {
        count++;
        log_e("TerminalLog not found, using default");
    }

    // Wifi List
    if (!setting["wifi"].isNull()) {
        wifi.clear();
        JsonObject wifiObj = setting["wifi"].as<JsonObject>();
        for (JsonPair kv : wifiObj) wifi[kv.key().c_str()] = kv.value().as<String>();
    } else {
        count++;
        log_e("Fail");
    }

    if (!setting["evilWifiNames"].isNull()) {
        evilWifiNames.clear();
        JsonArray _evilWifiNames = setting["evilWifiNames"].as<JsonArray>();
        for (JsonVariant key : _evilWifiNames) evilWifiNames.insert(key.as<String>());
    } else {
        count++;
        log_e("Fail");
    }

    if (!setting["evilWifiEndpoints"].isNull()) {
        JsonObject evilPortalEndpointsObj = setting["evilWifiEndpoints"].as<JsonObject>();
        evilPortalEndpoints.getCredsEndpoint = evilPortalEndpointsObj["getCredsEndpoint"].as<String>();
        evilPortalEndpoints.setSsidEndpoint = evilPortalEndpointsObj["setSsidEndpoint"].as<String>();
        evilPortalEndpoints.showEndpoints = evilPortalEndpointsObj["showEndpoints"].as<bool>();
        evilPortalEndpoints.allowSetSsid = evilPortalEndpointsObj["allowSetSsid"].as<bool>();
        evilPortalEndpoints.allowGetCreds = evilPortalEndpointsObj["allowGetCreds"].as<bool>();
        if (!evilPortalEndpointsObj["gatewayIp"].isNull()) {
            evilPortalGatewayIp = evilPortalEndpointsObj["gatewayIp"].as<String>();
        } else {
            evilPortalGatewayIp = "172.0.0.1";
        }
    } else {
        count++;
        log_e("Fail");
    }

    if (!setting["evilWifiPasswordMode"].isNull()) {
        int mode = setting["evilWifiPasswordMode"].as<int>();
        if (mode >= 0 && mode <= 2) {
            evilPortalPasswordMode = static_cast<EvilPortalPasswordMode>(mode);
        } else {
            evilPortalPasswordMode = FULL_PASSWORD;
            log_w("Invalid evilWifiPasswordMode, using FULL_PASSWORD");
        }
    } else {
        count++;
        log_e("Fail");
    }

    if (!setting["startupApp"].isNull()) {
        startupApp = setting["startupApp"].as<String>();
    } else {
        count++;
        log_e("Fail");
    }
    if (!setting["startupAppJSInterpreterFile"].isNull()) {
        startupAppJSInterpreterFile = setting["startupAppJSInterpreterFile"].as<String>();
    } else {
        count++;
        log_e("Fail");
    }

    if (!setting["wigleBasicToken"].isNull()) {
        wigleBasicToken = setting["wigleBasicToken"].as<String>();
    } else {
        count++;
        log_e("Fail");
    }
    if (!setting["wdgwarsApiKey"].isNull()) {
        wdgwarsApiKey = setting["wdgwarsApiKey"].as<String>();
    } else {
        count++;
        log_e("Fail");
    }
    if (!setting["devMode"].isNull()) {
        devMode = setting["devMode"].as<int>();
    } else {
        count++;
        log_e("Fail");
    }

    if (!setting["usbDebug"].isNull()) {
        usbDebug = setting["usbDebug"].as<int>();
    } else {
        count++;
        log_e("Fail");
    }

    if (!setting["usbDebugDevMode"].isNull()) {
        usbDebugDevMode = setting["usbDebugDevMode"].as<int>();
    } else {
        count++;
        log_e("Fail");
    }

    if (!setting["usbDebugBinary"].isNull()) {
        usbDebugBinary = setting["usbDebugBinary"].as<int>();
    } else {
        count++;
        log_e("Fail");
    }
    // New keys: a bruce.conf written before they existed simply has no entry,
    // so they are not failures - keep the defaults instead of logging/counting.
    if (!setting["batterySaver"].isNull()) { batterySaver = setting["batterySaver"].as<int>(); }
    if (!setting["chargeLimit"].isNull()) { chargeLimit = setting["chargeLimit"].as<int>(); }
    if (!setting["chargeOptimize"].isNull()) { chargeOptimize = setting["chargeOptimize"].as<int>(); }
    if (!setting["jamNoTimeout"].isNull()) { jamNoTimeout = setting["jamNoTimeout"].as<int>(); }
    if (!setting["backHoldAction"].isNull()) { backHoldAction = setting["backHoldAction"].as<int>(); }
    if (!setting["uiGradient"].isNull()) { uiGradient = setting["uiGradient"].as<int>() != 0; }
    if (!setting["colorInverted"].isNull()) {
        colorInverted = setting["colorInverted"].as<int>();
    } else {
        count++;
        log_e("Fail");
    }

    if (!setting["badUSBBLEKeyboardLayout"].isNull()) {
        badUSBBLEKeyboardLayout = setting["badUSBBLEKeyboardLayout"].as<int>();
    } else {
        count++;
        log_e("Fail");
    }

    if (!setting["badUSBBLEKeyDelay"].isNull()) {
        badUSBBLEKeyDelay = setting["badUSBBLEKeyDelay"].as<int>();
    } else {
        count++;
        log_e("Fail");
    }

    if (!setting["badUSBBLEShowOutput"].isNull()) {
        badUSBBLEShowOutput = setting["badUSBBLEShowOutput"].as<bool>();
    } else {
        count++;
        log_e("Fail");
    }

    if (!setting["badUSBBLEHidType"].isNull()) {
        badUSBBLEHidType = setting["badUSBBLEHidType"].as<int>();
    } else {
        count++;
    }
    if (!setting["badUSBBLEVid"].isNull()) {
        badUSBBLEVid = (uint16_t)setting["badUSBBLEVid"].as<int>();
    } else {
        count++;
    }
    if (!setting["badUSBBLEPid"].isNull()) {
        badUSBBLEPid = (uint16_t)setting["badUSBBLEPid"].as<int>();
    } else {
        count++;
    }
    if (!setting["badUSBBLEManufacturer"].isNull()) {
        badUSBBLEManufacturer = setting["badUSBBLEManufacturer"].as<String>();
    } else {
        count++;
    }
    if (!setting["badUSBBLEProduct"].isNull()) {
        badUSBBLEProduct = setting["badUSBBLEProduct"].as<String>();
    } else {
        count++;
    }
    if (!setting["badUSBBLESerial"].isNull()) {
        badUSBBLESerial = setting["badUSBBLESerial"].as<String>();
    } else {
        count++;
    }
    if (!setting["badUSBBLEStringDelay"].isNull()) {
        badUSBBLEStringDelay = (uint16_t)setting["badUSBBLEStringDelay"].as<int>();
    } else {
        count++;
    }
    if (!setting["badUSBBLEPayloadDir"].isNull()) {
        badUSBBLEPayloadDir = setting["badUSBBLEPayloadDir"].as<String>();
    } else {
        count++;
    }
    if (!setting["badUSBBLEDefaultPayload"].isNull()) {
        badUSBBLEDefaultPayload = setting["badUSBBLEDefaultPayload"].as<String>();
    } else {
        count++;
    }
    if (!setting["badUSBBLECustomLayoutFile"].isNull()) {
        badUSBBLECustomLayoutFile = setting["badUSBBLECustomLayoutFile"].as<String>();
    } else {
        count++;
    }
    if (!setting["badUSBBLEApplePatch"].isNull()) {
        badUSBBLEApplePatch = setting["badUSBBLEApplePatch"].as<bool>();
    } else {
        count++;
    }
    if (!setting["rfWardriverFreq"].isNull()) {
        rfWardriverFreq = setting["rfWardriverFreq"].as<float>();
        if (rfWardriverFreq < 280.0f || rfWardriverFreq > 928.0f) rfWardriverFreq = 433.92f;
    } else {
        count++;
    }
    if (!setting["rfWardriverDedupeMs"].isNull()) {
        rfWardriverDedupeMs = setting["rfWardriverDedupeMs"].as<uint32_t>();
        if (rfWardriverDedupeMs > 600000) rfWardriverDedupeMs = 600000;
    } else if (!setting["rfWardriverDedupeSec"].isNull()) {
        // The old key was whole seconds. Migrated once here so a config written
        // before the move keeps its window, and there is never a seconds key and
        // a milliseconds key describing the same setting at the same time.
        uint32_t seconds = setting["rfWardriverDedupeSec"].as<uint32_t>();
        if (seconds > 600) seconds = 600;
        rfWardriverDedupeMs = seconds * 1000u;
    } else {
        count++;
    }
    if (!setting["rfWardriverMinPulses"].isNull()) {
        rfWardriverMinPulses = (uint8_t)setting["rfWardriverMinPulses"].as<int>();
    } else {
        count++;
    }
    if (!setting["rfWardriverMode"].isNull()) {
        // An index, so validate it like one: anything that is not a known mode
        // boots to Hop rather than leaving the capture loop no branch to take.
        int mode = setting["rfWardriverMode"].as<int>();
        if (mode < WR_MODE_HOP || mode > WR_MODE_WIDEBAND) mode = WR_MODE_HOP;
        rfWardriverMode = (uint8_t)mode;
    } else if (!setting["rfWardriverHop"].isNull()) {
        // Migration from the old boolean: on was the 400 ms band walk (Hop); off
        // was a parked narrow receiver, which is what Wideband now does with a
        // wider filter. The old key is not written back.
        rfWardriverMode = setting["rfWardriverHop"].as<bool>() ? WR_MODE_HOP : WR_MODE_WIDEBAND;
    } else {
        count++;
    }

 // Developer tunables: validate the whole set and fall back to the
    // per-entry default on a bad value, so a truncated or hand-edited config
    // cannot break boot. A config written before this object existed simply
    // keeps the defaults.
    if (!setting["tuning"].isNull()) {
        JsonObject tuning = setting["tuning"].as<JsonObject>();
        for (int i = 0; i < tuneCount(); i++) {
            tune_entry *e = (tune_entry *)tuneAt(i);
            if (e == nullptr || (e->flags & TUNE_BACKED)) continue;
            JsonVariant v = tuning[e->name];
            if (v.isNull() || !v.is<int>()) {
                tuneReset(e);
                continue;
            }
            int32_t value = v.as<int>();
            if (value < e->min || value > e->max) {
                tuneReset(e); // out of range: default, never a silent clamp here
                continue;
            }
            tuneSet(e, value, nullptr);
        }
    }

    if (!setting["disabledMenus"].isNull()) {
        disabledMenus.clear();
        JsonArray dm = setting["disabledMenus"].as<JsonArray>();
        for (JsonVariant e : dm) {
            String name = e.as<String>();
            // The main menu entry was renamed "JS Interpreter" -> "Apps"; carry
            // a previously hidden menu over to the new label so it does not
            // reappear. Internal identifiers keep the old name on purpose.
            if (name == "JS Interpreter") name = "Apps";
            disabledMenus.push_back(name);
        }
    } else {
        count++;
        log_e("Fail");
    }

    if (!setting["qrCodes"].isNull()) {
        qrCodes.clear();
        JsonArray qrArray = setting["qrCodes"].as<JsonArray>();
        for (JsonObject qrEntry : qrArray) {
            String menuName = qrEntry["menuName"].as<String>();
            String content = qrEntry["content"].as<String>();
            qrCodes.push_back({menuName, content});
        }
    } else {
        count++;
        log_e("Fail to load qrCodes");
    }

    validateConfig();
    if (count > 0) saveFile();

    log_i("Using config from file");
}

void BruceConfig::saveFile() {
    FS *fs = &LittleFS;
    JsonDocument jsonDoc = toJson();

    // Open file for writing
    File file = fs->open(filepath, FILE_WRITE);
    if (!file) {
        log_e("Failed to open config file");
        file.close();
        return;
    };

    // Serialize JSON to file. (Upstream also dumped the whole document to
    // Serial here; that floods the Developer Options console on every setting
    // change, including each row the new menus save, so it is gone.)
    if (serializeJsonPretty(jsonDoc, file) < 5) log_e("Failed to write config file");
    else log_i("config file written successfully");

    file.close();

    if (setupSdCard()) copyToFs(LittleFS, SD, filepath, false);
}

void BruceConfig::factoryReset() {
    FS *fs = &LittleFS;
    fs->rename(String(filepath), "/bak." + String(filepath).substring(1));
    if (setupSdCard()) SD.rename(String(filepath), "/bak." + String(filepath).substring(1));
    ESP.restart();
}

void BruceConfig::validateConfig() {
    validateDimmerValue();
    validateBrightValue();
    validateTmzValue();
    validateSoundEnabledValue();
    validateSoundVolumeValue();
    validateSoundThemeValue();
    validateWifiAtStartupValue();
    validateLanguageValue();
#ifdef HAS_RGB_LED
    validateLedBrightValue();
    validateLedColorValue();
    validateLedBlinkEnabledValue();
    validateLedEffectValue();
    validateLedEffectSpeedValue();
    validateLedEffectDirectionValue();
#endif
    validateMifareKeysItems();
    validateDevModeValue();
    validateUsbDebugValue();
    validateUsbDebugDevModeValue();
    validateUsbDebugBinaryValue();
    validateBatterySaverValue();
    validateChargeLimitValue();
    validateChargeOptimizeValue();
    // One switch, three keys: `usbDebug` is the source of truth and the two
    // legacy aliases follow it. A /bruce.conf written by an older build can
    // still carry devMode=1 with usbDebug=0 (the old hidden page) or a
    // half-applied pair, and that used to surface as two toggles disagreeing.
    usbDebugDevMode = usbDebug;
    devMode = usbDebug;
    validateColorInverted();
    validateBadUSBBLEKeyboardLayout();
    validateBadUSBBLEKeyDelay();
    validateBadUSBBLEHidType();
    validateBadUSBBLEStringDelay();
    validateEvilEndpointCreds();
    validateEvilEndpointSsid();
    validateEvilPasswordMode();
    validateEvilGatewayIp();
}

void BruceConfig::setUiColor(uint16_t primary, uint16_t *secondary, uint16_t *background) {
    BruceTheme::_setUiColor(primary, secondary, background);
    saveFile();
}

void BruceConfig::setDimmer(int value) {
    dimmerSet = value;
    validateDimmerValue();
    saveFile();
}

void BruceConfig::validateDimmerValue() {
    if (dimmerSet < 0) dimmerSet = 10;
    if (dimmerSet > 60) dimmerSet = 0;
}

void BruceConfig::setBright(uint8_t value) {
    bright = value;
    validateBrightValue();
    saveFile();
}

void BruceConfig::validateBrightValue() {
    if (bright > 100) bright = 100;
}

void BruceConfig::setAutomaticTimeUpdateViaNTP(bool value) {
    automaticTimeUpdateViaNTP = value;
    saveFile();
}

void BruceConfig::setTmz(float value) {
    tmz = value;
    validateTmzValue();
    saveFile();
}

void BruceConfig::validateTmzValue() {
    if (tmz < -12 || tmz > 14) tmz = 0;
}

void BruceConfig::setDST(bool value) {
    dst = value;
    saveFile();
}

void BruceConfig::setClock24Hr(bool value) {
    clock24hr = value;
    saveFile();
}

void BruceConfig::setSoundEnabled(int value) {
    soundEnabled = value;
    validateSoundEnabledValue();
    saveFile();
}

void BruceConfig::setSoundVolume(int value) {
    soundVolume = value;
    validateSoundVolumeValue();
    saveFile();
}

void BruceConfig::setSoundTheme(int value) {
    soundTheme = value;
    validateSoundThemeValue();
    saveFile();
}

void BruceConfig::validateSoundEnabledValue() {
    if (soundEnabled != 0 && soundEnabled != 1) soundEnabled = soundEnabled ? 1 : 0;
}

void BruceConfig::validateSoundVolumeValue() {
    // The settings page offers 10-100 %. A config from a card, a failed write
    // or a hand-edited file could hold 0 (silence that looks like a bug) or
    // 900 (a distorted generator), so clamp both ends here, not just the top.
    if (soundVolume < 10) soundVolume = 10;
    if (soundVolume > 100) soundVolume = 100;
}

void BruceConfig::validateSoundThemeValue() {
    // Unknown value -> CLASSIC, the behaviour that predates the key. The top
    // bound is SOUND_THEME_COUNT: leaving it at 3 silently folded the new
    // MOMENTUM theme back to CLASSIC every time it was picked.
    if (soundTheme < 0 || soundTheme >= SOUND_THEME_COUNT) soundTheme = 1;
}

void BruceConfig::setWifiAtStartup(int value) {
    wifiAtStartup = value;
    validateWifiAtStartupValue();
    saveFile();
}

void BruceConfig::setWifiHopPlan(int value) {
    wifiHopPlan = value;
    validateWifiHopPlanValue();
    saveFile();
}

void BruceConfig::validateWifiHopPlanValue() {
    if (wifiHopPlan < 0 || wifiHopPlan > 2) wifiHopPlan = 0;
}

void BruceConfig::setLanguage(int value) {
    language = value;
    validateLanguageValue();
    saveFile();
}

void BruceConfig::validateLanguageValue() {
    if (language < 0 || language >= LANG_COUNT) language = LANG_EN;
}

void BruceConfig::validateWifiAtStartupValue() {
    if (wifiAtStartup > 1) wifiAtStartup = 1;
}

#ifdef HAS_RGB_LED
void BruceConfig::setLedBright(int value) {
    ledBright = value;
    validateLedBrightValue();
    saveFile();
}

void BruceConfig::validateLedBrightValue() { ledBright = max(0, min(100, ledBright)); }

void BruceConfig::setLedColor(uint32_t value) {
    ledColor = value;
    validateLedColorValue();
    saveFile();
}

void BruceConfig::validateLedColorValue() {
    ledColor = max<uint32_t>(0, min<uint32_t>(0xFFFFFFFF, ledColor));
}

void BruceConfig::setLedBlinkEnabled(int value) {
    ledBlinkEnabled = value;
    validateLedBlinkEnabledValue();
    saveFile();
}

void BruceConfig::validateLedBlinkEnabledValue() {
    if (ledBlinkEnabled > 1) ledBlinkEnabled = 1;
}

void BruceConfig::setLedEffect(int value) {
    ledEffect = value;
    validateLedEffectValue();
    saveFile();
}

void BruceConfig::validateLedEffectValue() {
    if (ledEffect < 0 || ledEffect > 9) ledEffect = 0;
}

void BruceConfig::setLedEffectSpeed(int value) {
    ledEffectSpeed = value;
    validateLedEffectSpeedValue();
    saveFile();
}

void BruceConfig::validateLedEffectSpeedValue() {
#ifdef HAS_ENCODER_LED
    if (ledEffectSpeed > 11) ledEffectSpeed = 11;
#else
    if (ledEffectSpeed > 10) ledEffectSpeed = 10;
#endif
    if (ledEffectSpeed < 0) ledEffectSpeed = 1;
}

void BruceConfig::setLedEffectDirection(int value) {
    ledEffectDirection = value;
    validateLedEffectDirectionValue();
    saveFile();
}

void BruceConfig::validateLedEffectDirectionValue() {
    if (ledEffectDirection > 1 || ledEffectDirection == 0) ledEffectDirection = 1;
    if (ledEffectDirection < -1) ledEffectDirection = -1;
}
#endif

void BruceConfig::setWebUICreds(const String &usr, const String &pwd) {
    webUI.user = usr;
    webUI.pwd = pwd;
    saveFile();
}

void BruceConfig::setWifiApCreds(const String &ssid, const String &pwd) {
    wifiAp.ssid = ssid;
    wifiAp.pwd = pwd;
    saveFile();
}

void BruceConfig::setTerminalLog(bool value) {
    TerminalLog = value;
    saveFile();
}

void BruceConfig::addWifiCredential(const String &ssid, const String &pwd) {
    wifi[ssid] = pwd;
    saveFile();
}

String BruceConfig::getWifiPassword(const String &ssid) const {
    auto it = wifi.find(ssid);
    if (it != wifi.end()) return it->second;
    return "";
}

void BruceConfig::addEvilWifiName(String value) {
    evilWifiNames.insert(value);
    saveFile();
}

void BruceConfig::removeEvilWifiName(String value) {
    evilWifiNames.erase(value);
    saveFile();
}

void BruceConfig::setEvilEndpointCreds(String value) {
    evilPortalEndpoints.getCredsEndpoint = value;
    validateEvilEndpointCreds();
    saveFile();
}

void BruceConfig::validateEvilEndpointCreds() {
    if (evilPortalEndpoints.getCredsEndpoint == evilPortalEndpoints.setSsidEndpoint) {
        // on collision reset to defaults
        evilPortalEndpoints.getCredsEndpoint = "/creds";
    }
    if (evilPortalEndpoints.getCredsEndpoint[0] != '/') {
        evilPortalEndpoints.getCredsEndpoint = '/' + evilPortalEndpoints.getCredsEndpoint;
    }
}

void BruceConfig::setEvilEndpointSsid(String value) {
    evilPortalEndpoints.setSsidEndpoint = value;
    validateEvilEndpointCreds();
    saveFile();
}

void BruceConfig::validateEvilEndpointSsid() {
    if (evilPortalEndpoints.getCredsEndpoint == evilPortalEndpoints.setSsidEndpoint) {
        // on collision reset to defaults
        evilPortalEndpoints.setSsidEndpoint = "/ssid";
    }
    if (evilPortalEndpoints.setSsidEndpoint[0] != '/') {
        evilPortalEndpoints.setSsidEndpoint = '/' + evilPortalEndpoints.setSsidEndpoint;
    }
}

void BruceConfig::setEvilAllowEndpointDisplay(bool value) {
    evilPortalEndpoints.showEndpoints = value;
    saveFile();
}

void BruceConfig::setEvilAllowGetCreds(bool value) {
    evilPortalEndpoints.allowGetCreds = value;
    saveFile();
}

void BruceConfig::setEvilAllowSetSsid(bool value) {
    evilPortalEndpoints.allowSetSsid = value;
    saveFile();
}

void BruceConfig::setEvilPasswordMode(EvilPortalPasswordMode value) {
    evilPortalPasswordMode = value;
    saveFile();
}

void BruceConfig::validateEvilPasswordMode() {
    if (evilPortalPasswordMode < 0 || evilPortalPasswordMode > 2) evilPortalPasswordMode = FULL_PASSWORD;
}

void BruceConfig::setEvilGatewayIp(String value) {
    evilPortalGatewayIp = value;
    validateEvilGatewayIp();
    saveFile();
}

void BruceConfig::validateEvilGatewayIp() {
    IPAddress gatewayIp;
    if (!gatewayIp.fromString(evilPortalGatewayIp)) evilPortalGatewayIp = "172.0.0.1";
}

void BruceConfig::setStartupApp(String value) {
    startupApp = value;
    saveFile();
}

void BruceConfig::setStartupAppJSInterpreterFile(String value) {
    startupAppJSInterpreterFile = value;
    saveFile();
}

void BruceConfig::setWigleBasicToken(String value) {
    wigleBasicToken = value;
    saveFile();
}

void BruceConfig::setWdgwarsApiKey(String value) {
    wdgwarsApiKey = value;
    saveFile();
}

void BruceConfig::setDevMode(int value) {
    // Kept as a compatibility alias: "devMode" was the hidden flag the Config
    // menu used to reveal its own Dev Mode page. That page is gone - the one
    // developer switch now lives in Config > System Config > Developer Options -
    // so setting this flag arms the same thing the visible toggle does.
    devMode = value;
    validateDevModeValue();
    setUsbDebug(devMode);
    setUsbDebugDevMode(devMode);
}

void BruceConfig::validateDevModeValue() {
    if (devMode > 1) devMode = 1;
}

void BruceConfig::setUsbDebug(int value) {
    usbDebug = value;
    validateUsbDebugValue();
    saveFile();
    // Apply the switch immediately: enabling resizes the USB-CDC RX queue (the
    // framed protocol needs a whole frame to fit), disabling releases every
    // resource the mode allocated, so the device does not carry debug overhead
    // until the next reboot.
    UsbDebug::applyEnabled(usbDebug != 0);
 // the overlay is allocated exactly while Developer Mode is
    // on. One choke point, so the console verb, `settings usbDebug` and the UI
    // toggle cannot disagree. Turning it off reverts first, then frees.
    if (usbDebug)
        vndPatchInit();
    else
        vndPatchShutdown();
}

void BruceConfig::validateUsbDebugValue() {
    if (usbDebug > 1) usbDebug = 1;
    if (usbDebug < 0) usbDebug = 0;
}

void BruceConfig::setUsbDebugDevMode(int value) {
    usbDebugDevMode = value;
    validateUsbDebugDevModeValue();
    saveFile();
}

void BruceConfig::validateUsbDebugDevModeValue() {
    if (usbDebugDevMode > 1) usbDebugDevMode = 1;
    if (usbDebugDevMode < 0) usbDebugDevMode = 0;
}

void BruceConfig::setUsbDebugBinary(int value) {
    usbDebugBinary = value;
    validateUsbDebugBinaryValue();
    saveFile();
}

void BruceConfig::validateUsbDebugBinaryValue() {
    if (usbDebugBinary > 1) usbDebugBinary = 1;
    if (usbDebugBinary < 0) usbDebugBinary = 0;
}

void BruceConfig::setJamNoTimeout(int value) {
    jamNoTimeout = value;
    validateJamNoTimeoutValue();
    saveFile();
}

void BruceConfig::validateJamNoTimeoutValue() {
    if (jamNoTimeout > 1) jamNoTimeout = 1;
    if (jamNoTimeout < 0) jamNoTimeout = 0;
}

void BruceConfig::setBatterySaver(int value) {
    batterySaver = value;
    validateBatterySaverValue();
    saveFile();
    // Apply immediately: the saver changes the CPU clock and the backlight cap,
    // so leaving it to the next boot would make the toggle look dead.
    applyBatterySaver();
}

void BruceConfig::validateBatterySaverValue() {
    if (batterySaver > 1) batterySaver = 1;
    if (batterySaver < 0) batterySaver = 0;
}

void BruceConfig::setChargeLimit(int value) {
    chargeLimit = value;
    validateChargeLimitValue();
    saveFile();
    // Push the new target voltage to the charger now (no-op on boards without
    // a programmable one - setChargeLimitPercent() reports that).
    applyChargeLimit();
}

void BruceConfig::validateChargeLimitValue() {
    if (chargeLimit < 0) chargeLimit = 0;
    if (chargeLimit > 3) chargeLimit = 3;
}

void BruceConfig::setChargeOptimize(int value) {
    chargeOptimize = value;
    validateChargeOptimizeValue();
    saveFile();
    // chargeLimitTick() reads this flag every two seconds: switching it off
    // resumes a charge the guard paused, switching it on lets the next hot
    // reading pause it. Nothing else has to be re-applied here.
}

void BruceConfig::validateChargeOptimizeValue() {
    if (chargeOptimize > 1) chargeOptimize = 1;
    if (chargeOptimize < 0) chargeOptimize = 0;
}

void BruceConfig::setBackHoldAction(int value) {
    backHoldAction = value;
    validateBackHoldActionValue();
    saveFile();
}

void BruceConfig::validateBackHoldActionValue() {
    if (backHoldAction > 1) backHoldAction = 1;
    if (backHoldAction < 0) backHoldAction = 0;
}

void BruceConfig::setColorInverted(int value) {
    colorInverted = value;
    validateColorInverted();
    saveFile();
}

void BruceConfig::validateColorInverted() {
    if (colorInverted > 1) colorInverted = 1;
}


void BruceConfig::setBadUSBBLEKeyboardLayout(int value) {
    badUSBBLEKeyboardLayout = value;
    validateBadUSBBLEKeyboardLayout();
    saveFile();
}

void BruceConfig::validateBadUSBBLEKeyboardLayout() {
    // 0..14 are on-flash layouts, 15 is the user supplied custom layout.
    if (badUSBBLEKeyboardLayout < 0 || badUSBBLEKeyboardLayout > 15) badUSBBLEKeyboardLayout = 0;
}

void BruceConfig::setBadUSBBLEKeyDelay(uint16_t value) {
    badUSBBLEKeyDelay = value;
    validateBadUSBBLEKeyDelay();
    saveFile();
}

void BruceConfig::validateBadUSBBLEKeyDelay() {
    if (badUSBBLEKeyDelay < 0) badUSBBLEKeyDelay = 0;
    if (badUSBBLEKeyDelay > 500) badUSBBLEKeyDelay = 500;
}

void BruceConfig::setBadUSBBLEShowOutput(bool value) {
    badUSBBLEShowOutput = value;
    saveFile();
}

void BruceConfig::setBadUSBBLEHidType(int value) {
    badUSBBLEHidType = value;
    validateBadUSBBLEHidType();
    saveFile();
}

void BruceConfig::validateBadUSBBLEHidType() {
    if (badUSBBLEHidType < 0) badUSBBLEHidType = 0;
    if (badUSBBLEHidType > 2) badUSBBLEHidType = 2;
}

void BruceConfig::setBadUSBBLEVid(uint16_t value) {
    badUSBBLEVid = value;
    saveFile();
}

void BruceConfig::setBadUSBBLEPid(uint16_t value) {
    badUSBBLEPid = value;
    saveFile();
}

void BruceConfig::setBadUSBBLEManufacturer(const String &value) {
    badUSBBLEManufacturer = value;
    saveFile();
}

void BruceConfig::setBadUSBBLEProduct(const String &value) {
    badUSBBLEProduct = value;
    saveFile();
}

void BruceConfig::setBadUSBBLESerial(const String &value) {
    badUSBBLESerial = value;
    saveFile();
}

void BruceConfig::setBadUSBBLEStringDelay(uint16_t value) {
    badUSBBLEStringDelay = value;
    validateBadUSBBLEStringDelay();
    saveFile();
}

void BruceConfig::validateBadUSBBLEStringDelay() {
    if (badUSBBLEStringDelay > 500) badUSBBLEStringDelay = 500;
}

void BruceConfig::setBadUSBBLEPayloadDir(const String &value) {
    badUSBBLEPayloadDir = value;
    saveFile();
}

void BruceConfig::setBadUSBBLEDefaultPayload(const String &value) {
    badUSBBLEDefaultPayload = value;
    saveFile();
}

void BruceConfig::setBadUSBBLECustomLayoutFile(const String &value) {
    badUSBBLECustomLayoutFile = value;
    saveFile();
}

void BruceConfig::setBadUSBBLEApplePatch(bool value) {
    badUSBBLEApplePatch = value;
    saveFile();
}

void BruceConfig::setWardriverFreq(float value) {
    if (value < 280.0f || value > 928.0f) value = 433.92f;
    rfWardriverFreq = value;
    saveFile();
}

void BruceConfig::setWardriverDedupeMs(uint32_t value) {
    if (value > 600000) value = 600000;
    rfWardriverDedupeMs = value;
    saveFile();
}

void BruceConfig::setWardriverMinPulses(uint8_t value) {
    if (value < 4) value = 4;
    if (value > 64) value = 64;
    rfWardriverMinPulses = value;
    saveFile();
}

void BruceConfig::setWardriverMode(uint8_t value) {
    // A mode is a choice, not a magnitude: refuse an unknown index instead of
    // clamping it onto a neighbour that the caller never asked for.
    if (value > WR_MODE_WIDEBAND) value = WR_MODE_HOP;
    rfWardriverMode = value;
    saveFile();
}
void BruceConfig::ensureMifareKeysLoaded() {
    if (!_mifareKeysLoaded) {
        MifareKeysManager::ensureLoaded(mifareKeys);
        _mifareKeysLoaded = true;
    }
}

void BruceConfig::addMifareKey(String value) {
    ensureMifareKeysLoaded();
    MifareKeysManager::addKey(mifareKeys, value);
}

void BruceConfig::validateMifareKeysItems() {
    if (_mifareKeysLoaded) MifareKeysManager::validateKeys(mifareKeys);
}

void BruceConfig::addDisabledMenu(String value) {
    if (std::find(disabledMenus.begin(), disabledMenus.end(), value) != disabledMenus.end()) return;
    disabledMenus.push_back(value);
    saveFile();
}

void BruceConfig::removeDisabledMenu(String value) {
    auto it = std::find(disabledMenus.begin(), disabledMenus.end(), value);
    if (it == disabledMenus.end()) return;
    disabledMenus.erase(it);
    saveFile();
}

void BruceConfig::addQrCodeEntry(const String &menuName, const String &content) {
    qrCodes.push_back({menuName, content});
    saveFile();
}

void BruceConfig::removeQrCodeEntry(const String &menuName) {
    size_t writeIndex = 0;

    for (size_t readIndex = 0; readIndex < qrCodes.size(); ++readIndex) {
        const QrCodeEntry &entry = qrCodes[readIndex];

        if (entry.menuName != menuName) {
            if (writeIndex != readIndex) { qrCodes[writeIndex] = std::move(qrCodes[readIndex]); }
            ++writeIndex;
        }
    }

    if (writeIndex < qrCodes.size()) { qrCodes.erase(qrCodes.begin() + writeIndex, qrCodes.end()); }

    saveFile();
}

// WebUI sessions are runtime state: a login is valid while the board is up, and
// a fresh login makes a new one. They used to call saveFile() here, and these
// run inside the async web task - saveFile() mounts the SD card and copies the
// whole config onto it, which pinned that task for the length of an SD write.
// Measured on the board: `/login` (302) is answered, then every request times
// out for a minute or more (`/index.js` 8600 B never arrives, `/` 000) while the
// board still pings - the page could not load its own CSS/JS after signing in.
void BruceConfig::addWebUISession(const String &token) {
    webUISessions.push_back(token);
    // Limit to maximum 5 sessions - remove oldest (first element) if exceeded
    if (webUISessions.size() > 5) { webUISessions.erase(webUISessions.begin()); }
}

void BruceConfig::removeWebUISession(const String &token) {
    for (auto it = webUISessions.begin(); it != webUISessions.end(); ++it) {
        if (*it == token) {
            webUISessions.erase(it);
            break;
        }
    }
}

bool BruceConfig::isValidWebUISession(const String &token) {
    auto it = std::find(webUISessions.begin(), webUISessions.end(), token);

    if (it == webUISessions.end()) {
        return false; // Token not found
    }

    // Check if token is already at the end (most recent position)
    if (it == webUISessions.end() - 1) {
        return true; // Already most recent, no changes needed
    }

    // Move token to end (no saveFile here either: this runs on every request
    // that carries an older token, and a flash+SD write per request is what
    // made the authenticated page unusable).
    webUISessions.erase(it);
    webUISessions.push_back(token);

    // Limit to maximum 10 sessions
    if (webUISessions.size() > 10) { webUISessions.erase(webUISessions.begin()); }

    return true;
}
