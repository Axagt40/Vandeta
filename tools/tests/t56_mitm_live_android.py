#!/usr/bin/env python3
"""Vandeta MITM batch, verified against a live rooted Android client.

t55_mitm_batch.py asserts the frames the board *builds*.  This driver proves the
same three things happen on the wire, with the test phone (adb, Magisk root) as
the victim and `tcpdump -i wlan0` as the witness:

  1. ARP pre-warm - the phone's gateway entry is deleted first (cold cache, the
     state right after a reboot), then `dnsinject arp <phone>` runs.  The pcap
     must show the pre-warm request carrying the *real* gateway MAC before the
     first poison reply carrying the board's MAC, and the phone's entry must end
     up on the board MAC (the claim stuck on a cold cache).
  2. retire RA - while DNS interception runs, an ICMPv6 RA unicast to the phone
     carries router lifetime 0 and every RDNSS option lifetime 0.
  3. resolver pinning - a DNS query from the phone is answered by the board with
     A 192.0.2.7 and TTL 5; after `tune set mitm.dns_ttl 30` the next answer
     carries TTL 30.

`mitm stop` then has to give the gateway back (restore frames, entry back on the
real MAC).

    ~/.platformio/penv/bin/python tmp/t56_mitm_live_android.py [/dev/ttyACM0]

Run it under FREEBUFF/tools/devlock.sh (one port open only).
"""
import os
import random
import re
import struct
import subprocess
import sys
import time

import serial

PORT = sys.argv[1] if len(sys.argv) > 1 else "/dev/ttyACM0"
PCAP_HOST = "/data/local/tmp/t56_live.pcap"
PCAP_LOCAL = os.path.join(os.path.dirname(os.path.abspath(__file__)), "t56_live.pcap")
BOARD_DNS_ANSWER = "192.0.2.7"

passes = 0
fails = 0
skips = 0


def check(ok, what, detail=""):
    global passes, fails
    if ok:
        passes += 1
        print("  PASS  " + what)
    else:
        fails += 1
        print("  FAIL  " + what + (("  [" + detail + "]") if detail else ""))
    return ok


def skip(what, why):
    global skips
    skips += 1
    print("  SKIP  " + what + "  [" + why + "]")


def adb(cmd, timeout=25):
    """Run one command as root on the phone."""
    r = subprocess.run(
        ["adb", "shell", "su -c " + "'" + cmd.replace("'", "'\\''") + "'"],
        capture_output=True, text=True, timeout=timeout,
    )
    return (r.stdout or "") + (r.stderr or "")


def addr(text):
    m = re.search(r"\b(\d+\.\d+\.\d+\.\d+)\b", text)
    return m.group(1) if m else None


# ---------------------------------------------------------------- serial side
class Board:
    def __init__(self, port):
        # Opening the CDC port resets the board; one open for the whole run.
        self.s = serial.Serial(port, 115200, timeout=0.05)
        self.s.dtr = True
        self.s.rts = False
        time.sleep(8)
        self.s.reset_input_buffer()

    def read(self, secs):
        end = time.time() + secs
        buf = b""
        while time.time() < end:
            c = self.s.read(4096)
            if c:
                buf += c
        return buf.decode("utf-8", "replace")

    def cmd(self, line, secs=1.2):
        self.s.write((line + "\n").encode())
        self.s.flush()
        return self.read(secs)

    def close(self):
        try:
            self.s.close()
        except Exception:
            pass


def start_capture():
    subprocess.run(["adb", "shell", "su -c 'rm -f " + PCAP_HOST + "'"], capture_output=True, text=True)
    proc = subprocess.Popen(
        ["adb", "shell", "su -c 'tcpdump -i wlan0 -nn -s0 -w " + PCAP_HOST + " arp or icmp6 or port 53'"],
        stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
    )
    time.sleep(2.0)  # let it bind and print "listening"
    return proc


def stop_capture(proc):
    adb("pkill -INT tcpdump")
    try:
        proc.wait(timeout=6)
    except subprocess.TimeoutExpired:
        adb("pkill -9 tcpdump")
    time.sleep(0.7)
    data = subprocess.run(
        ["adb", "exec-out", "su -c 'cat " + PCAP_HOST + "'"], capture_output=True, timeout=40
    ).stdout
    with open(PCAP_LOCAL, "wb") as fh:
        fh.write(data)
    return data


