#pragma once

// Wifi HID - one remote HID device for console and PC, driven from the laptop.
//
// The board has a single USB-C port and it lives in the console, so the command
// channel cannot be USB: this serves a line protocol over TCP and turns each
// line into a USB report. One entry, no personality submenu: the server starts
// in DualShock mode, and `mode ds4|keyboard|mouse` switches on the fly by
// re-enumerating the USB device with that personality's identity.
//
//   DS4         report ID 0x01, Sony VID/PID, the 467-byte DS4 descriptor,
//               streamed continuously (the console expects a steady stream).
//   Keyboard    report ID 0x02, arrows / Enter = Cross / Esc = Circle / typing.
//   Mouse       report ID 0x03, relative move, buttons and wheel.
//
// All three report collections share the one HID interface and endpoint that
// the framework's CFG_TUD_HID=1 allows.
//
// Menu: Others > BadUSB & HID > Wifi HID. BACK stops the server.
void wifihid_setup();
