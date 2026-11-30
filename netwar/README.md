# Netwar

One Python file, standard library only, no GApps, no GUI app. It finds every
device on the Wi-Fi and cuts it off at the ARP layer. Start it on more than one
phone and they split the targets between themselves automatically. Phones
running it are never targeted.

Everything is started from home-screen widgets, so the whole attack is: tap
**READY** on each phone, then tap **START** on any one of them.

Use it only on a network you own or have written permission to test.

* on-board side: `WiFi > Attacks > Netwar` (`src/modules/netwar/`)
* engine: `netwar.py` v3.2.5 with `linkops.py` (host table, IPv6, DHCP) and
  `transport.py` (UDP 5601 host lists and engine update)
* installed to: `$PREFIX/bin/netwar.py`, driven by the `netwar` wrapper
  (`netcut`/`netcutctl` are kept as aliases so older shortcuts still work)
* logs: `/data/local/tmp/netcutd.log` (`nc.log` when started in the background)
* control socket: `/data/local/tmp/netcutd.sock`, via `netwarctl`

## Install (once per phone)

```sh
bash setup.sh
```

Checks for `python3` and `tsu`, installs them if they are missing, copies the
engine and wrappers into `$PREFIX/bin`, creates the widget shortcuts, and runs
a read-only self-test. Safe to re-run. No pip packages, no scapy, no root-only
binaries — Termux (plus root) is all it needs.

## Provisioning another phone (LineageOS 20.1, from the laptop)

For a phone that still needs Termux + Python, there is a one-command path from
the laptop over adb:

```sh
./provision.sh <serial>             # first time
./provision.sh <serial> --update    # only push the current engine
```

It uses **only what the phone already has** plus files pushed over adb:

| file | purpose |
| --- | --- |
| `provision.sh` | laptop-side driver: push, install, self-test |
| `tools/run_setup.sh` | device-side wrapper that sets `PATH`/`PREFIX` |
| `tools/dpkg_install.sh` | `dpkg -i --force-confold`, for offline packages |
| `tools/getdebs.py` | fetches `python3` debs when the phone has no mirror |
| `tools/termux-widget.apk` | Termux:Widget, for the shortcut buttons |

`provision.sh` finishes by running `netwar --selftest` on the phone and
reporting the interface, gateway and host count, so a bad install shows up
immediately instead of at attack time.

## Unrooted devices, Shizuku, and the laptop

Without root a device cannot forge ARP, so it runs as a **sensor**: it joins
the lobby, pings the subnet, and publishes the hosts it finds over the same
TCP 5601 host list the cutters use. A rooted phone (or the laptop with sudo)
resolves each reported IP to a MAC and cuts it, and the sensor is left out of
the shard split, so no target is ever assigned to a device that cannot cut it.

```sh
netwar --ready --sensor
```

`--sensor` is implied when there is no `su`/`sudo`/`tsu`. On Android, Shizuku's
`rish` can run the same command as the shell user (which also makes
`/data/local/tmp` writable), but it still cannot create raw ARP sockets, so
the role stays sensor. The laptop is a full cutter with
`sudo python3 netwar.py --ready` (AF_PACKET, `ip_forward`, iptables), or a
sensor without sudo. The lobby labels each member **su-phone**, **phone** or
**laptop**, and a sensor never takes a shard.

## Dashboard

Type `dashboard` on the laptop (installed as `/usr/local/bin/dashboard`). The
**T-Embed CC1101 Plus** hosts the AP and the page over USB, so the laptop's
Wi-Fi stays free and the laptop can be a full cutter in the same run:

* AP **Grandmas-biscuits**, WPA2 password `axa1236236@`, raised by the board
* **TARGET WI-FI** on the page is the network being attacked - the SSID the
  cutters report, or the board's own station SSID - never the dashboard AP
* open **http://10.42.0.1/** from a phone joined to that AP (any hostname
  resolves there too). If the station link leaves less than 20 KB of internal
  DRAM the AP is skipped and the page is served on the station address
  instead (`netwar dashboard status` prints which one); from there it is only
  reachable by devices this network lets talk to each other, so a network with
  AP client isolation cannot open it, and the AP is the reachable case
