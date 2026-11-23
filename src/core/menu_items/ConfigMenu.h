#ifndef __CONFIG_MENU_H__
#define __CONFIG_MENU_H__

#include <MenuItemInterface.h>

class ConfigMenu : public MenuItemInterface {
public:
    ConfigMenu() : MenuItemInterface("Config") {}

    void optionsMenu(void);
    void drawIcon(float scale);
    bool hasTheme() { return bruceConfig.theme.config; }
    const String &themePath() override { return bruceConfig.theme.paths.config; }

private:
    // Submenus
    void displayUIMenu(void);
    void ledMenu(void);
    void audioMenu(void);
    void systemMenu(void);
    void setLanguage(void); // Config > System Config > Language
    void advancedMenu(void);
    void powerBatteryMenu(void); // Config > Power & Battery (Battery + Power)
    void pinsMenu(void);
    void usbDebugMenu(void);
    void tunablesMenu(void); // tunables, encoder mirror of `tune list`

    // Helper methods for complex operations
    void switchToUSBSerial(void);
    void switchToUARTSerial(void);
};

#endif
