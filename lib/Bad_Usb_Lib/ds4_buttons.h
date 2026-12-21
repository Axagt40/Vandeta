#pragma once

#include <stdint.h>

// Button bits and D-pad values shared by every DS4 consumer (BadUSB, Wifi HID
// and the PS4 pad bridge). They use the project's existing token vocabulary.
#define PAD_BUTTON_SOUTH 0  // Cross
#define PAD_BUTTON_EAST  1  // Circle
#define PAD_BUTTON_NORTH 2  // Triangle
#define PAD_BUTTON_WEST  3  // Square
#define PAD_BUTTON_L1    4
#define PAD_BUTTON_R1    5
#define PAD_BUTTON_L2    6
#define PAD_BUTTON_R2    7
#define PAD_BUTTON_SHARE 8
#define PAD_BUTTON_OPTION 9
#define PAD_BUTTON_PS    10
#define PAD_BUTTON_L3    11
#define PAD_BUTTON_R3    12
#define PAD_BUTTON_TPAD  13

#define PAD_HAT_CENTER     0
#define PAD_HAT_UP         1
#define PAD_HAT_UP_RIGHT   2
#define PAD_HAT_RIGHT      3
#define PAD_HAT_DOWN_RIGHT 4
#define PAD_HAT_DOWN       5
#define PAD_HAT_DOWN_LEFT  6
#define PAD_HAT_LEFT       7
#define PAD_HAT_UP_LEFT    8
