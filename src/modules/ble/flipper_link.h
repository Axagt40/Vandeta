#ifndef __FLIPPER_LINK_H__
#define __FLIPPER_LINK_H__

#include <Arduino.h> // String

// BLE > Tools > Flipper Link.
//
// Exposes the Flipper Zero BLE serial service (the pipe the official mobile app
// and qFlipper-style tools use) and answers the first RPC requests the app
// sends: ping, protobuf_version and device_info. It advertises as "Vandeta".
//
 // The transport is Flipper's, and the kinds the app's session opens with are
// answered: ping, device_info, protobuf_version, gui input/stream, and the
// storage/property group (list, read, stat, md5sum, info, timestamp, property
// get). Anything else answers ERROR_NOT_IMPLEMENTED - never a dropped link.
void flipperLinkMenu();

/// Run one hex-encoded PB.Main request through the app's own handler and return
/// the reply as hex (console `flipper rpc <hex>`).
String flipperRpcProbe(const String &hexIn);

#endif
