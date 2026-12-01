# Changelog

One entry per published release, newest first. The full notes with the image
digest stay on the release page.


## vandeta-1.5 - 2026-11-30 (official)

The 1.5-pre build `nogit-20261127-221849` (5,334,240 B) is now the official
1.5 release, with its app image for the on-device updater.

**2026-11-30 update** - `vandeta.bin` 5,350,864 B, sha256
`43f647f46ca61750632d50357b4c144f6430a673a4279101bacf0596b8062839`; app image
5,285,328 B, sha256
`829c71ca05ee17cdddd97054166c99cc21a2796beae5d29d6daa18d6a27bafa5`; build
`nogit-20261130-213117`. The release page's two known problems are closed:
- **WebUI** - the asset stall is gone after rebuilding `liblwip.a` with
  `CONFIG_SPIRAM_TRY_ALLOCATE_WIFI_LWIP`; ten back-to-back asset rounds and a
  real phone session (login, dashboard, live navigator at 2 s, working
  Serial Command / pad) pass. The page now POSTs urlencoded, and a WebUI started
  from the serial console no longer blocks its command queue.
- **Flipper Link** - the app session answers (storage/property RPCs), the device
  card reads the card and version, and Remote Control mirrors the screen with a
  working D-pad.
- Still open and stated on the page: HTTPS MITM bodies above ~480 B and the
  per-session DRAM drift, IPv6 DNS, and headless BLE spam.

**2026-12-01 update** - `vandeta.bin` 5,349,984 B, sha256
`280c4270bae10082c95dcec73a6b3a7bfbc8a425adc41be3ce2930f0a2861d87`; app image
5,284,448 B, sha256
`2c582d52862e8bb3ef6dace4f53078dfff8263ddefc0946501a2eb97f5e6be48`; build
`nogit-20261201-202902`.
- **nRF jammer** - the original single-screen target list is back, with the last
  selection remembered. It opens paused, Select starts/pauses it, scrolling
  pauses first so a scrolled-over target is never transmitted, and holding
  Select while paused cycles Sequential/FHSS/Enchanted.
- **File viewer** - Back leaves View File, the first scroll no longer skips a
  line, and closing the viewer no longer leaves later screens in the small
  basic font (the size was restored with `setTextFont`).

## vandeta-1.5-pre - 2026-11-17 (pre-release)

Assets: `vandeta.bin`, `vandeta.bin.sha256`

**New in this build** (2026-11-23)
- **Five more languages.** `Config > System Config > Language` now offers Thai, Italiano, Bahasa Indonesia, Turkce and Nederlands beside English, Espanol, Francais, Deutsch and Portugues. The menu tree switches in place with no reboot: 2248 translated rows across the five packs, and any string a pack does not carry stays English. Thai is written in Latin letters because the panel font has no Thai glyphs.
- **Two more keyboards.** `Config > System Config > Keyboard Language` adds Dvorak and Colemak beside QWERTY, AZERTY and QWERTZ.
**Also in this pre-release**
- **MITM:** ARP pre-warm, one retire-RA option per resolver learned from the router, `mitm.dns_ttl` (0-300 s). Retire RA and DNS pinning measured on the wire against a rooted Android 13 phone; the pre-warm frames still do not reach the client.
- **Config > Update:** one prompt with `Update` / `Cancel`, and the download lands and verifies.
- **Config > Power & Battery:** one page; charging pauses at 45 C, and the charge limit cuts the charger off instead of cycling.
- **Flipper app:** the Remote draws the live menu and its D-pad drives the device.
- **WebUI navigator:** taps answer in ~15 ms and menu rules and frames reach the browser.
- **Backup / restore** with one-tap cancel, and the RF wardriver, jammer and analyzer fixes from 1.5.
**Image**
- `vandeta.bin` - 5,128,112 bytes
- sha256 `fa5654dd0298ef72625aef136f7b8837a9d1ff7fce43f24ce5aae3df4bac7ab1`
- Build `nogit-20261122-232440`


## vandeta-1.4 - 2026-11-15 (release)

Assets: `vandeta.bin`, `vandeta.bin.sha256`

