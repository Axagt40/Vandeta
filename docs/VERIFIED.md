# Verified on the board

Each entry was measured on the flashed image, not inferred from a build.
Test scripts live in [`tools/tests/`](../tools/tests/).

## Provenance of the PR #1 board checks

All rows were measured on a **LilyGo T-Embed CC1101** (ESP32-S3, 16 MB flash,
8 MB PSRAM) running a build based on **Bruce 1.16.1**. The 1.4 image was
`nogit-20261116-131627` (4,993,424 B, sha256 `db660ae63353...`); the 2026-11-25
image was `nogit-20261125-212403` (5,156,112 B, sha256 `15aaec874ad3...`).

| Test | Date | Board | Base | Result |
|------|------|-------|------|--------|
| `t26_mitm_menus.py` | 2026-11-16 (re-run 2026-11-25) | T-Embed CC1101 | Bruce 1.16.1 | 36 pass / 0 fail / 0 skip |
| `t50_ble_attacks.py` | 2026-11-16 | T-Embed CC1101 | Bruce 1.16.1 | 32 pass / 0 fail / 0 skip |
| `t45_patch_overlay.py` | 2026-11-16 | T-Embed CC1101 | Bruce 1.16.1 | 35 pass / 0 fail |
| `t48_tasks.py` | 2026-11-16 | T-Embed CC1101 | Bruce 1.16.1 | 21 pass / 0 fail |
| `t44_tune.py` | 2026-11-16 | T-Embed CC1101 | Bruce 1.16.1 | 32 pass / 0 fail |
| `t51_wardriver_mode.py` | 2026-11-16 | T-Embed CC1101 | Bruce 1.16.1 | 22 pass / 0 fail |
| `t29_task1_settings.py` | 2026-11-16 | T-Embed CC1101 | Bruce 1.16.1 | 69 pass / 0 fail |
| `t52_dhcp_starve.py` | 2026-11-16 | T-Embed CC1101 | Bruce 1.16.1 | 14 pass / 0 fail / 1 declared skip (row not opened: live LAN) |
| `t22_wardriver_identify.py` | 2026-11-16 | T-Embed CC1101 | Bruce 1.16.1 | all checks passed |
| `t23_wardriver_regressions.py` | 2026-11-16 | T-Embed CC1101 | Bruce 1.16.1 | all checks passed / 1 declared skip (needs second console) |

The detailed logs for these runs are preserved in the section "Netwar
(2026-11-25)" below and in `FREEBUFF/CHANGES.md` rows 223-227.

## WebUI mirror keeps every line (2026-12-06)

Board `nogit-20261205-230134` (5,380,320 B, sha256 `874c0587696ac8ecd6a090c6389b247acef554688535119f2301ada20e5c08a6`), `webui -noAp` as a station on
192.168.1.148, logged in as `admin`/`vandt`.

* delta-painted canvas versus the same log replayed whole, after one `ui down`:
  **829 differing pixels**, box `[5,27,314,164]` - the frame border and the tile
  separators, nothing else. That is the "little lines missing" report, as a number.
* the page now fetches `/getscreen` (whole log): **1,634 B, 20-102 ms**, five for
  five; a cold phone cache took `index.js` at 9,751 B.
* canvas 320x170 on the phone: root page 1 complete (`1/2`, NRF24 inverted) and
  `Config` complete (`Config`, `1/9`, Main Menu / Display & UI inverted / LED
  Config, footer `TURN SEL BACK`).
* `webui -noAp` with Wi-Fi down returns instead of blocking: the command prints
  `WebUI: running in the background, the panel stays live`, and the queued `info`
  that used to hang behind the station scan picker answers with the IP.


## WebUI navigator delta frames (2026-12-05)

Board `nogit-20261205-202217` (5,378,976 B, sha256 `0c1be26601bc73057424afa2d5a0f579366887785302ee851bf1601ade8904b9`), `webui -noAp` as a
station on 192.168.1.148, logged in as `admin`/`vandt`.

* legacy `GET /getscreen` -> **1,328 B**, 114 packets, no state packet, so a
  browser holding the previous `index.js` still works.
* `GET /getscreen?v=2&since=0&epoch=65535` -> 1,339 B, FRAME_STATE mode=**full**.
* the same request with the sequence just returned -> **19 B**, mode=**delta**,
  0 ops, 18-20 ms. A poll on an idle screen is 19 bytes instead of 1,328.
* a 12-sequence window -> **144 B**, 9 ops, 89.2 percent less than a full frame.
* twelve suffix windows, k = 1..12: every answer was a delta, never longer than
  the window, and always the **tail** of the full replay, so "canvas + delta" is
  the same picture as a full frame.