# ---------------------------------------------------------------- pcap parse
def packets(blob):
    if len(blob) < 24:
        return
    magic = blob[:4]
    endian = "<" if magic in (b"\xd4\xc3\xb2\xa1", b"\x4d\x3c\xb2\xa1") else ">"
    yield from _records(blob, endian)


def _records(blob, endian):
    off = 24
    while off + 16 <= len(blob):
        _, _, incl, _ = struct.unpack(endian + "IIII", blob[off:off + 16])
        off += 16
        if incl > len(blob) - off:
            return
        yield blob[off:off + incl]
        off += incl


def mac(b):
    return ":".join("%02x" % x for x in b)


def ip4(b):
    return ".".join(str(x) for x in b)


def dns_answer_ttl(payload, qname_wanted):
    """(name, ttl, rdata) of the first A answer, or None."""
    if len(payload) < 12:
        return None
    _id, flags, qd, an = struct.unpack(">HHHH", payload[:8])
    if not flags & 0x8000:
        return None
    off = 12
    for _ in range(qd):
        while off < len(payload) and payload[off] != 0 and payload[off] & 0xC0 != 0xC0:
            off += payload[off] + 1
        off += 1 if payload[off] & 0xC0 != 0xC0 else 2
        off += 4
    for _ in range(an):
        if off >= len(payload):
            return None
        if payload[off] & 0xC0 == 0xC0:
            off += 2
        else:
            while off < len(payload) and payload[off] != 0:
                off += payload[off] + 1
            off += 1
        if off + 10 > len(payload):
            return None
        rtype, rclass, ttl, rdlen = struct.unpack(">HHIH", payload[off:off + 10])
        off += 10
        rdata = payload[off:off + rdlen]
        off += rdlen
        if rtype == 1 and rclass == 1 and rdlen == 4:
            return (ttl, ip4(rdata))
    return None


