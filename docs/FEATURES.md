# Vandeta feature list

Everything here is in Vandeta and **not** in stock Bruce. Bruce's own menus,
apps, radios and script ecosystem are unchanged and still present - this is the
extra layer on top of them.

Everything below is in Vandeta and **not** in stock Bruce. Bruce's own menus,
apps, radios and script ecosystem are unchanged and still present — this is the
extra layer on top of them.

<details>
<summary><b>USB console — Developer Options</b></summary>

* One `Developer Mode` switch (`Config > System Config > Developer Options`)
  arms the console and the speed profile together.
* `ui`, `ui watch`, `move up|down|left|right|nextpage`, `press ok|back` drive the
  menus and print the screen you land on, including pages that build a local
  option list (Config, System Config, WiFi, Bluetooth, Files, Others).
* A line editor with **Up/Down command history** (16 entries), Tab completion,
  Backspace and Ctrl-C/U/L, and command echo in **2-3 ms** — the console behaves
  like a shell, not a one-line pipe.
* `file read|write|list|delete|stat`, `log show|clear|on|off`, `errors`,
  `help <command>`.
* `usbdebug status|proto|on|off`, hot reload and live update rows in the menu,
  and a framed binary protocol for reliable transfers over the same cable.
* `livepatch apply <module> <code>` reloads the JavaScript layer without a
  reflash; `liveboot enable|disable|status` runs a script at boot.
* The developer loop is console-side too: `tune list|get|set|reset|save|load`
  edits the range-checked values live, `patch <name> <index>` selects an RF scan
  / IR repeat / nRF capture variant, `patch apply|revert|clear|journal` drives
  the A/B code overlay, `devflash begin|chunk|end|status` writes an app-only
  image, and `autotest` runs the board's own checks.
* `battery`, `buttons`, `clock` and `uptime` report one thing each, so a script
  can read the board's state without parsing a banner.
* `display ring on|off` and `display dump` inspect what a screen actually drew.
* The error ring collects ESP-IDF, Arduino `log_x()` and plain `printf()` /
  NimBLE lines in one place.
* Commands answer as they run, and switching Developer Mode off releases the
  console's queues, watches and RX buffer so the firmware is as light as a stock
  build.

</details>

<details>
<summary><b>Sub-GHz / CC1101</b></summary>

* **Working CC1101 RF.** The radio shares the display's SPI bus, so Vandeta
  serializes every radio transaction against the display (`rf_spi_lock()`),
  parks sweeps between hops and uses an adaptive noise floor. Scans, reads,
  spectrum, the analyzer and the wardriver all run reliably.
* **Frequency Analyzer** — Flipper-style: coarse hop over the three CC1101
  bands, 20 kHz fine pass, big held frequency readout, last three hits, RSSI
  meter, and a log page with sort (`OK`) and scroll.
* **RF Suite** (`RF > RF Suite`) is the sub-GHz toolbox on one page: Frequency
  Analyzer, Field Meter, Packet Monitor, Bit Editor and Wardriver.
* **Bit Editor** (`RF > RF Suite > Bit Editor`) edits a pulse train as 0/1 bits:
  load or type the string, set `TE` (50-5000 us) and `Repeat` (1-40), flip a
  single bit, and the console `rfbits` verb re-modulates the whole string (the
  row label only has room for its beginning; `rfbits show` prints it all).
* **SubGHz Wardriver** — whole-burst capture (256 pulses, streamed straight to
  the card) in three modes: **Hop** (433/315/868/915, 400 ms), **Fast hop**
  (same bands, 120 ms, dwell re-armed from the end of each burst) and
  **Wideband** (parked on one centre with the 812.5 kHz filter, squelch-opened,
  bursts capped at 2 s). A capture the receiver lost pulses through is deleted
  and counted as `chopped`, never replayed. Duplicate window, short-pulse noise
  rejection, a captures browser, verbatim replay and one-pass
  `Identify & save` to a `_dec.sub`.
* `subghz rx <seconds>` listens for a timed window; `subghz wardriver
  capture|list|identify|identifyall|replay|status|mode|selftest` drives the
  wardriver from the console.
