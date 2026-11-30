#include "i2c_commands.h"
#include "modules/wire/wire_i2c.h"
#include <globals.h>

// Console side of the ported Wire Tools I2C code: the same primitives the menu
// uses, so a headless run can prove the bus works without the panel.

static bool parseAddress(const String &args, WireI2cDevice &dev, int &reg) {
    int addr = -1;
    reg = -1;
    if (sscanf(args.c_str(), "%x %x", &addr, &reg) < 1) return false;
    if (addr < 0 || addr > 0x7F) return false;

    std::vector<WireI2cDevice> found;
    if (wireI2cScan(found) < 0) return false;
    for (const WireI2cDevice &d : found) {
        if (d.addr == addr) {
            dev = d;
            return true;
        }
    }
    // Not seen by a scan: still try the user bus, which is where a freshly
    // wired device would be.
    dev.sys = false;
    dev.addr = (uint8_t)addr;
    return true;
}

uint32_t i2cScanCallback(cmd *c) {
    std::vector<WireI2cDevice> found;
    int count = wireI2cScan(found);
    if (count < 0) {
        serialDevice->println("ERR: no I2C bus available");
        return false;
    }
    for (const WireI2cDevice &dev : found) {
        char line[24];
        snprintf(line, sizeof(line), "0x%02X %s", dev.addr, dev.sys ? "SYS" : "USR");
        serialDevice->println(line);
    }
    char summary[24];
    snprintf(summary, sizeof(summary), "count=%d", count);
    serialDevice->println(summary);
    return true;
}

uint32_t i2cReadCallback(cmd *c) {
    Command cmd(c);
    String args = cmd.getArgument(0).getValue();
    args.trim();

    WireI2cDevice dev{};
    int reg = -1;
    if (!parseAddress(args, dev, reg)) {
        serialDevice->println("usage: i2c read <addr> [reg]");
        return false;
    }
    if (reg < 0) reg = 0;
    if (reg > 0xFF) {
        serialDevice->println("ERR: reg must be 0x00-0xFF");
        return false;
    }

    char line[40];
    snprintf(
        line,
        sizeof(line),
        "0x%02X reg 0x%02X -> %s",
        dev.addr,
        reg,
        wireI2cReadReg(dev, (uint8_t)reg).c_str()
    );
    serialDevice->println(line);
    return true;
}

uint32_t i2cDumpCallback(cmd *c) {
    Command cmd(c);
    String args = cmd.getArgument(0).getValue();
    args.trim();

    WireI2cDevice dev{};
    int reg = -1;
    if (!parseAddress(args, dev, reg)) {
        serialDevice->println("usage: i2c dump <addr>");
        return false;
    }
    serialDevice->print(wireI2cDump(dev));
    return true;
}

void createI2cCommands(SimpleCLI *cli) {
    Command cmd = cli->addCompositeCmd("i2c");
    cmd.addSingleArgumentCommand("scan", i2cScanCallback);
    cmd.addSingleArgumentCommand("read", i2cReadCallback);
    cmd.addSingleArgumentCommand("dump", i2cDumpCallback);
}
