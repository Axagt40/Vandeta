#!/usr/bin/env python3
"""Vandeta 1.5: the MITM hardening batch (Tasks.txt items 1-3).

One build carries all three:

  1. ARP pre-warm - `_pairAdd` sends two ARP requests carrying the *real*
     gateway/target MACs before the poison, so the claim lands on a warm
     neighbour entry instead of racing a cold cache after a reboot;
  2. retire RA - the RDNSS options name the resolvers learned from the
     gateway's own advertisements (EUI-64 only as a fallback) and every
     lifetime is 0;
  3. resolver pinning - the pinned-answer TTL is `mitm.dns_ttl` (0..300 s)
     and a stop forces 0.

`mitm selftest` builds the frames on the board; this driver asserts on the
reported fields and recomputes the ICMPv6 checksum from the hex, so a wrong
lifetime, option count or checksum fails without a second device.

    python3 tools/tests/t55_mitm_batch.py [port]
"""
import os
import re
import subprocess
import sys
import tempfile

PORT = sys.argv[1] if len(sys.argv) > 1 else "/dev/ttyACM0"
ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
TOOL = os.path.join(ROOT, "FREEBUFF", "tools", "usb_debug.py")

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


def skip(what, why):
    global skips
    skips += 1
    print("  SKIP  " + what + "  [" + why + "]")


def batch(commands, timeout=240):
    fd, path = tempfile.mkstemp(prefix="t55_", suffix=".cmd")
    try:
        with os.fdopen(fd, "w") as fh:
            fh.write("\n".join(commands) + "\n")
        r = subprocess.run(
            [sys.executable, TOOL, PORT, "batch", path], capture_output=True, text=True, timeout=timeout
        )
        return (r.stdout or "") + (r.stderr or "")
    finally:
        os.remove(path)


def checksum_ok(frame):
    """ICMPv6 checksum over the IPv6 pseudo-header and the RA body."""
    icmp = frame[54:]
    pseudo = frame[22:38] + frame[38:54] + len(icmp).to_bytes(4, "big") + b"\x00\x00\x00" + bytes([58])
    data = pseudo + icmp
    if len(data) % 2:
        data += b"\x00"
    total = sum(int.from_bytes(data[i:i + 2], "big") for i in range(0, len(data), 2))
    while total >> 16:
        total = (total & 0xFFFF) + (total >> 16)
    return total == 0xFFFF


# One port open only: opening the CDC port resets the board, so polling
# `mitm status` in separate sessions kept rebooting it and the join never
# finished. `wifi on` joins the stored profile inside this same session.
out = batch(
    [
        "usbdebug on",
        "wifi on",
        "mitm status",
        "mitm selftest",
        "tune set mitm.dns_ttl 30",
        "mitm selftest",
        "tune set mitm.dns_ttl 400",
        "mitm selftest",
        "tune set mitm.dns_ttl 5",
        "dnsinject rule * 192.0.2.7",
        "dnsinject start",
        "dnsinject stop",
        "mitm selftest",
        "tune get mitm.dns_ttl",
    ]
)

ra = re.findall(
    r"selftest RA len=(\d+) router_lifetime=(-?\d+) rdnss=(\d+) zero=(\d+) hex=([0-9a-f]+)", out
)
arp = re.findall(r"selftest ARP op=(\d+) target_dir=(\d+) gateway_dir=(\d+)", out)
dns = re.findall(r"selftest DNS pttl=(\d+) answer_ttl=(-?\d+) len=(\d+)", out)

print("== retire RA (learned RDNSS, lifetime 0)")
check(len(ra) == 4, "four selftest runs returned an RA", "got %d" % len(ra))
if ra:
    length, lifetime, count, zero, hexs = ra[0]
    length, lifetime, count, zero = int(length), int(lifetime), int(count), int(zero)
    check(lifetime == 0, "router lifetime is 0", str(lifetime) + " s")
    check(count >= 1, "at least one RDNSS option", str(count))
    check(zero == count, "every RDNSS lifetime is 0", "%d of %d" % (zero, count))
    check(length == 14 + 40 + 16 + 24 * count, "RA length matches the option count", str(length))
    frame = bytes.fromhex(hexs) if re.fullmatch(r"[0-9a-f]*", hexs) else b""
    check(len(frame) == length, "hex carries the whole frame", "%d/%d" % (len(frame), length))
    if len(frame) == length and length > 54:
        check(frame[12:14] == b"\x86\xdd", "ethertype is IPv6", frame[12:14].hex())
        payload = int.from_bytes(frame[18:20], "big")
        check(payload == length - 54, "IPv6 payload length", str(payload))
        check(frame[20] == 58, "next header is ICMPv6", str(frame[20]))
        check(frame[54] == 134, "ICMPv6 type is Router Advertisement", str(frame[54]))
        check(checksum_ok(frame), "ICMPv6 checksum valid", "")
        check(frame[60:62] == b"\x00\x00", "RA router lifetime bytes are zero", frame[60:62].hex())

print("== ARP pre-warm (real identities, request)")
check(len(arp) == 4, "four selftest runs returned an ARP pair", "got %d" % len(arp))
if arp:
    op, target_dir, gateway_dir = map(int, arp[0])
    check(op == 1, "pre-warm opcode is ARP request", str(op))
    check(target_dir == 1, "target direction carries gateway MAC/IP", str(target_dir))
    check(gateway_dir == 1, "gateway direction carries target MAC/IP", str(gateway_dir))

print("== resolver pinning (configurable, 0 on stop)")
check(len(dns) == 4, "four selftest runs returned a DNS answer", "got %d" % len(dns))
if len(dns) == 4:
    vals = [(int(p), int(a)) for p, a, _ in dns]
    check(vals[0] == (5, 5), "default pinned TTL is 5 s", str(vals[0]))
    check(vals[1] == (30, 30), "tune set 30 reaches the answer", str(vals[1]))
    check(vals[2] == (300, 300), "400 clamps to the 300 s maximum", str(vals[2]))
    started = re.search(r"dnsinject start ok=(\d)", out)
    if started and started.group(1) == "1":
        check(vals[3] == (0, 0), "a stop forces the queued answer to TTL 0", str(vals[3]))
    else:
        skip("a stop forces the queued answer to TTL 0", "DNS engine did not start (station down?)")
    check(all(p == a for p, a in vals), "reported pttl equals the answer TTL", str(vals))
    check("mitm.dns_ttl = 5" in out, "tunable still holds 5 after the run", "")

print("\n%d passed, %d failed, %d skipped" % (passes, fails, skips))
sys.exit(1 if fails else 0)
