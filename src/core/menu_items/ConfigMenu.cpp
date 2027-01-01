#include "ConfigMenu.h"
#include "../mykeyboard.h"
#include "core/backup.h"
#include "core/i18n.h"
#include "core/dev/tunables.h" // Developer Options > Tunables
#include "core/display.h"
#include "core/dual_boot.h"
#include "core/usb_debug/usbdebug.h"
#include "core/i2c_finder.h"
#include "core/main_menu.h"
#include "core/settings.h"
#include "core/sound_theme.h"
#include "core/utils.h"
#include "core/wifi/wifi_common.h"
#include "modules/others/audio.h"
#include <WiFi.h>
#ifdef HAS_RGB_LED
#include "core/led_control.h"
#endif

/*********************************************************************
**  Function: optionsMenu
**  Main Config menu entry point
**********************************************************************/
void ConfigMenu::optionsMenu() {
    returnToMenu = false;
    int last = 0; // keep the cursor on the row that was just used
    while (true) {
        // Check if we need to exit to Main Menu (e.g., DevMode disabled)
        if (returnToMenu) {
            returnToMenu = false; // Reset flag
            return;
        }

        std::vector<Option> localOptions = {
            {"Display & UI",  [this]() { displayUIMenu(); }},
#ifdef HAS_RGB_LED
            {"LED Config",    [this]() { ledMenu(); }      },
#endif
#if !defined(LITE_VERSION) && (defined(BUZZ_PIN) || defined(HAS_NS4168_SPKR))
            {"Audio Config",  [this]() { audioMenu(); }    },
#endif
            {"System Config", [this]() { systemMenu(); }   },
#if !defined(LITE_VERSION)
            // Top-level on purpose: HID Settings (keyboard layout + BadUSB
            // identity) is a first-class setting, not something buried three
            // menus down under System Config > Advanced. The separate entry in
            // Others > BadUSB & HID is untouched.
            {"HID Settings",  [this]() { setBadUSBBLEMenu(); }},
#endif
            // One page for everything electrical. The charging rows come
            // first (they are what a long debug session changes), then the
            // savers and the hold gesture, then the rows that end the session.
            {"Power & Battery", [this]() { powerBatteryMenu(); }},
        };

#if !defined(LITE_VERSION)
        if (!appStoreInstalled()) {
            localOptions.push_back({"Install App Store", []() { installAppStoreJS(); }});
        }
#endif

        // One page for both: the update row first, then the backup rows. Sits
        // above About so it is one press from Config.
        localOptions.push_back({"Backup & Update", []() { backupUpdateMenu(); }});
        // Switch between the two OTA application slots (app0 / app1).
        localOptions.push_back({"Dual Boot", []() { dualBootMenu(); }});
        localOptions.push_back({"About", showDeviceInfo});
        localOptions.push_back({"Main Menu", []() {}});

        int selected = loopOptions(localOptions, MENU_TYPE_SUBMENU, "Config", last);

        // Exit to Main Menu only if user pressed Back
        if (selected == -1 || selected == (int)localOptions.size() - 1) { return; }
        last = selected;
        // Otherwise rebuild Config menu after submenu returns
    }
}

/*********************************************************************
**  Function: displayUIMenu
**  Display & UI configuration submenu with auto-rebuild
**********************************************************************/
void ConfigMenu::displayUIMenu() {
    int last = 0; // keep the cursor on the row that was just used
    while (true) {
        std::vector<Option> localOptions = {
            {"Brightness",  [this]() { setBrightnessMenu(); }               },
            {"Dim Time",    [this]() { setDimmerTimeMenu(); }               },
            {"Orientation", [this]() { lambdaHelper(gsetRotation, true)(); }},
            {"UI Color",    [this]() { setUIColor(); }                      },
            {"UI Theme",    [this]() { setTheme(); }                        },
            {"Back",        []() {}                                         },
        };

        int selected = loopOptions(localOptions, MENU_TYPE_SUBMENU, "Display & UI", last);

        // Exit only if user pressed Back or ESC
        if (selected == -1 || selected == (int)localOptions.size() - 1) { return; }
        last = selected;
        // Otherwise loop continues and menu rebuilds
    }
}

