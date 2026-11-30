#include "wire_i2c.h"

#include "core/bus_HAL.h"
#include "core/display.h"
#include "core/settings.h"
#include "core/utils.h"
#include <Wire.h>
#include <globals.h>

namespace {

// Standard 7-bit probe range: 0x00-0x07 and 0x78-0x7F are reserved.
constexpr uint8_t I2C_SCAN_FIRST = 0x08;
constexpr uint8_t I2C_SCAN_LAST = 0x77;

bool probeAddress(TwoWire *bus, uint8_t addr) {
    bus->beginTransmission(addr);
    return bus->endTransmission() == 0;
}

void scanBus(std::vector<WireI2cDevice> &found, bool sys, TwoWire *bus) {
    for (uint8_t addr = I2C_SCAN_FIRST; addr <= I2C_SCAN_LAST; addr++)
        if (probeAddress(bus, addr)) found.push_back({sys, addr});
}

// Runs fn on the bus the device lives on, holding the system-bus lock while it
// does: the fuel gauge and touch controller share sys_i2c with the input task.
template <typename F> String withBus(const WireI2cDevice &dev, F fn) {
    if (dev.sys) {
        TwoWire *bus = getSysI2CBus();
        if (bus == nullptr) return "ERR: no system bus";
        lockSysI2CBus();
        String out = fn(bus);
        unlockSysI2CBus();
        return out;
    }
    TwoWire *bus = acquireI2CBus();
    if (bus == nullptr) return "ERR: bus unavailable";
    String out = fn(bus);
    releaseI2CBus();
    return out;
}

String readRegister(TwoWire *bus, uint8_t addr, uint8_t reg) {
    bus->beginTransmission(addr);
    bus->write(reg);
    if (bus->endTransmission(false) != 0) return "ERR: no ack";
    if (bus->requestFrom((int)addr, 1) != 1) return "ERR: read failed";
    char byte[8];
    snprintf(byte, sizeof(byte), "%02X", bus->read());
    return String(byte);
}

void i2cDeviceMenu(WireI2cDevice dev);
void i2cScanMenu();

void i2cDeviceMenu(WireI2cDevice dev) {
    returnToMenu = false;
    String title = String("0x") + String(dev.addr, HEX) + (dev.sys ? " SYS" : " USR");
    while (!returnToMenu) {
        options = {
            {"Read 0x00-0x0F",
             [dev]() {
                 String out;
                 for (uint8_t reg = 0; reg < 16; reg++) {
                     out += String(reg, HEX) + ":" + wireI2cReadReg(dev, reg);
                     out += (reg == 7) ? "\n" : "  ";
                 }
                 displayInfo(out, true);
             }},
        };
        addOptionToMainMenu();
        loopOptions(options, MENU_TYPE_SUBMENU, title.c_str());
    }
}

void i2cScanMenu() {
    std::vector<WireI2cDevice> found;
    displayRedStripe("Scanning I2C..");
    int count = wireI2cScan(found);
    if (count < 0) {
        displayError("No I2C bus available", true);
        return;
    }
    if (count == 0) {
        displayInfo("No I2C devices found", true);
        return;
    }

    options.clear();
    for (const WireI2cDevice &dev : found) {
        String label = String("0x") + String(dev.addr, HEX) + (dev.sys ? " SYS" : " USR");
        options.push_back({label, [dev]() { i2cDeviceMenu(dev); }});
    }
    addOptionToMainMenu();
    loopOptions(options, MENU_TYPE_SUBMENU, "I2C Devices");
}

} // namespace

int wireI2cScan(std::vector<WireI2cDevice> &found) {
    found.clear();
    bool haveBus = false;

    TwoWire *userBus = acquireI2CBus();
    if (userBus != nullptr) {
        haveBus = true;
        // The HAL hands back the system bus itself when i2c_bus is wired to the
        // same pins, so scanning it twice would list every address twice.
        bool sharesSys = (userBus == getSysI2CBus());
        scanBus(found, sharesSys, userBus);
        if (!sharesSys) releaseI2CBus();
    }

    TwoWire *sysBus = getSysI2CBus();
    bool userSharesSys = (userBus != nullptr && userBus == sysBus);
    if (sysBus != nullptr && !userSharesSys) {
        haveBus = true;
        lockSysI2CBus();
        scanBus(found, true, sysBus);
        unlockSysI2CBus();
    }

    return haveBus ? (int)found.size() : -1;
}

String wireI2cReadReg(const WireI2cDevice &dev, uint8_t reg) {
    return withBus(dev, [&](TwoWire *bus) { return readRegister(bus, dev.addr, reg); });
}

String wireI2cDump(const WireI2cDevice &dev) {
    return withBus(dev, [&](TwoWire *bus) {
        String out;
        for (int base = 0; base < 256; base += 64) {
            for (int reg = base; reg < base + 64; reg += 16) {
                char row[8];
                snprintf(row, sizeof(row), "%02X:", reg);
                out += row;
                for (int i = 0; i < 16; i++) {
                    String value = readRegister(bus, dev.addr, (uint8_t)(reg + i));
                    out += " ";
                    out += value.startsWith("ERR") ? String("--") : value;
                }
                out += "\n";
            }
        }
        return out;
    });
}

void i2cBusSetup() {
    returnToMenu = false;
    while (!returnToMenu) {
        // int8_t would pick String(char) and print a character, not the pin number.
        String pins = String("Pins: SDA ") + String((int)bruceConfigPins.i2c_bus.sda) + " SCL " +
                      String((int)bruceConfigPins.i2c_bus.scl);
        options = {
            {"Scan Devices", []() { i2cScanMenu(); }},
            {pins,           []() { setI2CPinsMenu(bruceConfigPins.i2c_bus); }},
        };
        addOptionToMainMenu();
        loopOptions(options, MENU_TYPE_SUBMENU, "I2C Bus");
    }
}
