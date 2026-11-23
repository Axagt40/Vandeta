#ifndef __CORE_UPDATES_H__
#define __CORE_UPDATES_H__

// Config > Updates: check GitHub over WiFi, download the new image and an
// optional SD-file pack to the card, with a size check before anything is
// written.
//
// This build has no OTA slot (the partition table is factory + vndpatch +
// spiffs), so an image cannot be installed from the running app. The download
// is still the useful half: it is fetched, checksum-verified and stored where
// the web installer can flash it from.
void updatesMenu();

#endif