* a real repaint (the board drawing after a console command) arrived as a
  **371 B / 26-op** delta against the same 1,328 B full frame.
* the served `/index.js` is 9,474 B gzipped and contains `v=2&since=` and
  `resyncScreen`.

Fallbacks, by construction and covered by the same probe: a restarted log, an
evicted sequence and an unknown client are answered with the whole log and
mode=full.

**Also verified in a real browser** - Chrome 158 on the test phone, driven over CDP,
since this host has none: the page's first request was `since=0&epoch=-1` (1,639 B on
the wire for a 1,339 B frame), then seven polls at `since=223&epoch=1` each **319 B on
the wire for a 19 B frame**, with the footer reading `0.47 fps / 19 B per frame /
0.0 KB/s`. A Down press re-synced to the whole log and continued at `since=254&epoch=1`;
the canvas repainted (data-URL 6,042 -> 6,094 B) and `FRAME_SYNC` read `epoch 1,
seq 254, delta true`.

**At the time not claimed:** a *visible* page turn with the panel on a menu - `webui`
painted a static WebUI screen, so the press moved the phone's canvas through a
resync rather than through a menu page. That is fixed and measured in the next
section (row 335).

## WebUI server without the panel, and a menu page turn in the browser (2026-12-05)

Board `nogit-20261205-212603` (5,380,128 B, sha256 `4315e06e1fe999a29ba8a02852b0fc0f9c20f111c27984e1c35d07188f3a1854`),
flashed at 0x0 with NVS kept, station on 192.168.1.148.

* `webui -noAp` returns at once: the console printed `WebUI: running in the
  background, the panel stays live` with the URL and the prompt came back, so the
  serial command task is free while the server runs.
* the panel kept the real menu - `ui` answered `[UI] Main Menu [main] 15 option(s),
  active=0` both before and after the start. (On the first attempt it answered
  `0 option(s)`; row 335 has the cause - `startWebUi` was clearing the shared menu
  vector - and the fix.)
* three `ui down` presses (0 -> 3 -> 6 -> 9 on the 3x3 grid) put the **second page**
  into the draw log: `GET /getscreen?v=2&since=0&epoch=65535` answered 2,088 B /
  162 ops carrying `RFID, FILES, APPS, CLOCK, OTHERS, CONFIG` and the counter
  `2/2`, against 385 B / 30 ops (the status bar only) before the presses.
