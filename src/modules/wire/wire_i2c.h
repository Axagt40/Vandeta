#pragma once

#include <Arduino.h>
#include <vector>

// I2C bus tools, ported from Bruce 1.17's Wire Tools onto Vandeta's bus_HAL.
//
// Bruce 1.17 wraps every bus access in its own I2CLease layer (i2cLeaseBus /
// i2cLeasePins / i2cScanAll). Vandeta's tree does not have that layer: it has
// acquireI2CBus()/releaseI2CBus() for the user bus and getSysI2CBus() with
// lockSysI2CBus() for the system bus (touch/PMIC/fuel gauge). This module keeps
// the 1.17 behaviour - scan both buses, address-only probes, no writes - and
// uses Vandeta's HAL instead of importing the lease type.

struct WireI2cDevice {
    bool sys;   // true: found on the system bus (getSysI2CBus())
    uint8_t addr;
};

// Probes 0x08-0x77 on the user I2C bus and, when it is a different physical bus,
// on sys_i2c too. Returns the number of devices found (found is cleared first).
int wireI2cScan(std::vector<WireI2cDevice> &found);

// "NN" hex byte, or an "ERR: ..." string.
String wireI2cReadReg(const WireI2cDevice &dev, uint8_t reg);

// Four hex rows of 64 registers, "RR: NN NN ..." per row.
String wireI2cDump(const WireI2cDevice &dev);

// Wire Tools > I2C Bus: scan, list the devices, read registers of one, set pins.
void i2cBusSetup();
