#pragma once

// Wifi HID - one remote HID device for console and PC, driven from the laptop.
//
// The board has a single USB-C port and it lives in the console, so the command
// channel cannot be USB: this serves a line protocol over TCP and turns each
// line into a USB report. One entry, no personality submenu: the server starts
// in DualShock mode, and `mode ds4|keyboard|mouse` switches on the fly by
// re-enumerating the USB device with that personality's identity and
// descriptors.
//
//   DS4         report ID 0x01, Razer 1532:0401 identity, the 481-byte PS4
//               DS4 profile (calibration/pairing/version feature reports,
//               no-key auth path), streamed continuously every ~4 ms.
//   Keyboard    report ID 0x02, arrows / Enter = Cross / Esc = Circle / typing.
//   Mouse       report ID 0x03, relative move, buttons and wheel.
//
// Console extras: `usb` prints the USB mount state and recent feature request
// log, `reboot` restarts the board back into USB serial for reflashing.
//
// Menu: Others > BadUSB & HID > Wifi HID. BACK stops the server.
void wifihid_setup();