* **in the phone's Chrome 158, over CDP**, the navigator held page 1 before the turn
  (`1/2`, tiles LORA/FM/IR/ETHERNET/GPS) and page 2 afterwards (`2/2`, the second
  page's tiles, RFID selected): canvas PNG 8,439 B `f34aba11...` -> 8,387 B
  `abd9b63b...`, `FRAME_SYNC` `epoch 1, seq 247, delta true`, polls
  `v=2&since=247&epoch=1`. Screenshots `tmp/r335/phone_before.png` and
  `tmp/r335/phone_after.png`.

**Not claimed:** the `-fg` path (info page and Esc loop) was not re-driven after the
change - it is the old code path, only its call sites moved. `nav down` does not
reach this menu (`and Released after 0ms`, cursor unchanged), so the panel is driven
with `ui down`; that is pre-existing and unrelated to the server. A panel that dims
still clears the draw ring with its blanking fill, so a mirror loses the status bar
until the next repaint - also pre-existing.

## OTA install over Wi-Fi (2026-12-05)

Board running the fixed dev image (`nogit-20261205-2xxxxx`), Wi-Fi joined by the
board itself (`wifi -status on` -> `Connected to: ...`, `Ip: 192.168.1.148`).

* `upd check` -> `[UPD] releases=4`, `[UPD] check: tag=vandeta-1.6-pre ver=1.6
  build=nogit-20261205-180430 app=1 appSize=5308464 mergedSize=5374000
  notesThisBuild=0`.
* `upd` -> `[UPD] ota http=200 len=5308464 at=0`, `[UPD] ota got
  5308464/5308464`, `[UPD] ota installed 5308464 B into app1, boot partition set
  to app1`, then `rst:0xc (RTC_SW_CPU_RST)`.
* After the reboot: `info` -> `vandeta 1.6-pre`, `build: nogit-20261205-180430`.

So the inactive slot was written, the boot partition moved, and the board came up
on the downloaded build. The download survived two transient `http=-5` failures
and a retry before answering `200`.

**Defect found on the way:** the release list is not in publication order
(`vandeta-1.5` came back above the newer `vandeta-1.6-pre`), and the updater took
the first entry that carried an image, so the newest release was never offered.
It now selects the newest `published_at` from four releases (row 332).

**Not claimed:** the on-screen prompt/menu path, and the running build is not
compared with the release build, so a dev image newer than the release still
sees it as an update.

## Console `selftest` walk (2026-12-05)

Image `nogit-20261205-185753`, 5,377,280 B, sha256
`6575840bc1e659739299b5447f79d5ae1123bcc236d9af0338415589e834e09b`, flashed at
`0x0` with NVS kept. New Developer Options verb: it walks the root menu by
itself - select each root row, wait for the page to settle, record its title,
row count, kind and the internal/DMA free heap, then press BACK and verify the
root menu is really back - and prints one `[ST]` line per page plus a summary.

**The first version made a false PASS, kept here for the reason.** The Clock page
draws itself and never touches the menu variables, so "the screen did not
change" was read as "nothing opened": the walk left the clock on screen and rows
13 and 14 (Others, Config) were never opened at all, while the summary still
said `RESULT: PASS`. The walk now presses BACK after every row (a no-op at the
root menu, measured) and identifies the root by label *and* type, so a silent
page cannot pass for the menu.

**Measured, two consecutive walks in one session.** Both reported
`rows=15 opened=14 nochange=1 fails=0 ... RESULT: PASS`, with internal free
77,143 -> 77,143 B and 77,195 -> 77,195 B, i.e. no drift across a full walk, and
no `Guru Meditation`, `Backtrace` or `assert failed` in either transcript. The
single `nochange` row is Clock, reported `kind=silent` (it opens and returns but
publishes no title). Submenu sizes: WiFi 7, BLE 5, RF 10, NRF24 8, LoRa 4, FM 6,
IR 8, Ethernet 5, GPS 4, RFID 16, Files 6, Apps 7, Others 7, Config 9.
`selftest quick` is the same walk with a 1.5 s settle. Transcripts:
two consecutive `selftest all` runs recorded on the bench. **Not claimed:** the
walk does not descend into the submenus' own rows, and a page that blocks the
loop without answering BACK aborts with `[ST] ABORT: stuck on ...` instead of
being measured.

## nRF jammer pause and file viewer (2026-12-01)

Image `nogit-20261201-202902`, 5,349,984 B, sha256
`280c4270bae10082c95dcec73a6b3a7bfbc8a425adc41be3ce2930f0a2861d87`, flashed at
`0x0` with NVS kept. **Jammer:** the screen opened `STATE : PAUSED` with no
`[nrfjam] start`; `ui next` moved Test -> WiFi with no transmission; Select
logged `[nrfjam] start mode=WiFi type=Sequential list=16 ch=2 tx=1`; Select
logged `[nrfjam] pause tx=0`; Select restarted it; Esc logged
`[nrfjam] stop tx=0`. The ring dump decoded to PAUSED / RUNNING / PAUSED. The
jammer's hold-Select type cycle is code-only here (the console injects one
press, not a hold). **File viewer:** the font, first-scroll and Esc fixes in
`src/core/scrollableTextArea.cpp` were compiled and flashed, but the viewer was
not opened on the panel this pass, so no visual check is claimed.

## WebUI and Flipper Link on the phone (2026-11-30)

Image `nogit-20261130-213117`, 5,350,864 B, sha256
`43f647f46ca61750632d50357b4c144f6430a673a4279101bacf0596b8062839`, flashed at
`0x0` with NVS kept. **WebUI:** Chrome on the SM-A310F rendered the login page,
the form login landed on the dashboard with the SD listing, and the page's own
timings were `/index.css` 2,954 B in 954 ms, `/index.js` 8,900 B in 471 ms and
`/systeminfo` 523 B in 163 ms with no console errors; `/getscreen` answered 200
with 1,117 B in 20-29 ms. The navigator opened on `Auto Reload: 2s` and fetched
3 frames in 6 s onto a 320x170 canvas, every pad direction was present, and
`requestPost('/cm',{cmnd:'ui'})` returned `command ui queued` with `COMMAND: ui`
printed on the board (this failed on the row-309 image: multipart bodies and a
console-started WebUI that never drained its queue - both fixed in row 310).
**Flipper Link** (row-309 image, BLE unchanged): the Android app paired (MTU
247), read the device card (Vandeta / `vandeta 1.5` / 922.06 MiB of 14.43 GiB /
Synced), mirrored the board screen in `Remote Control`, and its D-pad arrived as
`input key=4` (OK) and `input key=1` (Down); no disconnect in the hold, one
notify failure in 30 s.
**Menu sweep:** all 15 root pages rendered, the WiFi scan listed 8 real APs and
the BLE/RF/IR subtrees opened; no reboot or crash, `mem` after the walk read
internal 57,307 B free (largest 20,468).