* **The main menu is a launcher grid with icons and the UI gradient.** The root
* **The Wi-Fi page is four groups instead of 22 rows.** `Connect to Wifi`,
* **The Bluetooth page is four groups instead of 13 rows.** `Scan & Detect`,
* **The four spectrum views are one row.** `RF > Spectrum` asks which view you
* **BLE Atks stays on its page.** A row that returned after an attack left the
* **A client can no longer escape over IPv6 or HTTP/3.** 1.3 dropped QUIC and
* **One gate arms it.** `_mitmFallbackGuard()` is `http || https || dns`, so a
* **No IPv6 or HTTP/3 hints.** AAAA (28), SVCB (64) and HTTPS (65) queries are
* **QUIC fails fast.** A dropped UDP/443 or UDP/853 datagram is answered with an
* **DoT stays shut.** TCP/853 is dropped for the whole run, so Android's Private
* **IPv6 data is blocked, not just discouraged.** While the gate is armed, IPv6
* **The run says what it did.** `mitm status` reports `quicDropped`,
* **`WiFi > Wifi Atks` is one flat attack page.** `Target Atks`, `Karma
* **MITM Attack is one screen.** `Network` (scan and join, saved password or the


## vandeta-1.3 - 2026-11-02 (release)

Assets: `vandeta-sd-files-1.3.zip`, `vandeta.bin`, `vandeta.bin.sha256`

* **One gradient family for the IR Suite, the BLE Suite and the RF recorder.**
* **Config > Battery** (new): a **Charging Limit** (100 / 90 / 80 / 70 %) written
* **~12 KB of internal DRAM handed back.** Five tables that only exist while
* **Network lists keep up.** The Wi-Fi scan page now polls one channel at a time
* **The BLE page knows what it is looking at.** Tile, Samsung SmartTag, Chipolo,
  **Track**: live RSSI, min/max since it was listed, a proximity bar in the
* **Drone Remote ID is decoded.** ASTM F3411 / ASD-STAN Open Drone ID arrives on
* **Airspace has history and suspects.** `WiFi > Channel Analyzer` keeps a
* **New RF Suite: a field meter and a 2.4 GHz census.** `RF > RF Suite` puts the
* **The board has a sound theme of its own.** `Config > Audio Config > Sound
* **Bruteforce remotes** — one row, which opens a type picker with the same six
* **The trigger button is per library**, not hard-coded to `Power`:
* **remote** sweeps every candidate of that trigger (`tv.ir` 295, `leds.ir` 70
* **Skip with the encoder.** While a sweep runs, rolling the wheel moves the


## vandeta-1.2 - 2026-10-22 (release)

Assets: `vandeta.bin`, `vandeta.bin.sha256`

* **MITM Attack actually works, and it is one page** — `WiFi > Wifi Atks > MITM
* **nRF Jammer: "Enchanted"** — the jammer's `TYPE` row cycles `Sequential`,
* **RFID > Field detector** — new page in the RFID menu. It finds a live
* **A new boot screen** — `Vandeta` in the largest font that fits, `V: 1.2`
* **The same gradient across the UI, with a switch** — the status-bar frame,
* **BLE Detector actually scans** — 1.1 shipped it with a "may not work
* **More internal DRAM for the radios** — six scratch buffers moved off internal
* **Wi-Fi scans are ~40 % faster** — a network sweep now takes **2.4 s** instead
* **Menus keep their place** — toggling a switch or finishing a text input no
* **Mirror and console presses are no longer dropped** — `nav`/`press` used to
* **Smaller pages** — `NRF24 > RGB Remote` is four rows (`Capture`, `Preset`,
* **EMV reader crash fixes** — four memory faults that could reboot the board on
**Browser flasher:** <https://axagt40.github.io/Vandeta/flash.html> — plug the


## vandeta-1.1 - 2026-10-20 (release)

Assets: `vandeta.bin`, `vandeta.bin.sha256`

* **A boot screen you can read** — the crown that closes the boot animation is
* **BLE Detector** — `Bluetooth > BLE Detector`. A live table of every device
  *New: it may not work properly yet.*
* **Universal Remote > AC — real brand remotes** — `Infrared > Universal
* **SubGHz Wardriver** — `RF > Wardriver`. Continuous capture of whatever the
* **BadUSB / BLE keyboard that iOS and macOS accept** — `Others > BadUSB & HID >
* **Developer Mode is one switch** — `Config > System Config > Developer
**Browser flasher:** <https://axagt40.github.io/Vandeta/flash.html> — plug the


## vandeta-1.0 - 2026-10-19 (release)

Assets: `vandeta.bin`, `vandeta.bin.sha256`

**The only firmware you need for the LilyGo T-Embed CC1101.**
**all credit for the firmware belongs to the Bruce project and its
---
* The image is pre-merged — one `write_flash` at **`0x0`**. Any other offset
* The board must be in console mode: `lsusb` shows **`303a:1001`**. If
* Flashing does not touch the SD card.
* **Developer Options — a real USB console.** Enable it in
  *Config → System Config → Developer Options*, then drive the board from a PC
* **Packet Monitor** — one dashboard fed by WiFi, BLE, nRF24 and Sub-GHz, with
* **Frequency Analyzer** — Flipper-Zero-style CC1101 analyser: coarse hop, 20 kHz
* **Universal IR remotes** — the Flipper IR database's TV, AC, fans, audio,
* **More radio work from JavaScript** — raw nRF24 capture (including the five
* **Attacks that work on protected networks** — ARP spoofing, DNS spoofing and
* **BadUSB, scriptable** — layouts, VID/PID, manufacturer/product strings and
