#ifndef __FLIPPER_LINK_H__
#define __FLIPPER_LINK_H__

// BLE > Tools > Flipper Link.
//
// Exposes the Flipper Zero BLE serial service (the pipe the official mobile app
// and qFlipper-style tools use) and answers the first RPC requests the app
// sends: ping, protobuf_version and device_info. It advertises as "Vandeta".
//
 // Limits are real and documented in the.cpp: the transport is the Flipper one,
// but only those three RPCs are implemented, so the app can identify the board;
// storage/loader/GUI RPCs answer ERROR_NOT_IMPLEMENTED.
void flipperLinkMenu();

#endif
