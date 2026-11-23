# Verified on the board

Each entry was measured on the flashed image, not inferred from a build.
Test scripts live in [`tools/tests/`](../tools/tests/).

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
