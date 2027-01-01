# Changelog

One entry per published release, newest first. The full notes with the image
digest stay on the release page.


## vandeta-1.7-pre - 2026-12-28 (pre-release, updated 2027-01-01)

`vandeta.bin` 5,477,664 B, sha256
`ee1f642c5ec915fa232124918611c779fa025a963a2165709155a1b51a850744`; app image
5,412,128 B, sha256
`246dba044819b377ed3260d941b7e8574f1c37f02d3f172f0a47eac4be2ae11f`; build
`nogit-20270101-161624`. Notes on the release page.

- Dual Boot: `Config > Dual Boot` and `dual` / `dual set <0|1>` inspect and
  switch the `app0`/`app1` OTA slots, with a `VNDIMG1` version/build marker for
  a non-running slot.
- Developer Options: `Remove Jam Timeout: ON/OFF` sets the jammer safety
  timeout to 0 or 30000 ms.
- Pre-release: more 1.7 features will be added before it goes official.


## vandeta-1.6 - 2026-12-21 (official, updated 2026-12-28)

`vandeta.bin` 5,472,096 B, sha256
`722c8e267e933287b54f9bc2062d5347de2092f18da0a7fd2f351ca10dcd7a24`; app image
5,406,560 B, sha256
`956b5b1d750f62263542bafb920b43608962f316bda7326e228b42cde79f0a2e`; build
`nogit-20261228-001730`. Notes on the release page.

- IPv6 DNS, HTTPS MITM pages up to 6 KB, console BLE spam, aimed nRF24 carrier
  and a WiFi 1/6/11 jammer list.
- WebUI background mirror, working sub-GHz receive, nRF24 jammer/waterfall and
  proximity view, Wifi HID single server with `usbreset`, shared DS4 BadUSB and
  `usb exit`.
- AutoClicker HOLD, power/LED fixes, stable Wi-Fi and updates, `selftest`.
- Session log/bundle, position sources, nRF24 HID injector, sub-GHz relay and
  gated recorder, WiFi PMKID/harvest, BLE clone and IR loopback.
- IR Read saving, IR loopback order, cue quality and pitch, live console UI
  pages, configurable jammer safety timeout.
- Low-RAM fix for BLE and the updater: MITM and NetCut tables now allocate from
  PSRAM on first use, leaving 79.7 KB internal DRAM free at boot.


## vandeta-1.6-pre - 2026-12-05 (pre-release, updated 2026-12-08)

`vandeta.bin` 5,383,680 B, sha256
`6d2506b978de36c06962c8d62cd17abab2490478642ad5846f7e131e60b407b7`; app image
5,318,144 B, sha256
`4022d4d2cf29bcd3959f94dc48fa9876581704b4b8ca740959f4a17f6d08845f`; build
`nogit-20261208-172630`. Notes on the release page.

- IPv6 DNS in the MITM engine, including the Neighbor Advertisement claim that
  makes the query reach the board and extension-header chains.
- HTTPS MITM pages up to 6 KB, BLE spam from the console, an aimed nRF24
  carrier and a WiFi 1/6/11 jammer list.
- The update prompt names the release build, and build paths are kept out of
  the image.
- A console command that draws on the panel no longer reboots the board (SPI
  transaction ownership).
- `wifi off` no longer deinitialises a station-only driver, so the Wi-Fi page
  opens without the `Low RAM` gate.

## vandeta-1.5 - 2026-11-30 (official)

`vandeta.bin` 5,356,592 B, sha256
`b241e45fa41aeeb0f2f7eefc46241d9040c271b70e9d7d90b5fed23c5f48a687`; app image
5,291,056 B, sha256
`6d3886c4291bdcf3f5b18b7926415719cf8d2c4a0fd9c3d5a01fc131f7e688d4`; build
`nogit-20261202-204735`. Notes on the release page.

- Jammer safety timeouts are back: the nRF and RF jammers stop after 30 s.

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