* Replay follows the signal's own length (up to 30 s), and an oversized capture
  is refused with a clear message.

</details>

<details>
<summary><b>nRF24 (2.4 GHz)</b></summary>

* **Raw Capture** (`NRF24 > Raw Capture`) receives in the
  **pseudo-promiscuous** configuration — CRC off, auto-ack off, the shortest
  address width and degenerate noise addresses on all six pipes — so a 2.4 GHz
  remote can be captured by address-agnostic listening.
* Capture 3 s on the current channel or **hop 0-125**, **RGB remote capture**
  with presets (MiLight RGBW, CCT, RGB+CCT, RGB, FUT020), set capture channel,
  frequency range, promiscuous on/off and data rate (1 Mbps / 2 Mbps /
  250 kbps).
* **Channel scan** (126 channels with an activity level), **Multi-freq detect**
  (dual-frequency remotes), **Frequency analysis**, capture list, save/load
  profiles, **Replay capture** and **Analyze packet** (length, unique bytes,
  bit transitions, byte range, repetition, code length, kind).
* Live progress screen with `Press BACK to stop`; only Back aborts.
* Console: `nrfcap` / `nrf`
  `info|init|promisc|channel|rate|power|freqrange|scan|capture|capch|lock|rgb|multifreq|profile|profiles|repeat|list|replay|save|load|analyze`.
* JavaScript: `nrf24.captureRaw`, `replayRaw`, channel scan, multi-frequency
  detection, signal analysis, save/load and the raw receive/send bindings.
* Capture buffers are allocated from PSRAM, keeping ≈36 KB of internal DRAM
  free for WiFi and BLE.

</details>

<details>
<summary><b>Packet Monitor</b></summary>

* One dashboard fed by **WiFi, BLE, nRF24 and Sub-GHz**, opened from each of
  those menus with its own radio preselected.
* Filters (radio, type, MAC-OUI, channel, text, only-new), counters per radio
  and per type, packets/sec, busiest channel, CSV export and PCAP export of the
  captured WiFi frames, pause, change source and clear.
* All four taps capture live on this board: WiFi, BLE, nRF24 and Sub-GHz.

</details>

<details>
<summary><b>BLE</b></summary>

* **BLE Detector** — live table of advertisers with Apple Continuity types
  decoded, distance estimate, paging, hold and clear.
* **BLE Attacks** (`BLE > Attacks > BLE Atks`) — **BLE Cadence** (a detection
  pass that reports what it hears), **Pairing Storm** (connect + pair, or
  connect only), **BLE Flood** (20 s of rotating advertisements: funny names,
  Rickroll, random names or a custom one) and **Auth Capture** (8 s of pairing
  capture, saved as `/BruceBLE/auth_<addr>.key`).
* **BLE Suite** v3.1 (`BLE > Attacks > BLE Suite`) — vulnerability scanning, HID
  and DuckyScript attacks, FastPair and HFP exploits, audio attacks, a BLE
  sniffer and a Samsung/model database, in the IR Suite's gradient chrome.
* **Capture & Replay** with a live packet counter and Back-to-stop.
* JS GATT client (connect, services, characteristics, read/write/notify) and the
  capture/replay bindings, plus headless advertisement spam.
* BLE bring-up, teardown and the memory guard keep internal DRAM available, and
  a WiFi feature frees BLE memory first — so BLE tools start cleanly even after
  another radio has been used.

</details>

<details>
<summary><b>Infrared</b></summary>

* **Universal Remote** — the Flipper IR database's TV / AC / fans / audio /
  projectors / LEDs libraries (2,858 codes, shipped on the card under
  `/infrared/Universal/`), sweep-per-button with pause and cancel.