* a status chip (**ACTIVE** / **DISABLED**), **Start** and **Stop**, and the
  live list of Netwar devices in the lobby; Start/Stop broadcast the standard
  Netwar command packet, so every daemon in the lobby obeys
* the page keeps answering while Netwar runs, but over which link matters:
  the LAN address is the reliable one (measured 5/5, 200, 1,222 B, 60-150 ms);
  the board's own AP page is intermittent (`200 1,222 B` in some runs, timeouts
  in others) because only 4-8.8 KB internal DRAM is left after the station
  link. One client slot only. With the AP up the board's own NetCut fallback
  refuses to cut (`needs 14000 B free`) and the 2.4 GHz deauth stage refuses
  while the dashboard runs, each saying why on the page/serial - the phones and
  the laptop do the cutting, and a viewer that must keep the page open during a
  cut should be a lobby peer, which cuts skip.

`dashboard` asks the board over `/dev/ttyACM0` (`netwar dashboard on`) and
prints the URL. The same verb works in the board's own command line, and the
app is on the device as **Apps > Netwar** (this board only - the board guard
`T_EMBED_1101` keeps it out of every other build); BACK keeps it running and
`netwar off` (or a reboot) stops it. A board on USB resets when the port is
opened, so the bridge raises DTR and retries while it boots.

With no board plugged in, `dashboard --local` hosts the AP on the laptop
itself (hostapd + dnsmasq, one radio, so its normal network is replaced while
the AP is up). `--no-daemon` keeps it from starting `netwar.py --ready`, and
`--no-ap` serves the page on localhost for testing.

The board also joins the lobby as a **sensor** (cap `scan`, kind `esp32`): it
lists the real devices and never takes a shard, so the attack stays on the
phones and the laptop.

When the AP is up there are two links on one radio, so the ENGINE's
`--control-iface` names the one that must never carry a frame (the AP side or
the USB tether). Every `AF_PACKET` socket is pinned to `--iface` with
`SO_BINDTODEVICE`, startup refuses to run when `control_iface == iface`, and
the control address and its whole subnet are excluded from the target set, so
a client that associates to the board's AP is never poisoned from the same
radio.

A phone that is itself running Netwar cannot open the page while its quiet
mode is active - ICMP still answers, TCP does not. That is the traffic
suppression working; open the page from a device that is not a cutter, or stop
that phone's daemon first.

## ARP stage (`arp.py`)

The board owns the 2.4 GHz side (`netwar deauth on|off|status`). The ARP side
runs on a Linux host and needs root (AF_PACKET, `ip neigh`, `iw`):

```sh
sudo python3 netwar/arp.py --dry-run --hosts netwar/testdata/recon_181.json
sudo python3 netwar/arp.py --hosts capture.json --engage
sudo python3 netwar/arp.py --fake-link /tmp/run.pcap --hosts capture.json --timeout-s 2
```

Site constants are in `netwar/netwar.toml` (`iface`, `gateway_ip`,
`gateway_mac`, `subnet`, `exclude`, `interval_ms`, `timeout_s`, plus optional
`my_ip`/`my_mac`); every field has a command-line override. `--dry-run` builds
the whole frame set, hexdumps it and writes a pcap without touching the
network, `--fake-link` runs the real timing and rollback into a pcap, and
`--engage` adds the permanent gateway neighbour entry, power save off and a
trial pass that reports DAI. The host table comes from `--hosts` or an arp-scan
of the subnet; the gateway, our own address and `--exclude` are never touched,
and fewer than 20 hosts is refused. Entry `i` goes to worker `i mod N`, the
cycle is capped at 120 fps, and a hard timeout or SIGINT restores every host
before exiting 0.

Details, including what each test covers: `FREEBUFF/docs/netwar-arp.md`.

## While Netwar runs (Android)

* **Random identity** - each run joins the lobby under a fresh `02:...` MAC;
  the real wire MAC is never left changed (`--no-spoof` keeps the real one,
  `--spoof-hw` also changes the interface MAC on drivers that allow it, and
  restores it on quit).
* **Quiet mode** - a `NETWAR_QUIET` iptables chain drops every other app's
  traffic while Netwar runs; loopback, the coordination ports (UDP 5599, TCP
  5600-5601) and ICMP stay open. Removed on quit (`--no-quiet` disables).
