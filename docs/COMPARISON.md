# Vandeta against stock Bruce

Both run on the LilyGo T-Embed CC1101 Plus. Stock Bruce is the base: every menu,
radio, app and script in it is still here. This page is only the difference.

| | Stock Bruce 1.16.1 | Vandeta 1.5-pre |
|---|---|---|
| Radios while the screen redraws | the CC1101 shares the display's SPI bus, so a radio transaction that lands during a repaint is lost | every radio operation holds `rf_spi_lock()` and sweeps park between hops, so a repaint cannot swallow a capture |
| Driving it from a PC | serial console with a few verbs | `ui`/`press`/`move`, `file`, `log`, `errors`, `display dump`, `js run`, `tune`, `patch`, `devflash`, `autotest` |
| Firmware update | flash over USB | `Backup & Update` downloads and verifies a release over WiFi; installing still needs the USB flash (no OTA slot) |
| Settings and files | USB flash or card access | snapshot both trees to `/backups/<stamp>/` on the card and restore them from the panel |
| MITM | poisoning plus a portal | QUIC dropped, IPv6/AAAA/SVCB suppressed, 853 blocked, ARP entry restored on stop |
| Sub-GHz toolbox | scan, record, replay | Frequency Analyzer, Field Meter, Packet Monitor, Bit Editor, Wardriver with three capture modes |
| Language | English | ten UI languages (menu text), six keyboard layouts |
| Themes | one-glyph root page | the launcher grid themes the same way, and a theme that cannot fit degrades to colours only |
| Doing the build loop | rebuild and reflash | `devflash` app-only upload, live JS reload, `tune`/`patch` without a rebuild |

## What it costs

* **One board.** Other ESP32 builds are in `boards/` and untested here.
* **No OTA install.** The partition table has one factory slot, so a download
  still ends at "flash it over USB".
* **Upstream lag.** Vandeta tracks Bruce 1.16.1; Bruce's newer features have to
  be merged by hand.
* **English across the hand-drawn pages.** The wardriver, analyzer, jammer and
  IR Suite paint their own text; only renderer-based menus follow the language
  setting.
* **RAM.** BLE attacks with WiFi associated leave roughly 17 KB of internal heap;
  no crash was seen, but it is the tight window.
* **A fork is a promise.** The upstream README, device table and credit stay
  intact, and the AGPL-3.0 licence is unchanged.

## Choosing

Pick stock Bruce for the widest board support and the newest upstream features.
Pick Vandeta if the board is a T-Embed CC1101 and the work is radio capture,
console-driven testing, or a repeatable dev loop on that one device.
