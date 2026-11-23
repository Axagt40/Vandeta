#pragma once
#include <Arduino.h>
#include <vector>

/***************************************************************************************
** Function name: _setup_gpio()
** Location: main.cpp
** Description:   initial setup for the device
***************************************************************************************/
void _setup_gpio();

/***************************************************************************************
** Function name: _post_setup_gpio()
** Location: main.cpp
** Description:   second stage gpio setup to make a few functions work
***************************************************************************************/
void _post_setup_gpio();

/***************************************************************************************
** Function name: _pre_storage_gpio()
** Location: main.cpp
** Description:   board gpio setup that must run after the first TFT use and before storage
***************************************************************************************/
void _pre_storage_gpio();

/***************************************************************************************
** Function name: getBattery()
** location: display.cpp
** Description:   Delivers the battery value from 1-100
***************************************************************************************/
int getBattery();


/*********************************************************************
** Function: setBrightness
** location: settings.cpp
** set brightness value
**********************************************************************/
void _setBrightness(uint8_t brightval);


/*********************************************************************
** Function: InputHandler
** Handles the variables PrevPress, NextPress, SelPress, AnyKeyPress and EscPress
**********************************************************************/
void InputHandler(void);

/*********************************************************************
** Function: pollEncoder
** location: interface.cpp (per board)
** Samples the rotary encoder A/B lines unconditionally, every task tick,
** decoupled from AnyKeyPress consumption -- mirrors how the Flipper
** port's encoder_poll() is never gated behind whether the previous
** input event was consumed. No-op on boards without HAS_ENCODER.
**********************************************************************/
void __attribute__((weak)) pollEncoder(void);


/*********************************************************************
** Function: powerOff
** location: mykeyboard.cpp
** Turns off the device (or try to)
**********************************************************************/
void powerOff();

/*********************************************************************
** Function: goToDeepSleep
** location: mykeyboard.cpp
** Puts the device into DeepSleep
**********************************************************************/
void goToDeepSleep();

/*********************************************************************
** Function: checkReboot
** location: mykeyboard.cpp
** Btn logic to turnoff the device (name is odd btw)
**********************************************************************/
void checkReboot();

/***************************************************************************************
** Function name: isCharging()
** location: interface.cpp
** Description:   Determines if the device is charging
***************************************************************************************/
bool isCharging();

/***************************************************************************************
** Function name: setChargeLimitPercent()
** location: interface.cpp (per board)
** Description:   Applies a battery charge limit (approximate percent, 100 = full) to
**                the board's charger. Returns false when the board has no
**                programmable charger or the value could not be written.
***************************************************************************************/
bool setChargeLimitPercent(int percent);

/***************************************************************************************
** Function name: getChargeLimitVoltage()
** location: interface.cpp (per board)
** Description:   Reads back the charger's charge-target voltage in mV, or 0 when the
**                board has no readable charger.
***************************************************************************************/
int getChargeLimitVoltage();

/***************************************************************************************
** Function name: setChargeEnabled()
** location: interface.cpp (per board)
** Description:   Enables or disables charging without changing the charge-target
**                voltage. Returns false when the board has no programmable charger.
***************************************************************************************/
bool setChargeEnabled(bool on);

/***************************************************************************************
** Function name: isChargeEnabled()
** location: interface.cpp (per board)
** Description:   Reads CHG_CONFIG back off the charger. False on a board without
**                a programmable charger.
***************************************************************************************/
bool isChargeEnabled();
bool chargerIsCharging();
bool chargerVbusPresent();