* **Background sweep** - cached app processes are killed with `am kill` /
  `am kill-all` once a minute; Android restarts them on demand, and a hard
  kill cannot leave apps dead (`--no-bgkill` disables).
* **Screen off** - a kernel wakelock (`netwar`) is held for the daemon's
  lifetime, so the power button still turns the display off and the attack
  keeps running until `stop`/`quit`. It is released on quit.
* **Power key** - the volume rocker's input device is grabbed, so the keys
  that share it (power, home) are handed straight back to Android through
  `input keyevent`, with the keycode mapping; power keeps locking the phone.

## One-tap flow

1. Long-press the home screen → Widgets → **Termux:Widget**
2. Drop three buttons: **NETWAR READY**, **NETWAR START**, **NETWAR STOP**
3. Tap **READY** on every phone you want in the attack
4. Tap **START** on any one of them

READY does **not** cut anything. Each phone joins a lobby, announces itself on
UDP/5599, and shows how many targets it will take. `netwar --status` lists the
plan:

```
Netwar 3.0.0  STATE=READY  me=192.168.1.167/98:34:93:e0:be:0d  gw=192.168.1.1  mode=cut  shard=1/2  peers=1
  PLAN   192.168.1.100   cc:98:8b:ca:51:1f
  PLAN   192.168.1.103   dc:e5:5b:92:2f:56
  other  192.168.1.101   24:4b:fe:a0:41:f4
```

`PLAN`/`CUT` are this phone's share, `other` belongs to another phone. When a
phone joins or leaves, every phone re-splits within about a second.

START is a single broadcast with a fresh session token, and the token rides
along on every heartbeat. A phone that missed the packet — or could not resolve
the gateway that second — picks the START up on the next heartbeat, so the
phones always start together. The token is adopted **once**: after you STOP, an
old session cannot drag the phone back into an attack.

STOP propagates too, so tapping **STOP on one phone** puts every phone back in
the lobby and restores every host.

## Live view

Started from a Termux prompt, the daemon owns the screen: a big **Netwar**
banner at the top, then a block redrawn in place every second - version,
state, shard and uptime, then the lobby with every phone's state and how many
targets this phone takes. The lobby is count-only on purpose, so a crowded
Wi-Fi cannot push dozens of rows into a widget-sized terminal; the host list
appears once the attack starts, with `CUT`/`PLAN` and how long each has been
cut. It never scrolls, fits the terminal it finds (narrow screens drop the
banner and the MAC/timer columns, short ones truncate the list to
`... and N more`), and on `ctrl-c` the restore runs and a plain summary line
is printed at the bottom.

### Commands while it runs

The bottom line of the live view is a command prompt, and it keeps working
mid-attack - the frame repaints around what you type (ctrl-u clears the line):

| command | action |
| --- | --- |
| `status` | targets, peers, shard, cycles |
| `pause` / `resume` | stop or restart forging without leaving ATTACK |
| `rescan` | sweep the subnet again now |
| `cut IP` / `restore IP` | add or remove one host by hand |
| `protect IP` | release a host and never cut it again |
| `start` / `stop` | same as the widget buttons |
| `help`, `quit` | list commands, or restore everything and exit |

### Volume keys

While Netwar is running the volume rocker is grabbed, so it no longer changes
the volume: **volume up** starts the attack on every ready phone (same as
START), **volume down** stops it and restores every host (same as STOP). The
keys work from the lobby and mid-attack, and `--no-keys` gives them back to
the system.

Every window stays usable: START appends `--attach` after starting the attack,
and tapping READY a second time prints the plan and then attaches to the daemon
that is already running. So it does not matter which Netwar window you type
in - the command goes to the phone that is attacking. `netwar --attach` does
the same from a plain prompt.

A widget launch has no terminal, so it logs plain lines instead; `--no-ui`
forces that mode in a terminal too.

## How it works

* **Discovery** — broadcast ARP sweep of the subnet plus the kernel neighbour
  table, re-run every 20s, so devices that appear later are picked up. An ARP
  from a host this phone has never seen also forces an immediate rescan, so a
  device that joins mid-attack is targeted within a second or two. A target
  that one sweep misses (a sleeping phone, one lost reply) is kept for 90s
  instead of being released and re-announced; only a device that stays
  missing is dropped. Stale `/proc/net/arp` rows are ignored, so an address
  that was re-leased can never resolve to the MAC of its previous device.