/*********************************************************************
**  Function: ledMenu
**  LED configuration submenu with auto-rebuild for toggles
**********************************************************************/
#ifdef HAS_RGB_LED
void ConfigMenu::ledMenu() {
    int last = 0; // keep the cursor on the row that was just used
    while (true) {
        std::vector<Option> localOptions = {
            {"LED Color",
             [this]() {
                 beginLed();
                 setLedColorConfig();
             }                                                                            },
            {"LED Effect",
             [this]() {
                 beginLed();
                 setLedEffectConfig();
             }                                                                            },
            {"LED Brightness",
             [this]() {
                 beginLed();
                 setLedBrightnessConfig();
             }                                                                            },
            {String("LED Blink: ") + (bruceConfig.ledBlinkEnabled ? "ON" : "OFF"),
             [this]() {
                 // Toggle LED blink setting
                 bruceConfig.ledBlinkEnabled = !bruceConfig.ledBlinkEnabled;
                 bruceConfig.saveFile();
             }                                                                            },
            {"Back",                                                               []() {}},
        };

        int selected = loopOptions(localOptions, MENU_TYPE_SUBMENU, "LED Config", last);

        // Exit only if user pressed Back or ESC
        if (selected == -1 || selected == (int)localOptions.size() - 1) { return; }
        last = selected;
        // Menu rebuilds to update toggle label
    }
}
#endif
/*********************************************************************
**  Function: audioMenu
**  Audio configuration submenu with auto-rebuild for toggles
**********************************************************************/
void ConfigMenu::audioMenu() {
    int last = 0; // keep the cursor on the row that was just used
    while (true) {
        std::vector<Option> localOptions = {
#if !defined(LITE_VERSION)
#if defined(BUZZ_PIN) || defined(HAS_NS4168_SPKR)

            {String("Sound: ") + (bruceConfig.soundEnabled ? "ON" : "OFF"),
                                                             [this]() {
                 // Toggle sound setting
                 bruceConfig.soundEnabled = !bruceConfig.soundEnabled;
                 bruceConfig.saveFile();
             }                                                                                                                                            },
#if defined(HAS_NS4168_SPKR)
            {"Sound Volume",                                                [this]() { setSoundVolume(); }},
#endif  // HAS_NS4168_SPKR
            // Sits under the volume, and carries no volume of its own: it picks
            // which notes play, loudness stays the single row above.
            {String("Sound Theme: ") + soundThemeName(bruceConfig.soundTheme),
                                                             [this]() {
                 int next = (bruceConfig.soundTheme + 1) % SOUND_THEME_COUNT;
                 bruceConfig.setSoundTheme(next);
                 // Preview the choice, except OFF which is meant to be silent.
                 if (next != SOUND_THEME_OFF) soundPlay(CUE_SELECT);
             }},
#endif // HAS_NS4168_SPKR
#endif // LITE_VERSION
            {"Back",                                                        []() {}                       },
        };

        int selected = loopOptions(localOptions, MENU_TYPE_SUBMENU, "Audio Config", last);

        // Exit only if user pressed Back or ESC
        if (selected == -1 || selected == (int)localOptions.size() - 1) { return; }
        last = selected;
        // Menu rebuilds to update toggle label
    }
}

