# Verified on the board

Each entry was measured on the flashed image, not inferred from a build.
Test scripts live in [`tools/tests/`](../tools/tests/).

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
`0x0` with NVS kept. `FREEBUFF/tmp/netwar_check.py` passed: `WiFi > Attacks`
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