* **Scale** — one poison pass per cycle with the jitter applied to the cycle,
  not to each target, so a phone refreshes seven clients about three times a
  second and 200 targets cost the same as 2. Stop/restore re-announces every
  host in `rounds` back-to-back passes; the cut is always gateway-only.
* **Cut** — two forged ARP replies per target every 0.3s: to the target "the
  gateway is at *my* MAC", to the gateway "that host is at *my* MAC". A third
  frame is a forged ARP *request* with the same gateway claim: an Android
  victim whose neighbour entry is still REACHABLE ignores an unsolicited
  reply, while the request is processed as a normal sender update, so the
  claim sticks immediately. Every ARP request seen for the gateway is also
  answered on the spot (and the gateway's request for a victim with the same
  claim), so the real gateway never wins the race after a victim's cache goes
  stale - that race is what made a cut look like a 6-7s page-load delay
  instead of a block. With `ip_forward=0` the traffic that reaches us is
  dropped instead of relayed.
* **Restore** — the real MACs are re-announced several times and the original
  `ip_forward` value is written back. Every restore frame leaves with our own
  Ethernet source MAC, because the AP drops a frame whose 802.3 source is not
  the associated station; the real gateway/victim MAC appears only in the ARP
  payload, and a forged request is included (the same mechanism that makes
  the cut stick) so a REACHABLE cache really reverts instead of leaving the
  victim black-holed until it ages out.
* **Sharding** — the targets are sorted by IP and phone `i` owns positions
  `i`, `i + n`, `i + 2n`...; `n` is the live number of agents (auto) or a
  fixed pair from `--index N --agents M`. Positional ownership keeps the split
  even on tiny networks (three phones and three hosts are one each, where a
  `crc32(mac) % n` bucket put all three on one phone) and within one target of
  an equal share at 200 hosts. A half-configured manual pair (an index with
  the default `agents=1`, or an index outside the range) falls back to auto.
  Every heartbeat carries the full roster, so a phone that only hears some of
  the others still computes the same sorted agent-id list and the same
  index — no coordinator is needed for correctness. Before each sweep a phone
  also fetches the other phones' host lists over TCP 5601 and merges them, so
  every phone shows the same `N all` and ranks the same positions even when
  its own ARP sweep missed a sleeping device. A phone leaving triggers an
  immediate rescan in the survivors, so the targets it released are taken
  over at once instead of after the next 20s sweep.
* **All targets** — the live view and the READY/status print show counts
  only: `N all / N mine / N other`, with no per-target rows, so a 200-host
  network never fills the terminal.
* **Hand-off hysteresis** — a phone that was just cutting a device keeps it for
  45s after going quiet, so a dropped heartbeat can never make two phones
  poison the same host.
* **IPv6** — every 10s each target gets a router advertisement with lifetime
  0 (unicast to its MAC, IPv6 destination `ff02::1`), so clients drop their
  v6 default route too. Unicast matters: a multicast RA also reached the
  attacking phones, and a driver that loops transmitted multicast back to the
  host made that phone tear down its own v6 route (seen as the screen /
  notification shade refreshing mid-attack).
* **Auto-update** — every heartbeat carries the engine version. A phone that
  sees a higher version on the same Wi-Fi fetches that `netwar.py` from the
  peer, checks that it compiles and really is newer, replaces itself
  atomically and restarts straight into the lobby. It checks when READY is
  tapped *and* for as long as it sits in the lobby, so it does not matter
  which phone is launched first. The READY tap is the only user action;
  disable with `--no-update`.
* **Self-healing** — the poisoning thread is restarted if it dies, a failed
  rescan is logged and retried, and a daemon that cannot bind the control
  socket refuses to run blind.

## Never cutting your own phones

Three independent protections:

1. **Heartbeats** — every agent announces itself on UDP/5599 every 2s.
2. **Unicast probe** — each new candidate is probed; anything answering as an
   agent is spared before it is ever poisoned.
3. **Persistent registry** — `/data/local/tmp/netcut.agents` remembers agents
   by IP *and* MAC, so a phone that is mid-reboot (no heartbeat yet) is still
   recognised later.

