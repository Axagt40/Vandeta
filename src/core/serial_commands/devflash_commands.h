#ifndef __DEVFLASH_COMMANDS_H__
#define __DEVFLASH_COMMANDS_H__

#include "core/serial_commands/cli.h"

 // Developer-only firmware upload: devflash begin|chunk|end|abort.
void createDevFlashCommands(SimpleCLI *cli);

#endif
