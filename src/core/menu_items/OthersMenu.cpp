#include "OthersMenu.h"

#include "core/display.h"
#include "core/settings.h"
#include "core/utils.h"
#include "modules/badusb_ble/ducky_typer.h"
#include "modules/bjs_interpreter/interpreter.h"
#include "modules/others/clicker.h"
#include "modules/others/ibutton.h"
#include "modules/others/mic.h"
#include "modules/others/qrcode_menu.h"
#include "modules/others/tururururu.h"
#include "modules/others/u2f.h"
#include "modules/wifi/countersurv.h"
#include "modules/wifihid/wifihid.h"
#include "modules/wire/wire_i2c.h"
#include "modules/v16/v16.h"
// Removed: #include "modules/others/timer.h"

void OthersMenu::optionsMenu() {
    options = {
        {"QRCodes",      qrcode_menu                  },
        {"Session Log",  []() { v16SessionMenu(); }   },
        {"Megalodon",    shark_setup                  },

#if defined(MIC_SPM1423) || defined(MIC_INMP441)
        {"Microphone",   [this]() { micMenu(); }      }, //@deveclipse
#endif

// New consolidated BadUSB & HID submenu
#if !defined(LITE_VERSION)
        {"BadUSB & HID", [this]() { badUsbHidMenu(); }},
#endif

#ifndef LITE_VERSION
        // iButton and the Wire I2C scanner are the same bench job - what is on
        // these pins - so they share one row instead of taking two slots on the
        // Others page.
        {"iButton & I2C",
         [this]() {
             std::vector<Option> sub = {
                 {"iButton",  setup_ibutton },
                 {"I2C Scan", i2cBusSetup   }, // Bruce 1.17 Wire Tools, ported
                 {"Back",     []() {}        },
             };
             loopOptions(sub, MENU_TYPE_SUBMENU, "iButton & I2C");
         }},
        // Moved here from Wi-Fi > Wi-Fi Atks: it is a blue-team check, not an
        // attack, so it belongs with the bench tools rather than the attack list.
        {"Counter-Surv", [this]() { CounterSurv::dashboard(); }},
#endif

        // Sends keystrokes to a PS4 over USB HID, driven from the PC over WiFi
        // (the board's single USB port is in the console, so the console cable
        //  cannot also carry the command channel).
#ifndef LITE_VERSION
#endif

        // Timer removed - moved to another "Clock"
    };

    addOptionToMainMenu();
    loopOptions(options, MENU_TYPE_SUBMENU, "Others");
}

void OthersMenu::badUsbHidMenu() {
    options = {
#ifndef LITE_VERSION
        {"HID Settings",   [=]() { setBadUSBBLEMenu(); }           },
        {"BadUSB",        [=]() { ducky_setup(hid_usb, false); }    },
        {"USB Keyboard",  [=]() { ducky_keyboard(hid_usb, false); } },
        // Gamepad, keyboard or mouse over USB, commanded over WiFi: the board's one
        // USB port is in the console, so the command channel has to be network.
        {"Wifi HID",      wifihid_setup                            },
#endif

#ifdef USB_as_HID
        {"USB Clicker",  clicker_setup                            },
        {"USB U2F",      u2f_setup                                },
#endif

        {"Back",         [this]() { optionsMenu(); }              },
    };

    loopOptions(options, MENU_TYPE_SUBMENU, "BadUSB & HID");
}

void OthersMenu::micMenu() {
    options = {
#if defined(MIC_SPM1423) || defined(MIC_INMP441)
        {"Spectrum", mic_test                   },
        {"Record",   mic_record_app             },
#endif
        {"Back",     [this]() { optionsMenu(); }},
    };

    loopOptions(options, MENU_TYPE_SUBMENU, "Microphone");
}

void OthersMenu::drawIcon(float scale) {
    clearIconArea();

    // Dynamic radius calculation based on scale for responsive rendering
    int radius = scale * 7;

    // Center circle
    tft.fillCircle(iconCenterX, iconCenterY, radius, bruceConfig.priColor);

    // Concentric arcs - dynamically scaled for different screen sizes
    tft.drawArc(
        iconCenterX, iconCenterY, 2.5 * radius, 2 * radius, 0, 340, bruceConfig.priColor, bruceConfig.bgColor
    );

    tft.drawArc(
        iconCenterX, iconCenterY, 3.5 * radius, 3 * radius, 20, 360, bruceConfig.priColor, bruceConfig.bgColor
    );

    tft.drawArc(
        iconCenterX, iconCenterY, 4.5 * radius, 4 * radius, 0, 200, bruceConfig.priColor, bruceConfig.bgColor
    );

    tft.drawArc(
        iconCenterX,
        iconCenterY,
        4.5 * radius,
        4 * radius,
        240,
        360,
        bruceConfig.priColor,
        bruceConfig.bgColor
    );
}
