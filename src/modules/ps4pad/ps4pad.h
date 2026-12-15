#pragma once

// PS4 Pad - a USB HID gamepad the laptop can drive over WiFi.
//
// Why this exists next to ps4keys: the console's user-select / PIN screen ignores
// USB HID keyboards completely (measured 2026-12-14: neither RIGHT nor Cross moved
// the account highlight). A gamepad is the only USB device those screens listen
// to, and a gamepad is also what can leave a running game, which the keyboard
// cannot do either.
//
// Same shape as ps4keys: one token per line over TCP, because the board's single
// USB-C port is inside the console and cannot also carry the command channel.
//
// Menu: Others > PS4 Pad. BACK on the device stops the server.
void ps4pad_setup();
