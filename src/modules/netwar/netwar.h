#ifndef __NETWAR_H__
#define __NETWAR_H__

/**
 * @file netwar.h
 * @brief Vandeta's on-board Netwar dashboard host for the T-Embed.
 *
 * The ESP hosts the "Grandmas-biscuits" AP and the one-page dashboard, and
 * joins the Netwar lobby over its station interface when a known Wi-Fi is
 * available. The page's Start/Stop buttons relay the same "start"/"stop"
 * command packet the laptop's dashboard uses, so every Netwar device in the
 * lobby starts or stops together. With no other lobby device the ESP cuts the
 * scanned hosts through the NetCut engine; with a lobby it controls the shards
 * and leaves the cutting to the phones and laptop.
 *
 * Control:
 *   - WiFi > Attacks > Netwar  (target Wi-Fi picker, then URL/lobby state)
 *   - serial: `netwar on | off | status` (also `netwar dashboard on`);
 *     `netwar ap on` raises only the board AP (no station) for a phone
 */

#include <Arduino.h>
#include <SimpleCLI.h>

void netwarApp();             // menu entry point
bool netwarDashboardStart();  // idempotent; also used by the serial command
void netwarDashboardStop();
bool netwarDashboardRunning();
String netwarDashboardUrl();
String netwarDashboardStatusLine();

// 2.4 GHz stage: broadcast deauth on the two recorded BSSIDs, reason 7,
// 12 frames per second each. Best effort; it never gates the ARP stage.
bool netwarDeauthStart();
void netwarDeauthStop();
String netwarDeauthStatusLine();

void createNetwarCommands(SimpleCLI *cli);

#endif