* **IR Suite** — `Infrared > IR Suite`, the Vandeta IR Suite 1.1. It is built
  into the firmware image, so the row works with no SD card and there is
  nothing to copy. One **Bruteforce remotes** row asks which kind of remote
  first — the same six types the Universal Remote offers (TV, AC, Fans, Audio,
  Projectors, LEDs) — and then offers three sweeps for that type: **brand**
  (each per-model `.ir` of one make), **remote** (every candidate code in the
  type's library) or **family** (one code per protocol+address family). It
  locks and slowly replays the last ten codes when the device reacts, saves the
  identified one as a `.ir` remote in `/BruceIR` (so IR > Custom IR lists it
  with the recorded remotes) with every button the library holds, and runs
  BadUSB-style `.txt` payloads (`UP`, `DELAY 300`, `OK`) against that remote.
  Also drives a saved remote as a keypad and mirrors an image/video to a DLNA
  or Cast TV. The same library is exposed to scripts (`ir.universalList`,
  `universalSend`, `universalFamily`, `ir.transmitButton`).
* **Learn & normalize** (`IR Suite > Learn & normalize`) — records one waveform
  from a real remote, models it against a single `te`, snaps the jittery
  durations onto that model, names the protocol when the decoder knows it and
  saves a portable `.ir`; durations the model cannot explain are kept literal
  rather than bent into shape.
* **Brand AC remotes** for twelve makes, sending a full state frame (power,
  mode, 16–30 °C, fan).
* Hand-written encoders for RCA and NEC42, protocols the ESP32 IR library lacks.
* Button lists build in one pass, so a category opens immediately and the
  sweep's progress bar is sized before the first code is sent.
* TV-B-Gone and the universal sweep share one pause/cancel policy.
* `ir uni list|buttons|send`, `ir ac list|send`, `ir rx <seconds>`; GPI02 is
  claimed before use and the LED is switched off afterwards.

</details>

<details>
<summary><b>WiFi</b></summary>

* **Netwar** - `WiFi > Attacks > Netwar` starts the `Grandmas-biscuits` AP and
  dashboard automatically, lists the lobby's devices like the phone live view
  and shows compact `ALL / MINE / OTHER` target counts. It joins the lobby
  like the phones: its own Start/Stop, or one from any other device, starts or
  stops the board's NetCut cut and every phone/laptop shard together. The
  laptop/phone cutter is in [`netwar/`](../netwar/).
* ARP spoofing, DNS spoofing and HTTP interception/modification that reach
  WPA2/WPA3 clients (the frames go out on the encrypted station link).
* **MITM Attack** runs a whole interception attack from the keypad: pick the
  network, the target (`All devices` or one host from the ARP scan) and one
  payload, then Start. The engine answers the target's TCP handshake itself, so
  a poisoned client reaches the payload's page with no other listener running.
  Back stops the attack and **restores every ARP mapping**, so a victim is never
  left cut off.
* **Plaintext HTTP on any port**, and **HTTPS on :443** through a built-in
  self-signed TLS endpoint, so an `https://` visit gets the same redirect or page
  after the browser's one-time certificate warning. QUIC is dropped and IPv6 /
  SVCB answers are suppressed, so a dual-stack or HTTP/3 client falls back to the
  intercepted path instead of bypassing it.
* A **live event feed** on the run screen — `+4s 192.168.1.107 redirected
  example.com`, `attack started against <network>`, real client and host names —
  instead of a counter table.
* The payload, `/BruceSpoof/mitm.txt`, is the JS MITM API in plain text — `page`
  (200 + HTML), `redirect` (302), `dns` (answer lookups), `target` and up to
  three chained `fallback` lines (e.g. DNS at 10 s, then a 302 at 25 s, each
  only while no request has been caught). A `.html` payload is just `page *`
  with that file; a page must fit one ethernet frame. `dns` answers accept
  `gateway` or `this`, resolved on each query, so a payload loads before the
  board has joined a network. A ready-to-use `/BruceSpoof/test.mitm` (page
  `html/test.html`) proves the whole path without any external site.
* **Counter-Surv** (`WiFi > Attacks > Counter-Surv`) — the blue-team dashboard on
  the attack page: deauth, evil-twin, KARMA, ARP and Remote ID events plus BLE
  address rotation, so an attack in progress is visible while it runs.
* **EAPOL Harvest** in `Target Atks` — watches a client's own EAPOL frames during
  authentication, prints the identities it saw, and says plainly when no 802.1X
  client appeared.
* **DHCP Starvation** in `Target Atks` — drains a VLAN's DHCP pool so new clients
  cannot get an address; `moreatk dhcpstarve` runs it from the console.
* Evil-twin captive portal that refuses with a readable error when DMA memory is
  short.
* Headless, deadline-bounded attacks so scripts can run them; `moreatk` verb,
  plus `mitm` (and the older `dnsinject` / `htmlint`) for the MITM engine.

</details>

<details>
<summary><b>BadUSB / HID</b></summary>

* `HID Settings` menu: USB footprint (VID, PID, manufacturer, product,
  serial), keyboard layout (extra layouts and custom import/export), HID device
  type, attack timing, payload manager, show output.
* Payloads keep typing past characters the active layout cannot express.
* `Apple/BLE Patch` and `BadBLE Name` in the same menu, so the BLE keyboard is
  listed by iOS and macOS and pairs Just Works.
* `badusb config|set|layout-import|layout-export|layout-copy|mouse|click`.

</details>

<details>
<summary><b>JavaScript API</b></summary>

* `arpSpoof`, `dnsSpoof` and `httpInterceptor` for the MITM engines.
* `wifi.injectPacket`, `sendRaw80211`, `captureStart`, `captureStop`,
  `getCapturedPackets`, `packetInfo`, `injectDns`, `injectHttp`,
  `injectHttpRedirect`, `injectHtml`, `portal`, `setPromiscuous`.
* BLE GATT client plus advertisement capture/replay and headless spam.
* `nrf24.captureRaw`, `replayRaw`, channel scan, multi-frequency detect, signal
  analysis, save/load, `receive`/`send` and the radio settings.
* `scriptFolder.create|list|load|run|close|isRunning|getAllScripts|stop|kill`,
  with `setShared`/`getShared` for passing state into a background job.
* `ir.transmitRaw`, `subghz.scan`, `storage.exists|size|copy`,
  `serial.available|read`.
* Bindings are pinned against the interpreter's moving GC, so scripts can build
  containers safely.

</details>

<details>
<summary><b>Files, storage and settings</b></summary>

* `md5`, `crc32`, `cat` and `storage read` stream in 512-byte chunks — any file
  size, with a flat 512-byte buffer.
* `file read|write|list|delete|stat` with paths resolved against the console's
  working directory.
* Persisted settings in `bruce.conf`: the Developer Mode switch, the protocol
  preference, the whole BadUSB footprint and the Wardriver frequency, duplicate
  window, minimum pulse count and band hop — all validated on load, so a
  hand-edited or truncated config cannot break a boot.

</details>

<details>
<summary><b>Menus and navigation</b></summary>

* The root menu is a **3x3 launcher grid**: every page gets a tile with its own
  icon and label, nine tiles per page, with the page counter (`1/2`) in the strip
  under the grid. The selected tile is the gradient plate itself; the others keep
  the background plate with a gradient edge, so the selection reads at a glance.
* The status strip carries the clock (or the version before a clock is set), the
  SD / GPS / WiFi / WebUI / BLE / WireGuard icons, the charge state and the
  battery; the frame and its separator sit on the same splash ramp as the rest
  of the chrome.
* Breadcrumb path (`WiFi > Wifi Atks > Target Atks`), `n/total` counter and a
  scrollbar on long lists, plus an encoder hint bar (`TURN` / `SEL` / `BACK`).
* Capture screens show live progress and `Press BACK to stop`; only Back aborts,
  and presses queued during a capture are dropped before the result screen.
* `ui` / `nav` report the menu that is on screen, so a host can mirror and drive
  the device blind.

</details>

<details>
<summary><b>Board support and memory</b></summary>

* The CC1101 and the display share one SPI bus; a `TFT_eSPI` bus lock
  (`busLock()` / `busUnlock()`) lets the RF layer take the bus for a whole radio
  operation.
* nRF24 capture buffers are allocated from PSRAM, keeping ≈36 KB of internal
  DRAM free for the radios.
* `RFID > Read 125kHz` is wired to the UART pins (`RFID125_RX/TX`); the Plus has
  no 125 kHz antenna of its own, so it needs an RDM6300-class module on them.
* The WiFi tap brings the radio up directly and releases the driver when it
  closes.
* Starting a WiFi feature first frees BLE, the web UI and stale captures, and
  the BLE guard checks the full ~56 KB a bring-up needs.

</details>

<details>
<summary><b>Diagnostics and reliability</b></summary>

* Radio bring-up is memory-guarded: WiFi, BLE and the CC1101/nRF24 taps check
  the internal DRAM and DMA they need, release the other radio first, and fail
  with a readable message instead of a reboot.
* Large feature tables live in PSRAM and are allocated on first use rather than
  held in internal DRAM for the whole boot: the MITM engine's slot/flow/L4/frame
  buffers, target/pair tables, capture ring and the NetCut device table. That
  leaves the internal heap for BLE bring-up and the updater's TLS handshake.
* Long files hash, print and copy in bounded chunks, so a large file cannot
  exhaust the heap or wedge the console.
* Screen mirroring is safe to start/stop repeatedly, and `display dump` copies
  its log on the heap so a long dump cannot overflow a stack buffer.
* `i2c scan`, `proc`, `mem` and `sys` answer in one line per item, which makes
  them usable from a script.

</details>

<details>
<summary><b>Build and release</b></summary>

* The source is published in this repository, under **AGPL-3.0** — the same
  licence as upstream Bruce. `main` is the build tree, laid out the way
  upstream is: `src/`, `boards/`, `lib/`, `sd_files/` and `platformio.ini` at
  the root, with the flasher site in `site/`. Everything the image is built
  from is here, and the source is published with each release from 1.4 onward.
* Every released image is one merged file &mdash; bootloader + partition table
  + app &mdash; written at `0x0` and checked against its published SHA-256.
* Every build also writes its ELF, map and app-only image beside the merged one,
  and `info` / `sys` print the build ID. The A/B code overlay lives in a 64 KB
  `vndpatch` partition mapped twice, so a patch applies and reverts without a
  reflash.
* The universal IR libraries ship in the 1.3 SD pack and on the card under
  `/infrared/Universal/`.
* Firmware internals keep Bruce's names — `/BruceJS`, the `bruce` verbs, the
  VndtNet AP — with AGPL-3.0 and upstream credit unchanged.

</details>



<details>
<summary><b>Dual Boot — two OTA slots (1.7 pre-release)</b></summary>

* The 16 MB partition table carries two application slots, `app0` (`ota_0`)
  and `app1` (`ota_1`). `Config > Dual Boot` lists both with their firmware
  version, marks which one is running and which one boots next, and switches
  boot to the other valid slot (otadata via `esp_ota_set_boot_partition`) and
  reboots. Selecting the running slot cancels a pending switch instead of
  rebooting.
* A slot with no readable application image is shown as `empty` and refused.
  Selecting a slot never overwrites it: OTA updates still install into the
  inactive slot, and the other firmware stays bootable from this page.
* Console: `dual` / `dual status` prints the slots, addresses, sizes, versions
  and flags; `dual set <0|1>` sets the next boot slot without rebooting.
* Each build embeds a `VNDIMG1` identity block (version and build id) in its
  flash read-only data, so the Dual Boot page can name a slot that is not
  running. Images built before this tag fall back to `valid` / `empty`.

</details>

<details>
 <summary><b>1.6 feature set — 2.4 GHz depth, session export, sub-GHz relay</b></summary>

* **nRF24 HID injector (MouseJack class).** PTX send with a shipped protocol
  table for Logitech Unifying, Microsoft, Dell and Lenovo dongles (address
  source, data rate, payload width, HID report layout): `nrf24 jack scan
  [sec]`, `nrf24 jack send <proto> "<text>"`, `nrf24 jack key <proto> <hex>`,
  `nrf24 jack media <proto> <mute|volup|voldown|play|next|prev>` and
  `nrf24 jack list`. Scan learns the dongle address from the ESB preamble and
  fingerprints Microsoft and Logitech frames; injection runs on the NRF24
  without pairing. Existing MouseJack menu page unchanged.
* **Correlated multi-radio session log + bundle.** One monotonic `millis()`
  timeline (t_ms never goes backwards) with columns
  `t_ms,source,channel,rssi,lat,lon,alt,label,text` appended from WiFi, BLE,
  nRF24 and Sub-GHz taps into a 512 KB PSRAM buffer (byte-capped, dropped rows
  counted). `session start [label]`, `session stop`, `session bundle`,
  `session status`. A mid-run ESC from Packet Monitor flushes the log; `bundle`
  writes `session.log`, `settings.json`, `build.txt`, `bruce.conf` when
  available, every capture recorded during the run under `captures/`, and a
  `manifest.sha256` in `sha256sum -c` format. Menu row: Others > Session Log.
* **nRF24 channel waterfall + RSSI proximity.** 126-channel occupancy waterfall
  sampled at ~12 fps (`nrf24 water [sec]`, menu NRF24 > Waterfall) and a
  per-address proximity bar (`nrf24 prox <addr> [sec]`, menu NRF24 > Prox RSSI)
  that plays the rising tracker cue on the selected talker. Waterfall uses the
  existing census/nRF24 engine and does not allocate a new DRAM buffer.
* **Sub-GHz cross-band relay.** `subghz relay <from> <to> [reps]` (and
  RF > RF Suite > SubGHz Relay) captures one full RMT burst on the source band
  and retransmits it on the destination band (433/315/868/915 MHz family) for
  the requested repeat count, saving the source burst as `.sub`. A capture
  buffer seam hit is refused instead of sending a chopped burst. TX
  configuration runs under `rf_spi_lock()` (which also holds the TFT bus lock).
* **RSSI-gated recorder.** `subghz recgate <thr> <sec>` and RF > RF Suite >
  RSSI Recorder record only bursts above adaptive noise floor + N dB, with an
  RSSI pre-roll window so the burst head is kept intact (RMT starts at the first
  edge). Files go to `/BruceRF/rec_*.sub`; accepted/rejected/floor counts are
  reported.
* **PMKID capture + handshake harvester.** `wifi pmkid <bssid>` passively
  captures the AP’s EAPOL M1 and writes hashcat 22000 `WPA*01*...` form to
  `/BrucePCAP/pmkid_<bssid>.22000`; `wifi harvest <bssid>` deauths, watches,
  verifies M1+M2 (nonces and MIC present), writes `WPA*02*...` and stops on the
  first valid capture. Menu row: WiFi > Attacks > PMKID / Harvest.
* **Position input, three optional sources.** `pos manual <lat> <lon> [alt]`,
  NMEA-0183 GGA/RMC over the console (`pos feed [line]` and `pos status`), and
  NMEA on the QWIIC port on GPIO 17/18 polled at 1 Hz with the I2C bus
  acquired and released on every read (`pos i2c on|off`) so the PN532 / Field
  detector is not starved. No source is required; with no source position
  columns stay empty and every other tap logs normally. Menu row:
  GPS > Position Source.
* **BLE advertisement clone.** `ble capture [sec]` then `ble clone <index>
  [rot] [sec]` advertises the captured payload verbatim with its fixed address
  or a rotated random-static address (menu Bluetooth > Tools > BLE Clone).
* **IR loopback check.** `irnorm save` re-transmits the normalized waveform
  and re-receives it; a timing mismatch refuses the save instead of writing a
  broken code. If the board has no TX->RX echo path the save is marked
  unverified instead of blocking the learned code. IR Read saves the decoded
  capture directly, as before. Standalone `ir loopback [timeout]` and
  IR > IR Loopback report PASS/FAIL. Menu row: Infrared > IR Loopback.
* **Bench constraints.** New buffers are allocated from PSRAM; each feature
  prints `mem <feature> before/after internal=... psram=...` lines and leaves
  internal free heap unchanged after exit. Normalization stores its snapped
  waveform in PSRAM. Existing jammer behaviour and the Enchanted map are
  untouched. Every feature has a menu row, a console verb group and a `t53`
  test (`FREEBUFF/tests/t53_v16_features.py`). Hardware-only acceptance cases
  (real Unifying receiver, real AP PMKID, phone BLE clone, QWIIC GPS, RF
  remote, physical IR loop) depend on those devices being present.

</details>


---
