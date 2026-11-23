#ifndef __PACKET_VIEW_H__
#define __PACKET_VIEW_H__

#include <stdint.h>

 // real-time packet monitoring dashboard.
//
// PHASE 1 (demo shell): the dashboard, its menu and the Filters / Counters /
// Export screens with their titles, columns, labels and navigation.
// PHASE 2 (this build): the four radio taps are wired in and the table is live.
 // WiFi: promiscuous capture, all 802.11 frames, channel hopping.
 // BLE: passive advertisement scan (reuses modules/ble/ble_capture).
 // NRF24: pseudo-promiscuous raw packets (reuses modules/NRF24/nrf_capture).
 // SubGHz: CC1101 pulse/edge detection on GDO0.
//
// The dashboard shows RADIO METADATA ONLY - source, channel, transmitter
// address, frame type/subtype, length and RSSI, plus an SSID/name label where
// the radio advertises one openly. It deliberately does not decrypt, reassemble
// or extract payload contents.
enum PacketSource { PKT_SRC_WIFI = 0, PKT_SRC_BLE, PKT_SRC_NRF24, PKT_SRC_SUBGHZ };

void packetMonitor(PacketSource source);

 // --------------------------------------------------------------------------
// Live PCAP over USB.
//
// The packet monitor already keeps a bounded copy of every raw 802.11 frame for
// its Export screen. That ring is reused here so a host can watch the capture
// as it happens instead of pulling a file off the card: pktPcapStart() brings
// the WiFi driver up in promiscuous mode on one channel, and pktPcapNext()
// hands one frame at a time to whoever is draining it (the framed USB protocol,
// FR_PCAP_DATA). Nothing is parsed or decrypted on this path.
 // --------------------------------------------------------------------------

/// Bytes of each frame kept for the capture (the same snap length the export uses).
#define PKT_PCAP_SNAP 512

bool pktPcapStart(uint8_t channel);
void pktPcapStop();
bool pktPcapStreaming();
uint32_t pktPcapSeen();
/// One frame: absolute µs split into sec/usec, and the frame bytes into @p buf.
bool pktPcapNext(uint32_t *sec, uint32_t *usec, uint8_t *buf, uint16_t *len);

#endif
