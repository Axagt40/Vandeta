#pragma once

// PS4 Keys - remote keyboard bridge.
//
// The T-Embed has one USB-C port. When it is plugged into the PS4 it is a USB
// HID keyboard, which means the laptop cannot also hold the USB CDC console.
// This module is the other channel: a TCP socket on WiFi that takes one key
// token per line and turns it into HID reports, so the console can be driven
// from the PC while the cable stays in the PS4.
//
// Menu: Others > PS4 Keys. BACK on the device stops the server.
void ps4keys_setup();
