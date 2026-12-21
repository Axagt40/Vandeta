# Vandeta

**Bruce 1.16.1, retuned for the LilyGo T-Embed CC1101 Plus.**

<p align="center">
  <img src="site/img/crown-banner.png" alt="Vandeta" width="220">
</p>

[![Release](https://img.shields.io/github/v/release/Axagt40/Vandeta?label=release&color=blue)](https://github.com/Axagt40/Vandeta/releases)
[![Build](https://github.com/Axagt40/Vandeta/actions/workflows/PR_check.yml/badge.svg)](https://github.com/Axagt40/Vandeta/actions/workflows/PR_check.yml)
[![Board](https://img.shields.io/badge/board-LilyGo%20T--Embed%20CC1101-orange)](https://lilygo.cc/products/t-embed-cc1101)
[![Base](https://img.shields.io/badge/base-Bruce%201.16.1-blueviolet)](https://github.com/BruceDevices/firmware)
[![Licence](https://img.shields.io/badge/licence-AGPL--3.0-green)](LICENSE)
[![Discord](https://img.shields.io/badge/Discord-join%20the%20server-5865F2?logo=discord&logoColor=white)](https://discord.gg/dhPXgVerqD)

The T-Embed puts the **CC1101 and the display on one SPI bus**, so a radio
transaction that lands while the screen is being written comes back as noise and
stock Bruce's scans, sweeps and captures drop out on this board. Vandeta takes
the bus for a whole radio operation (`rf_spi_lock()` plus the matching `TFT_eSPI`
`busLock()`), parks sweeps between hops and uses an adaptive noise floor, so the
analyzer, the wardriver, the capture layer and the nRF24 tap repeat.

> **[Install](https://axagt40.github.io/Vandeta/flash.html)** ·
> **[Download 1.4](https://github.com/Axagt40/Vandeta/releases/tag/vandeta-1.4)** ·
> **[What's new in 1.4](https://github.com/Axagt40/Vandeta/releases/tag/vandeta-1.4)** ·
> **[Docs](https://axagt40.github.io/Vandeta/docs.html)** ·
> **[Discord](https://discord.gg/dhPXgVerqD)**

> **1.6-pre is the build to run; 1.5 is behind.**
> [Download 1.6-pre](https://github.com/Axagt40/Vandeta/releases/tag/vandeta-1.6-pre) ·
> [What's new in 1.6-pre](https://github.com/Axagt40/Vandeta/releases/tag/vandeta-1.6-pre)

1.5 is the newest official release and the flasher opens on it; 1.6-pre is the
newer pre-release. Release history: [CHANGELOG.md](CHANGELOG.md). The source
for every build is published in this repository, per release, from 1.4 onward.

Every screen below was captured from the board over USB, at 320 x 170.

| <img src="site/img/readme-main-menu.png" alt="Vandeta main menu on the T-Embed CC1101 Plus" width="320"> | <img src="site/img/readme-frequency-analyzer.png" alt="Frequency Analyzer holding 433.920 MHz" width="320"> | <img src="site/img/readme-wardriver.png" alt="SubGHz Wardriver menu: Start capture, Captures" width="320"> | <img src="site/img/readme-packet-monitor.png" alt="Packet Monitor fed by BLE advertisements" width="320"> |
|:--:|:--:|:--:|:--:|
| Main menu | Frequency Analyzer, 433.920 MHz | SubGHz Wardriver | Packet Monitor (BLE) |

| <img src="site/img/readme-console.png" alt="USB console: ui output listing the main menu" width="720"> | <img src="site/img/readme-infrared.png" alt="Infrared menu with IR Suite as the first row" width="320"> |
|:--:|:--:|
| Console readback: `ui` prints the menu it is on | Infrared, with IR Suite on top |

---

Vandeta is custom firmware for one board, the **LilyGo T-Embed CC1101**, built
on **[Bruce](https://github.com/BruceDevices/firmware) 1.16.1** — the
open-source ESP32 offensive-security firmware. It keeps Bruce's architecture,
menus and tools as its foundation and adds the tooling listed below on top of
them. Upstream credit and the AGPL-3.0 `LICENSE` are untouched, and the whole
upstream feature list still applies here (it is in
[`docs/UPSTREAM.md`](docs/UPSTREAM.md)).

> **All credit for the firmware belongs to the Bruce project and its
> contributors.** Vandeta would not exist without it.

---

## Why this exists

Vandeta is a Bruce fork for the T-Embed CC1101: everything Bruce does, plus a
full **USB console** that can drive and inspect the device from a PC - screens,
menus, files, radios, memory and JavaScript - with no WiFi, no reflash and no
extra hardware. It is one of several firmwares for this board; what it adds over
stock Bruce, and what that costs, is in
[docs/COMPARISON.md](docs/COMPARISON.md).

---

## What this actually does

* **MITM that survives modern clients.** The engine drops QUIC, suppresses
  IPv6/AAAA/SVCB answers and blocks 853, then restores the target's ARP entry on
  stop - a poisoned device is online again seconds after `mitm stop`, and what a
  client can still see is listed under *What this build does not do*.
* **One bus, one owner.** Every radio transaction holds `rf_spi_lock()` (plus the
  display's `busLock()`), sweeps park between hops and the noise floor adapts, so
  a screen repaint no longer shows up as a dropped capture.
* **A console instead of a reflash.** `ui`/`move`/`press`, `file`, `log`,
  `errors`, `display dump` and `js run` drive and read back the board over the
  USB cable - no Wi-Fi, no extra hardware.
* **A dev loop that fits the board.** `tune`, `patch`, `devflash` and `autotest`
  change a value or a code slot and verify it, and every build drops an ELF, a
  map, an app-only image and a build ID.

---

## Feature list

Thirteen things this build adds on top of stock Bruce 1.16.1. The long version,
screen by screen, is in [docs/FEATURES.md](docs/FEATURES.md).

* **USB console** - `ui`, `press`, `file`, `log`, `errors`, `display dump` and
  `js run` drive and read the board over the cable.
* **One bus, one owner** - every radio transaction holds `rf_spi_lock()`, so
  scans, sweeps and captures repeat while the screen repaints.
* **Frequency Analyzer** - coarse hop over the three CC1101 bands, 20 kHz fine
  pass, held readout, hit log.
* **RF Suite** - Field Meter, Packet Monitor, Bit Editor and Wardriver on one page.
* **SubGHz Wardriver** - hop, fast hop and wideband whole-burst capture, dedupe,
  identify and replay.
* **nRF24 layer** - capture with counters, census, jammer and the nRF24 tool set.
* **IR Suite** - learn, normalise, store, replay, plus a bit-level editor.
* **MITM hardening** - QUIC dropped, AAAA/SVCB suppressed, 853 blocked, ARP
  restored on stop.
* **WiFi suite** - airspace page, hop plans, handshake capture, DHCP starvation,
  beacon spam.
* **Netwar** - `WiFi > Attacks > Netwar` auto-hosts the lobby dashboard, lists
  every device with `ALL / MINE / OTHER` counts, and starts or stops its own
  cut together with every phone/laptop shard from the same button.
* **Backup & Update** - settings and card snapshot to SD, restore, and a firmware
  download over WiFi.
* **Ten UI languages, six keyboard layouts.**
* **Developer loop** - `tune`, `patch`, `devflash`, `autotest`, live JS reload.

## Hardware

| | |
|---|---|
| Board | **LilyGo T-Embed CC1101 Plus** |
| MCU | ESP32-S3, 16 MB flash, 8 MB PSRAM |
| Display | 320x170 landscape, encoder navigation |
| Radios | CC1101 Sub-GHz, nRF24 socket, WiFi, BLE |
| Notes | Runs on battery; the CC1101 and nRF24 are not simultaneous |

---

## Installing

**Fastest: the [browser flasher](https://axagt40.github.io/Vandeta/flash.html).**
Plug the board into a computer running Chrome or Edge, open that page and press
**Install**. It reads the newest release from GitHub, checks the image against
the release's SHA-256 and writes it at `0x0` — nothing to install on the
computer.

Or do it by hand: the image is **pre-merged** (bootloader + partition table +
app), so it is one `write_flash` at offset **`0x0`**. Download it from the
[latest release](https://github.com/Axagt40/Vandeta/releases/latest) —
`vandeta.bin` — together with `vandeta.bin.sha256`.

```sh
# 1. verify the download
sha256sum -c vandeta.bin.sha256

# 2. flash it (board in console mode: lsusb shows 303a:1001)
# keep 115200: a 921600 write stopped part-way on this board during testing
esptool.py --chip esp32s3 --port /dev/ttyACM0 --baud 115200 \
    write_flash 0x0 vandeta.bin
```

* **Wrong offset bricks the boot** — the merged image always goes to `0x0`.
* Windows: replace the port with `COM5` (or whatever Device Manager shows).
* No `/dev/ttyACM0` on Linux, but `lsusb` shows `303a:1001`? The `cdc_acm`
  driver is not loaded: `sudo modprobe cdc_acm`.
* `303a:0002` instead of `303a:1001` means the board is in USB Mass Storage mode.
  Leave it on the device before flashing.
* Clean install (wipes saved settings): `esptool.py ... erase_flash` first.
* Flashing this image does **not** touch the SD card.

The boot screen is drawn in your UI colour (Settings → Display & UI → UI Colour),
so it matches the rest of the theme.

---

## Using it from a PC

Turn on **Config → System Config → Developer Options**, then talk to the board
over the same USB cable:

```sh
# what is on the screen right now
ui
# press a key and read the screen you land on
ui down
ui select
# card and system
ls /                   storage free sd        mem        sys
file read /bruce.conf  md5 /bruce.conf         errors     proc
# script layer, live
js run /BruceJS/yourscript.js
livepatch apply hello console.log('hi')
# application-layer interception, headlessly
dnsinject status && htmlint status
```

The console boots in plain text and only switches modes when asked, so a
mis-typed command can never leave the board in an unusable state.

---

## Building from source

`pio run -e lilygo-t-embed-cc1101`, PlatformIO Core 6.1.19+, and the merged
image goes to the board at `0x0`. Toolchain versions, the merge step and the
flash command are in [`BUILD.md`](BUILD.md).

## Community

Questions, builds and feedback: **Discord** — <https://discord.gg/dhPXgVerqD>

---

## Verified on the board

Every count quoted in this README was measured on the flashed image; the full
record, per script and per board run, is in [docs/VERIFIED.md](docs/VERIFIED.md).

## What this build does not do

* A resolver learned only from stateful DHCPv6 is not retired with a Router
  Advertisement; its IPv6 DNS queries are answered over IPv6 once the board
  claims the address the client sends them to. iOS and stateful-DHCPv6 networks
  are untested.
* The DoH reset needs the TLS SNI, so ECH and DoH-by-IP stay invisible.
* Android Private DNS in strict mode shows a notification when 853 is blocked.
* The HTTPS endpoint presents a fixed self-signed identity, so a strict client
  warns; it cannot be made a trusted certificate for arbitrary hostnames.
* A target that changes its MAC is followed once the board's neighbour table
  learns the new address; a client that never answers the board's ARP probe can
  still be missed. The ARP pair is pre-warmed, so the first run after a reboot no
  longer needs a warm victim cache.
* Resolver answers use the `mitm.dns_ttl` tunable (default 5 s, maximum 300 s),
  so a client may keep the board's answer until that TTL expires after
  `mitm stop`; stopping forces TTL 0 on answers still queued.
* The BLE MITM relay proxy is not implemented; PEAP stays the passive subset.
* The CC1101 and the nRF24 cannot demodulate 802.11 - there is no client list,
  probe or deauth from either one.
* The audio modem is transmit-only: `modem recv` says RX is not implemented. The
  board's SPM1423 microphone is real and drives `Others > Microphone` (spectrum
  and recording); the modem simply has no FSK demodulator for it yet.

---

## Credits and licence

* **Bruce** — <https://github.com/BruceDevices/firmware> (upstream:
  <https://github.com/pr3y/Bruce>). Vandeta is built on Bruce 1.16.1; the
  firmware is Bruce's work, and the upstream feature list, device support and
  documentation in `docs/UPSTREAM.md` are its authors'.
* Licence: **AGPL-3.0** (`LICENSE`), third-party notices in `THIRD_PARTY.md`.
* **Vandeta™** is an unregistered trademark of the project - the name and
  crown artwork are not covered by the code licence (`TRADEMARK.md`).

## Attribution

If you use Vandeta in another project, credit it in your README:

> Based on Vandeta™ by Axagt40 - <https://github.com/Axagt40/Vandeta>

That line is a **request**, not an extra licence condition (`ATTRIBUTION.md`);
`TRADEMARK.md` covers the name and the crown.

---

## About the upstream project

* **Upstream:** [Bruce](https://github.com/BruceDevices/firmware) (originally
  [pr3y/Bruce](https://github.com/pr3y/Bruce)), AGPL-3.0.
* **What Vandeta keeps:** every Bruce menu, app, radio and script API - nothing
  was removed.
* **What Vandeta changes:** the CC1101 bus lock, the USB console, the IR Suite
  and the nRF24 capture layer - [`docs/DIFFERENCES.md`](docs/DIFFERENCES.md).
* **What stays upstream:** Bruce's full feature list, the 18-row device table,
  its acknowledgements and its disclaimer are kept verbatim in
  [`docs/UPSTREAM.md`](docs/UPSTREAM.md).
* **Credit:** the firmware is Bruce's work and its authors'; Vandeta is the layer
  on top.

---

If this is useful on your bench, a star on the repository helps other people
find it.