/*********************************************************************
**  Function: systemMenu
**  System configuration submenu with auto-rebuild for toggles
**********************************************************************/
void ConfigMenu::systemMenu() {
    int last = 0; // keep the cursor on the row that was just used
    while (true) {
        std::vector<Option> localOptions = {
            {String("InstaBoot: ") + (bruceConfig.instantBoot ? "ON" : "OFF"),
             [this]() {
                 // Toggle InstaBoot setting
                 bruceConfig.instantBoot = !bruceConfig.instantBoot;
                 bruceConfig.saveFile();
             }                                                                                                           },
            {String("WiFi Startup: ") + (bruceConfig.wifiAtStartup ? "ON" : "OFF"),
             [this]() {
                 // Toggle WiFi at startup setting
                 bruceConfig.wifiAtStartup = !bruceConfig.wifiAtStartup;
                 bruceConfig.saveFile();
             }                                                                                                           },
 // which channels the airspace page sweeps. A preset, not a
            // list, so it can never describe an empty or illegal hop plan.
            {String("WiFi Hop Plan: ") +
                 (bruceConfig.wifiHopPlan == 1 ? "1,6,11" : (bruceConfig.wifiHopPlan == 2 ? "1-13" : "1-11")),
             [this]() { bruceConfig.setWifiHopPlan((bruceConfig.wifiHopPlan + 1) % 3); }               },
            {"Startup App",                                                         [this]() { setStartupApp(); }        },
            {"Hide/Show Apps",                                                      [this]() { mainMenu.hideAppsMenu(); }},
            {"Clock",                                                               [this]() { setClock(); }             },
            {String("Keyboard Language: ") + bruceConfig.keyboardLang,              [this]() { setKeyboardLanguage(); }  },
            // Firmware language: the row and every menu label it redraws come
            // from the i18n table, and the choice is saved in bruce.conf.
            {String("Language: ") + languageName(bruceConfig.language),             [this]() { setLanguage(); }          },
            {"Developer Options",                                                       [this]() { usbDebugMenu(); }        },
            {"Advanced",                                                            [this]() { advancedMenu(); }         },
            {"Back",                                                                []() {}                              },
        };

        int selected = loopOptions(localOptions, MENU_TYPE_SUBMENU, "System Config", last);

        // Exit only if user pressed Back or ESC
        if (selected == -1 || selected == (int)localOptions.size() - 1) { return; }
        last = selected;
        // Menu rebuilds to update toggle labels
    }
}

/*********************************************************************
**  Function: setLanguage
**  Firmware language picker. The menu rebuilds after a pick, so every label
**  on the page switches in place - no reboot and no re-entering Config.
**********************************************************************/
void ConfigMenu::setLanguage() {
    int last = bruceConfig.language;
    while (true) {
        std::vector<Option> langs;
        for (int i = 0; i < languageCount(); i++) {
            langs.push_back({languageName(i), [i]() { bruceConfig.setLanguage(i); }});
        }
        langs.push_back({"Back", []() {}});
        int selected = loopOptions(langs, MENU_TYPE_SUBMENU, "Language", last);
        if (selected < 0 || selected >= languageCount()) return;
        last = selected;
        returnToMenu = false; // the console sets this on every command; stay here
    }
}