Any device identified as an agent is released within a second, even if the
attack is already running. Use `--protect IP` for anything else, and
`--no-agent-guard` only if you really mean it.

## Flags

| flag | meaning |
| --- | --- |
| `--ready` / `--start` / `--start-all` / `--stop` | lobby flow |
| `--only IP [IP..]` | only these hosts (accepts `CIDR`, `.55`, `55`) |
| `--except` / `--protect` | never cut these |
| `--index N --agents M` | fixed shard instead of auto |
| `--solo` | ignore other agents, own everything |
| `--mode mitm` | forward instead of blocking (iptables MASQUERADE) |
| `--no-ra` | do not suppress IPv6 router advertisements |
| `--interval`, `--jitter`, `--rescan`, `--status-interval` | timings |
| `--selftest` | print interface, gateway, scan results and exit |
| `--no-ui` | plain log lines instead of the live full-screen view |
| `--no-update` | keep this engine even if a peer phone has a newer one |
| `--no-keys` | volume rocker keeps its normal volume function |
| `--sensor` | scan and report only; never cut (works without root) |

Runtime control from a second terminal: `netwarctl status|pause|resume|cut IP|protect IP`.

## Tested

Two real phones, same Wi-Fi, both on v3.2.4 (Motorola `moto e13` / Android 13,
Samsung `SM-A310F` / LineageOS 20.1):

* self-test resolves the gateway MAC and the full host list on both
* lobby: `shard=1/2` and `shard=0/2`, `peers=1` each, **0 overlapping targets**,
  split 4 + 5; neither phone appears in the other's target list
* START from the Samsung → both `STATE=ATTACK`, `ip_forward=0`, 4 + 5 targets
* STOP from one phone → **both** back to `STATE=READY`, `ip_forward=1`, nothing
  being cut, and they stay stopped (no START/STOP ping-pong)
* START from the other phone → both attack again, same split
* a second agent joining re-splits immediately (9 → 5 targets)
* proof of the cut: frames arrive addressed to the attacker's MAC but destined
  to other IPs — traffic really is black-holed
* latest hardware pass: the victim's gateway ARP stayed on the attacker's
  MAC and ping stayed at 100% loss for 42s across rescans, through a sweep
  that missed it; STOP returned the real gateway and 0% loss within 3s
* after the whole session: no daemon left running, `ip_forward=1` everywhere

`test_pair.sh <serial-A> <serial-B>` does an A↔B ping check over adb (A cuts
only B, B loses the gateway, restore, B recovers, swap).

## Troubleshooting

**`Error: None of the mirrors are accessible`** (Samsung `SM-A310F`): the phone
cannot reach the Termux mirrors over HTTPS even though ICMP works. `pkg` is not
needed — push the debs from the laptop:

```sh
./provision.sh <serial>        # falls back to tools/getdebs.py + dpkg
```

The `arm` repository only ships `Packages.gz` (no `.xz`), which is why a plain
`apt-get update` 404s; `tools/getdebs.py` tries both.

**Widget does nothing / no overlay:** the Termux:Widget shortcuts need
`SYSTEM_ALERT_WINDOW`. If the button opens nothing, grant it:

```sh
adb shell appops set com.termux SYSTEM_ALERT_WINDOW allow
```

then restart Termux.

**A phone left `ip_forward=0`** (a daemon was force-killed mid-attack):

```sh
su -c 'echo 1 > /proc/sys/net/ipv4/ip_forward'
```

**Phones stop seeing each other:** with the screen off, Android filters
broadcast frames in Wi-Fi power save, so heartbeats can go missing for a few
seconds. The peer timeout is 20s and hand-offs are sticky for 45s precisely so
this cannot split the attack or make two phones fight over a host.

**Samsung clock / mirrors / 32-bit note:** `SM-A310F` is a 32-bit userspace
(`armeabi-v7a`, `uname -m=armv8l`). Nothing in the tool is
architecture-dependent; only the Python install needs the `arm` repo.

## Limits

* Blocks what goes through the gateway; device-to-device traffic on the same
  subnet survives (the cut is gateway-only by design).
* A target with a static ARP entry, or a router with AP/client isolation, can
  defeat ARP poisoning. `--selftest` reports the isolation case.
* Keep Termux alive: notification → **Acquire wakelock** (done automatically if
  `termux-wake-lock` exists).
