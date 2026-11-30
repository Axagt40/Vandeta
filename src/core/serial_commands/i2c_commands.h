#ifndef __SERIAL_I2C_CMD_H__
#define __SERIAL_I2C_CMD_H__

#include <SimpleCLI.h>

// i2c scan | read <addr> [reg] | dump <addr>
void createI2cCommands(SimpleCLI *cli);

#endif