/*********************************************************************
**  Function: advancedMenu
**  Advanced settings submenu (nested under System Config)
**********************************************************************/
void ConfigMenu::advancedMenu() {
    int last = 0; // keep the cursor on the row that was just used
    while (true) {
        std::vector<Option> localOptions = {
            {"Set Device pins", [this]() { pinsMenu(); }           },
#if !defined(LITE_VERSION)
            {"Toggle BLE API",  [this]() { enableBLEAPI(); }       },
#endif
            {"BLE name",
             [this]() {
                 String name = keyboard(bruceConfigPins.bleName, 30, "BLE device name");
                 if (name.length() > 0 && name != "\x1B") bruceConfigPins.setBleName(name);
             }                                                     },
            {"Network Creds",   [this]() { setNetworkCredsMenu(); }},
            {"Factory Reset",
             []() {
                 // Confirmation dialog for destructive action
                 drawMainBorder(true);
                 int8_t choice = displayMessage(
                     "Are you sure you want\nto Factory Reset?\nAll data will be lost!",
                     "No",
                     nullptr,
                     "Yes",
                     TFT_RED
                 );

                 if (choice == 1) {
                     // User confirmed - perform factory reset
                     bruceConfigPins.factoryReset();
                     bruceConfig.factoryReset(); // Restarts ESP
                 }
                 // If cancelled, loop continues and menu rebuilds
             }                                                     },
            {"Back",            []() {}                            },
        };

        int selected = loopOptions(localOptions, MENU_TYPE_SUBMENU, "Advanced", last);

        // Exit to System Config menu
        if (selected == -1 || selected == (int)localOptions.size() - 1) { return; }
        last = selected;
        // Menu rebuilds after each action
    }
}
/*********************************************************************
**  Function: powerBatteryMenu
**  Power & Battery - the old "Battery" and "Power" pages in one list, in
**  the order a session uses them:
**    1. Charging Limit, Charging Optimization - the charging rows, which
**       are what gets changed before a long debugging session;
**    2. Battery Saver, Back Hold Act - the two persisted preferences;
**    3. Sleep, Deep Sleep, Restart, Power Off - the actions, least
**       destructive first, with Power Off still asking for confirmation.
**  Every row is persisted in bruce.conf and takes effect immediately.
**********************************************************************/
void ConfigMenu::powerBatteryMenu() {
    int last = 0; // keep the cursor on the row that was just used
    while (true) {
        std::vector<Option> localOptions = {
            {String("Charging Limit: ") + String(chargeLimitPercent()) + "%",
             [this]() { setChargeLimitMenu(); }                                                    },
            // Pauses charging when the board gets hot and resumes when it has
            // cooled: the battery sits against the ESP, so the die temperature
            // is the only temperature this board can actually measure.
            {String("Charging Optimization: ") + (bruceConfig.chargeOptimize ? "ON" : "OFF"),
             [this]() { bruceConfig.setChargeOptimize(bruceConfig.chargeOptimize ? 0 : 1); }      },
            {String("Battery Saver: ") + (bruceConfig.batterySaver ? "ON" : "OFF"),
             [this]() { bruceConfig.setBatterySaver(bruceConfig.batterySaver ? 0 : 1); }           },
            // What holding BACK on the main menu does on boards that own the
            // gesture (T-Embed): the stock deep sleep, or a full power off so
            // the device can be switched off with one button.
            {String("Back Hold Act: ") + (bruceConfig.backHoldAction ? "Power Off" : "Sleep"),
             [this]() { bruceConfig.setBackHoldAction(bruceConfig.backHoldAction ? 0 : 1); }       },
            {"Sleep",      setSleepMode           },
            {"Deep Sleep", goToDeepSleep          },
            {"Restart",    []() { ESP.restart(); }},
            {"Power Off",
             []() {
                 // Confirmation dialog for power off
                 drawMainBorder(true);
                 int8_t choice = displayMessage("Power Off Device?", "No", nullptr, "Yes", TFT_RED);

                 if (choice == 1) { powerOff(); }
             }                                    },
            {"Back",       []() {}}
        };

        int selected = loopOptions(localOptions, MENU_TYPE_SUBMENU, "Power & Battery", last);

        // Exit to Config menu
        if (selected == -1 || selected == (int)localOptions.size() - 1) { return; }
        last = selected;
        // Menu rebuilds so the toggle/value labels stay accurate
    }
}