## Netwar (2026-11-25)

Image `nogit-20261125-212403`, 5,156,112 B, sha256
`15aaec874ad31084022a260ef727b904634c57273abcdc2c0833074e7dce8bc4`, flashed at
`0x0` with NVS kept. `tmp/netwar_check.py` passed: `WiFi > Attacks`
lists `Wifi Atks / Evil Portal / NetCut / Netwar / Responder / Brucegotchi /
WiFi Pass Recovery / Back`; opening `Netwar` auto-hosts the dashboard; `netwar
status` reads `NETWAR DASHBOARD ON ... all=8 mine=0 other=8 DISABLED`.
`t26_mitm_menus.py` is **36 passed / 0 failed / 0 skipped** on the same image.

Not measured: the board's station was on a different subnet from the host, so
no UDP 5599 heartbeat was captured and the lobby/page listing could not be
injected. Start/Stop was deliberately not fired on the live LAN - it would cut
the host. The on-board screen draws `DASHBOARD ON`, `ALL / MINE / OTHER` and the
self row; the page lists the same rows. A two-device run is still needed to
measure synchronized Start/Stop and the peer-IP exclusion on hardware.

The 1.4 image (`nogit-20261116-131627`, 4,993,424 B, sha256
`db660ae63353376b3b26cbbf7305ceb5a6c74b625baa988818ea2f3f62c7c9c3`) reports
`vandeta 1.4` in `info`. On it, the published harness scored:
`t26_mitm_menus.py` **36 passed / 0 failed / 0 skipped**,
`t50_ble_attacks.py` **32 / 0 / 0**, `t45_patch_overlay.py` **35 / 0**,
`t48_tasks.py` **21 / 0**, `t44_tune.py` **32 / 0**, `t51_wardriver_mode.py`
**22 / 0**, `t29_task1_settings.py` **69 / 0**, `t52_dhcp_starve.py`
**14 / 0 / 1 declared skip** (the row is not opened: it would attack the live
LAN), and `t22_wardriver_identify.py` / `t23_wardriver_regressions.py` passed
every check (t23 with one declared skip: its Mode-row walk needs a second
console). The board also booted five times in a row and answered an RF operation
on the first try each time.

`NRF Jammer` has no runtime limit of its own: a `Full`-list run held for 130 s
with no reboot and the page still occupying the console afterwards (its tight
loop starves the console task, which is why no command is answered while it
runs), so it never stopped. There is no runtime cap anywhere in the tree now: the
CC1101 `RF Suite > Jammer` (FULL POWER) was started straight from its mode menu
and read `00:52  P: 4012516` with the pulse counter still climbing, well past
the 30 s `MAX_JAMMER_RUNTIME` the upstream file carried, and it left the run on
ESC only. The MITM transport barrier was measured
on the 2026-11-08 build, whose engine code is unchanged: a DNS-only payload arms
it, AAAA/SVCB/HTTPS come back empty, UDP/443 is answered with ICMP, TCP/853 never
opens, and a poisoned victim was back online 6 s after `mitm stop`
(`t46_mitm_fallback_live.py` 19/0/1, `t45_mitm_phone_live.py` 24/0/0).

---

## WebUI: no black-on-black text, and the canvas mirrors a whole page (row 337)

A CDP harness driven from the bench opens the phone's Chrome, logs in, and then
checks every element that carries its own text - plus every `select`, `input` and
`textarea` - for a computed `color` equal to the background it is actually painted
on. A gradient (`background-image`) counts as painted, which is what keeps the
black-on-magenta title from being a false positive. It reported the navigator's
`#navigator-auto-reload` as `fg=rgb(0,0,0) bg=0,0,0` and nothing else on the
dashboard; after the CSS fixes both pages report zero, over 63 and 68 elements.

The mirrored canvas was drawing the last row of the menu and nothing above it:
`tftLogger`'s `logWriteIndex` / `logStart` / `logCount` were `uint8_t` against
`MAX_LOG_ENTRIES = 400`, so the ring wrapped at 256 entries and reported a short
count. Widened to `uint16_t`, the replay is the whole page - measured on
`nogit-20261205-220823` in the phone at 360x556 @ dpr 2: page 1 complete with
`1/2`, and after one `ui down`, page 2 complete with `RFID` inverted and `2/2`.
The status-bar tick also no longer draws into the log while the panel is blanked
(`isScreenOff`), so a sleeping board no longer mirrors a clock on a black screen.

Not verified: a desktop browser (none on this host) and the canvas inside a menu
other than the root.
