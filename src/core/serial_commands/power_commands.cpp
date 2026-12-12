#include "power_commands.h"
#include "core/settings.h"
#include <globals.h>

uint32_t poweroffCallback(cmd *c) {
    powerOff();
    // A board that can really switch itself off does it inside powerOff(). This
    // sleep is the fallback for the boards that cannot - and it must not run
    // when the board refused because USB is powering it: that is exactly the
    // state in which nothing on the device can wake it, so the refusal would be
    // pointless.
    if (!chargerVbusPresent()) esp_deep_sleep_start();
    return true;
}

uint32_t rebootCallback(cmd *c) {
    ESP.restart();
    return true;
}

uint32_t sleepCallback(cmd *c) {
    setSleepMode();
    return true;
}

void createPoweroffCommand(SimpleCLI *cli) { Command cmd = cli->addCommand("poweroff", poweroffCallback); }

void createRebootCommand(SimpleCLI *cli) { Command cmd = cli->addCommand("reboot", rebootCallback); }

void createSleepCommand(SimpleCLI *cli) { Command cmd = cli->addCommand("sleep", sleepCallback); }

void createPowerCommand(SimpleCLI *cli) {
    Command cmd = cli->addCompositeCommand("power");

    Command cmdOff = cmd.addCommand("off", poweroffCallback);
    Command cmdReboot = cmd.addCommand("reboot", rebootCallback);
    Command cmdSleep = cmd.addCommand("sleep", sleepCallback);
}

void createPowerCommands(SimpleCLI *cli) {
    createPoweroffCommand(cli);
    createRebootCommand(cli);
    createSleepCommand(cli);

    createPowerCommand(cli);
}