/*********************************************************************
**  Function: usbDebugMenu
**  Developer Options page (the renamed USB Debugging mode): the master
**  toggle plus developer mode, the serial protocol choice and the
**  live-update / hot-reload entry points.
**********************************************************************/
/*********************************************************************
**  Developer Mode - ONE switch for everything that used to be spread over
**  three places (Config > Dev Mode, "USB Debugging" and "Developer Mode").
**
**  On:  the developer console verbs, log hook and framed protocol are armed
**       (bruceConfig.usbDebug) AND the speed-over-stability profile is on
**       (bruceConfig.usbDebugDevMode).
**  Off: both are cleared and UsbDebug::releaseResources() gives the queues and
**       watches back.
**
**  The old Config > Dev Mode menu (Serial use USB / Serial use UART /
**  Disable DevMode) is gone; its two serial rows live here, after the toggle,
**  so there is exactly one developer-mode switch in the UI.
**********************************************************************/
void ConfigMenu::usbDebugMenu() {
    int last = 0; // keep the cursor on the row that was just used
    while (true) {
        std::vector<Option> localOptions = {
            {String("Developer Mode: ") + (bruceConfig.usbDebug ? "ON" : "OFF"),
             [this]() {
                 bool on = !bruceConfig.usbDebug;
                 // Keep both persisted keys in lock-step: `usbdebug status`, the
                 // console verb set and the old `developer mode` sub-toggle all
                 // read one of them, and splitting them is what created the
                 // "two toggles for one thing" the user was seeing.
                 bruceConfig.setUsbDebug(on ? 1 : 0);
                 bruceConfig.setUsbDebugDevMode(on ? 1 : 0);
                 if (on) {
                     UsbDebug::begin();
                     UsbDebug::applyDevMode(true);
                 } else {
                     UsbDebug::applyDevMode(false);
                 }
             }                                                    },
            {"Serial: USB",
             [this]() {
                 switchToUSBSerial();
                 displayInfo("Console moved to USB", true);
             }                                                    },
            {"Serial: UART",
             [this]() {
                 switchToUARTSerial();
                 displayInfo("Console moved to UART", true);
             }                                                    },
            {String("Protocol: ") + (UsbDebug::binaryMode() ? "BINARY" : "TEXT"),
             [this]() { UsbDebug::setBinaryMode(!UsbDebug::binaryMode()); }},
            {String("Remove Jam Timeout: ") + (bruceConfig.safetyTimeout == 0 ? "ON" : "OFF"),
             [this]() { bruceConfig.setSafetyTimeout(bruceConfig.safetyTimeout == 0 ? 30000 : 0); }},
            {"Live Update: config",
             [this]() { displayInfo(UsbDebug::liveUpdate("config")); }},
            {"Live Update: assets",
             [this]() { displayInfo(UsbDebug::liveUpdate("assets")); }},
            // No hot-reload row: the watch list arms itself when developer mode
            // comes on (applyDevMode) and every script `load()`s itself into it.
            {"Show Log Ring",
             [this]() {
                 UsbDebug::printErrors(false);
                 displayInfo("Log ring dumped to USB serial");
             }                                                    },
            // The same entries `tune list` prints: one table, two front ends.
            {"Tunables", [this]() { tunablesMenu(); }},
            {"Back",                                               []() {}},
        };

        int selected = loopOptions(localOptions, MENU_TYPE_SUBMENU, "Developer Options", last);

        // Exit to System Config menu
        if (selected == -1 || selected == (int)localOptions.size() - 1) { return; }
        last = selected;
        // Menu rebuilds so the toggle labels stay accurate
    }
}

/*********************************************************************
**  Function: tunablesMenu
**  Developer Options > Tunables: the encoder mirror
**  of `tune list`. A value is clamped into its entry's range by
**  tuneSet(); nothing is written to bruce.conf until Save.
**********************************************************************/
void ConfigMenu::tunablesMenu() {
    int last = 0; // keep the cursor on the row that was just used
    while (true) {
        std::vector<Option> localOptions;
        for (int i = 0; i < tuneCount(); i++) {
            const tune_entry *e = tuneAt(i);
            if (e == nullptr) continue;
            // "(stored)" is an entry with no consumer yet - it says so here too,
            // instead of looking like a value that changes behaviour.
            String label = String(e->name) + ": " + String(tuneGet(e));
            if (e->flags & TUNE_PENDING) label += " (stored)";
            localOptions.push_back({label, [e]() {
                                       String v = num_keyboard(String(tuneGet(e)), 7, String(e->name));
                                       if (v.length() == 0) return; // BACK aborts, nothing else
                                       bool clamped = false;
                                       int32_t requested = v.toInt();
                                       int32_t applied = tuneSet((tune_entry *)e, requested, &clamped);
                                       if (clamped) {
                                           displayInfo(
                                               String(e->name) + " = " + String(applied) + " (clamped)", true
                                           );
                                       }
                                   }});
        }
        localOptions.push_back({"Save to bruce.conf", [this]() {
                                    bruceConfig.saveFile();
                                    displayInfo("Tuning saved", true);
                                }});
        localOptions.push_back({"Reset all", [this]() {
                                    tuneResetAll();
                                    displayInfo("Tuning reset to defaults", true);
                                }});
        localOptions.push_back({"Back", []() {}});

        int selected = loopOptions(localOptions, MENU_TYPE_SUBMENU, "Tunables", last);

        if (selected == -1 || selected == (int)localOptions.size() - 1) { return; }
        last = selected;
        // Menu rebuilds so the labels show the value that was just set
    }
}