def icmp6_checksum_ok(ip6, icmp):
    pseudo = ip6[8:24] + ip6[24:40] + struct.pack(">I", len(icmp)) + b"\x00\x00\x00" + bytes([58])
    data = pseudo + icmp
    if len(data) % 2:
        data += b"\x00"
    total = sum(struct.unpack(">%dH" % (len(data) // 2), data))
    while total >> 16:
        total = (total & 0xFFFF) + (total >> 16)
    return total == 0xFFFF


def parse(blob):
    """Collect the facts the assertions need, in capture order."""
    ev = {"arp": [], "ra": [], "dns": []}
    for pkt in packets(blob):
        if len(pkt) < 14:
            continue
        etype = struct.unpack(">H", pkt[12:14])[0]
        if etype == 0x0806 and len(pkt) >= 42:
            op = struct.unpack(">H", pkt[20:22])[0]
            ev["arp"].append({
                "op": op,
                "src": mac(pkt[6:12]), "dst": mac(pkt[0:6]),
                "sha": mac(pkt[22:28]), "spa": ip4(pkt[28:32]),
                "tpa": ip4(pkt[38:42]),
            })
        elif etype == 0x86DD and len(pkt) >= 54:
            ip6 = pkt[14:54]
            if ip6[6] != 58:
                continue
            icmp = pkt[54:]
            if not icmp:
                continue
            if icmp[0] == 134 and len(icmp) >= 16:
                lifetime = struct.unpack(">H", icmp[6:8])[0]
                rdnss, zero = [], 0
                off = 16
                while off + 8 <= len(icmp):
                    olen = icmp[off + 1] * 8
                    if olen < 8 or off + olen > len(icmp):
                        break
                    if icmp[off] == 25 and olen >= 24:
                        lt = struct.unpack(">I", icmp[off + 4:off + 8])[0]
                        rdnss.append((":".join("%02x%02x" % (icmp[off + 8 + i], icmp[off + 8 + i + 1]) for i in range(0, 16, 2)), lt))
                        if lt == 0:
                            zero += 1
                    off += olen
                ev["ra"].append({
                    "src": mac(pkt[6:12]), "dst": mac(pkt[0:6]),
                    "lifetime": lifetime, "rdnss": rdnss, "zero": zero,
                    "checksum": icmp6_checksum_ok(ip6, icmp), "len": len(icmp),
                })
            elif icmp[0] in (135, 136):
                ev.setdefault("nd", []).append({"type": icmp[0], "src": mac(pkt[6:12]), "dst": mac(pkt[0:6])})
        elif etype == 0x0800 and len(pkt) >= 34:
            ihl = (pkt[14] & 0x0F) * 4
            if pkt[14 + 9] != 17 or len(pkt) < 14 + ihl + 8:
                continue
            udp = pkt[14 + ihl:]
            sport, dport = struct.unpack(">HH", udp[:4])
            if sport != 53:
                continue
            ans = dns_answer_ttl(udp[8:], None)
            if ans:
                ev["dns"].append({"src": ip4(pkt[26:30]), "dst": ip4(pkt[30:34]), "ttl": ans[0], "ip": ans[1]})
    return ev


# ---------------------------------------------------------------------- main
board = Board(PORT)
cap = None
gw_ip = "192.168.1.1"
try:
    print("== bring-up")
    boot = board.read(2)
    print(board.cmd("usbdebug on", 1.0).strip()[-120:])
    board.cmd("wifi on", 1.0)

    status = ""
    ip = None
    for _ in range(20):
        time.sleep(2)
        status = board.cmd("mitm status", 1.0)
        m = re.search(r"station=(\S+)", status)
        if m and m.group(1) != "down":
            ip = m.group(1)
            break
    if not check(bool(ip) and ip != "down", "board joined the LAN", status.strip().splitlines()[-1] if status.strip() else "no output"):
        raise SystemExit(1)
    print("  board ip:", ip)
    print("  " + status.strip().splitlines()[-1])

    ping = subprocess.run(["ping", "-c", "2", "-W", "1", ip], capture_output=True, text=True)
    check(ping.returncode == 0, "board answers ICMP from the host", ping.stdout.strip().splitlines()[-2] if ping.stdout else "")

    phone = adb("ip -4 addr show wlan0 | grep inet")
    phone_ip = addr(phone)
    check(bool(phone_ip), "phone has a wlan0 address", phone.strip())
    phone_mac = re.search(r"link/ether (\S+)", adb("ip link show wlan0")).group(1)
    print("  phone %s  %s" % (phone_ip, phone_mac))

    neigh0 = adb("ip neigh show " + gw_ip)
    real_gw = re.search(r"lladdr (\S+)", neigh0).group(1)
    check(real_gw != phone_mac, "gateway MAC read from the phone", real_gw)
    print("  gateway", real_gw)

    print("== cold cache (what a just-booted client has)")
    adb("ip neigh del " + gw_ip + " dev wlan0")
    check("lladdr" not in adb("ip neigh show " + gw_ip), "phone's gateway entry deleted")

    cap = start_capture()
    print("  tcpdump running on the phone")

    print("== ARP pre-warm + poison")
    out = board.cmd("dnsinject rule * " + BOARD_DNS_ANSWER, 1.5)
    check("ok=1" in out, "DNS rule installed", out.strip()[-160:])
    out = board.cmd("dnsinject arp " + phone_ip, 14)
    arp_ok = re.search(r"arp ok=(\d)", out)
    if not check(bool(arp_ok) and arp_ok.group(1) == "1", "ARP pair armed", out.strip()[-200:]):
        raise SystemExit(1)
    board_ip_mac = None
    for _ in range(6):
        time.sleep(0.6)
        line = adb("ip neigh show " + gw_ip)
        m = re.search(r"lladdr (\S+)", line)
        if m and m.group(1) != real_gw:
            board_ip_mac = m.group(1)
            break
    check(bool(board_ip_mac), "phone's gateway entry moved off the real router", line.strip())
    if board_ip_mac:
        print("  gateway now", board_ip_mac)

    print("== resolver pinning (live answers)")
    start = board.cmd("dnsinject start", 1.5)
    if not check("ok=1" in start, "DNS engine started", start.strip()[-160:]):
        raise SystemExit(1)
    tag = "%04x" % random.getrandbits(16)
    adb("ping -c1 -W1 q1-%s.example" % tag, timeout=15)
    board.cmd("tune set mitm.dns_ttl 30", 1.0)
    adb("ping -c1 -W1 q2-%s.example" % tag, timeout=15)
    board.cmd("tune set mitm.dns_ttl 5", 1.0)
    time.sleep(2.5)  # at least one retire RA period (1500 ms + 10/pair)

    print("== stop and give the gateway back")
    stop = board.cmd("mitm stop", 1.5)
    check("pairs=0" in stop, "mitm stop cleared the pairs", stop.strip()[-200:])
    for _ in range(8):
        time.sleep(0.6)
        line = adb("ip neigh show " + gw_ip)
        m = re.search(r"lladdr (\S+)", line)
        if m and m.group(1) == real_gw:
            break
    check(bool(m) and m.group(1) == real_gw, "phone's gateway entry restored to the router", line.strip())

    time.sleep(0.5)
    blob = stop_capture(cap)
    cap = None
    check(len(blob) > 24, "pcap collected from the phone", "%d bytes" % len(blob))
    ev = parse(blob)
    print("  captured: %d arp, %d ra, %d dns answers" % (len(ev["arp"]), len(ev["ra"]), len(ev["dns"])))
    with open(os.path.join(os.path.dirname(PCAP_LOCAL), "t56_live.txt"), "w") as fh:
        fh.write(repr(ev))

    print("== ARP pre-warm on the wire")
    pre = [a for a in ev["arp"] if a["op"] == 1 and a["sha"] == real_gw and a["spa"] == gw_ip and a["tpa"] == phone_ip]
    poison = [a for a in ev["arp"] if a["op"] == 2 and a["spa"] == gw_ip and a["dst"] == phone_mac]
    check(bool(pre), "pre-warm request with the real gateway MAC and IP", "none captured")
    check(bool(poison), "poison reply claiming the gateway", "none captured")
    if pre and poison:
        check(ev["arp"].index(pre[0]) < ev["arp"].index(poison[0]),
              "pre-warm precedes the first poison claim",
              "pre #%d, poison #%d" % (ev["arp"].index(pre[0]), ev["arp"].index(poison[0])))
        check(pre[0]["dst"] == phone_mac, "pre-warm is unicast to the victim", pre[0]["dst"])
        check(poison[0]["sha"] == board_ip_mac, "poison carries the board's MAC", "%s vs %s" % (poison[0]["sha"], board_ip_mac))

    print("== retire RA on the wire")
    check(bool(ev["ra"]), "RA captured on the phone", "none")
    if ev["ra"]:
        ra = ev["ra"][0]
        check(ra["dst"] == phone_mac, "RA is unicast to the victim", ra["dst"])
        check(ra["lifetime"] == 0, "router lifetime is 0", str(ra["lifetime"]))
        check(bool(ra["rdnss"]), "RDNSS options present", str(ra["rdnss"]))
        check(ra["zero"] == len(ra["rdnss"]) and ra["zero"] > 0, "every RDNSS lifetime is 0", str(ra["rdnss"]))
        check(ra["checksum"], "ICMPv6 checksum valid on the wire")
        check(ra["src"] == real_gw, "RA source is the gateway link-local MAC", ra["src"])

    print("== resolver pinning on the wire")
    ttls = [d["ttl"] for d in ev["dns"] if d["ip"] == BOARD_DNS_ANSWER]
    check(bool(ttls), "board answered the phone's queries", str(ev["dns"][:3]))
    if ttls:
        check(5 in ttls, "an answer carried the default 5 s TTL", str(ttls))
        check(30 in ttls, "an answer carried the tuned 30 s TTL", str(ttls))
        check(all(d["src"] == gw_ip for d in ev["dns"] if d["ip"] == BOARD_DNS_ANSWER),
              "answers come from the gateway address", str([d["src"] for d in ev["dns"]][:3]))
finally:
    try:
        board.cmd("mitm stop", 1.0)
        board.cmd("tune set mitm.dns_ttl 5", 0.8)
        board.cmd("wifi off", 1.0)
    except Exception:
        pass
    board.close()
    if cap is not None:
        stop_capture(cap)

print("\n%d passed, %d failed, %d skipped" % (passes, fails, skips))
sys.exit(1 if fails else 0)