/*********************************************************************
**  Function: pinsMenu
**  Developer mode menu for advanced hardware configuration
**********************************************************************/
void ConfigMenu::pinsMenu() {
    int last = 0; // keep the cursor on the row that was just used
    while (true) {
        std::vector<Option> localOptions = {
            {"I2C Finder",     [this]() { find_i2c_addresses(); }                      },
            {"CC1101 Pins",    [this]() { setSPIPinsMenu(bruceConfigPins.CC1101_bus); }},
            {"NRF24  Pins",    [this]() { setSPIPinsMenu(bruceConfigPins.NRF24_bus); } },
#if !defined(LITE_VERSION)
            {"LoRa Pins",      [this]() { setSPIPinsMenu(bruceConfigPins.LoRa_bus); }  },
            {"ST25R3916 Pins", [this]() { setSPIPinsMenu(bruceConfigPins.ST25R_bus); } },
            {"W5500 Pins",     [this]() { setSPIPinsMenu(bruceConfigPins.W5500_bus); } },
#endif
            {"SDCard Pins",    [this]() { setSPIPinsMenu(bruceConfigPins.SDCARD_bus); }},
            {"I2C Pins",       [this]() { setI2CPinsMenu(bruceConfigPins.i2c_bus); }   },
            {"UART Pins",      [this]() { setUARTPinsMenu(bruceConfigPins.uart_bus); } },
            {"GPS Pins",       [this]() { setUARTPinsMenu(bruceConfigPins.gps_bus); }  },
 //{"Serial use USB", [this]() { switchToUSBSerial(); } },
 //{"Serial use UART", [this]() { switchToUARTSerial(); } },
            {"Back",           []() {}                                                 },
        };

        int selected = loopOptions(localOptions, MENU_TYPE_SUBMENU, "Pins Setup", last);

        // Exit to Config menu on Back or ESC
        if (selected == -1 || selected == (int)localOptions.size() - 1) { return; }
        last = selected;
        // Menu rebuilds after each action
    }
}

/*********************************************************************
**  Function: switchToUSBSerial
**  Switch serial output to USB Serial
**********************************************************************/
void ConfigMenu::switchToUSBSerial() {
    USBserial.setSerialOutput(&Serial);
    Serial1.end();
}

/*********************************************************************
**  Function: switchToUARTSerial
**  Switch serial output to UART (handles pin conflicts)
**********************************************************************/
void ConfigMenu::switchToUARTSerial() {
    // Check and resolve SD card pin conflicts
    if (bruceConfigPins.SDCARD_bus.checkConflict(bruceConfigPins.uart_bus.rx) ||
        bruceConfigPins.SDCARD_bus.checkConflict(bruceConfigPins.uart_bus.tx)) {
        sdcardSPI.end();
    }

    // Check and resolve CC1101/NRF24 pin conflicts
    if (bruceConfigPins.CC1101_bus.checkConflict(bruceConfigPins.uart_bus.rx) ||
        bruceConfigPins.CC1101_bus.checkConflict(bruceConfigPins.uart_bus.tx) ||
        bruceConfigPins.NRF24_bus.checkConflict(bruceConfigPins.uart_bus.rx) ||
        bruceConfigPins.NRF24_bus.checkConflict(bruceConfigPins.uart_bus.tx)) {
        AUX_SPI.end();
    }

    // Configure UART pins and switch serial output
    pinMode(bruceConfigPins.uart_bus.rx, INPUT);
    pinMode(bruceConfigPins.uart_bus.tx, OUTPUT);
    Serial1.begin(115200, SERIAL_8N1, bruceConfigPins.uart_bus.rx, bruceConfigPins.uart_bus.tx);
    USBserial.setSerialOutput(&Serial1);
}
/*********************************************************************
**  Function: drawIcon
**  Draw config gear icon
**********************************************************************/
void ConfigMenu::drawIcon(float scale) {
    clearIconArea();
    int radius = scale * 9;

    // Draw 6 gear teeth segments
    for (int i = 0; i < 6; i++) {
        tft.drawArc(
            iconCenterX,
            iconCenterY,
            3.5 * radius,
            2 * radius,
            15 + 60 * i,
            45 + 60 * i,
            bruceConfig.priColor,
            bruceConfig.bgColor,
            true
        );
    }

    // Draw inner circle
    tft.drawArc(
        iconCenterX,
        iconCenterY,
        2.5 * radius,
        radius,
        0,
        360,
        bruceConfig.priColor,
        bruceConfig.bgColor,
        false
    );
}
