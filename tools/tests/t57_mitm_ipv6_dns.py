#!/usr/bin/env python3
"""Vandeta 1.6: the IPv6 answer path, re-parsed from the board's own selftest.

`mitm selftest` builds one IPv6/UDP/53 DNS answer, one Neighbor Advertisement
and one DNS question behind a hop-by-hop extension header, and prints all three
as hex. This driver parses that hex on its own -
it does not trust the `cksum=` field the firmware reports - and recomputes the
UDP checksum over the IPv6 pseudo-header. Three failure modes that a live client
cannot show you are caught here:

  * a UDP checksum of 0, which is "no checksum" in IPv4 and illegal over IPv6
    (a receiver drops the datagram without a trace);
  * a wrong upper-layer length, which the pseudo-header sum covers;
  * an answer built for the wrong source address, which the client will not
    accept because it never asked that server.

The negative controls mutate the frame and require the check to fail, so a
verifier that always says "ok" cannot pass this file.

    python3 tools/tests/t57_mitm_ipv6_dns.py [/dev/ttyACM0]
    python3 tools/tests/t57_mitm_ipv6_dns.py --log tmp/selftest_324.log

The `--log` form needs no board: it parses a saved `mitm selftest` transcript
(the console output of one run), which is what a CI job or a bug report carries.
"""
import argparse
import ipaddress
import os
import re
import struct
import sys
import time

passes = 0
fails = 0


def check(ok, what, detail=""):
    global passes, fails
    if ok:
        passes += 1
        print("  PASS  " + what)
    else:
        fails += 1
        print("  FAIL  " + what + (("  [" + detail + "]") if detail else ""))
    return ok


def fold(data):
    if len(data) % 2:
        data += b"\x00"
    total = sum(struct.unpack(">%dH" % (len(data) // 2), data))
    while total >> 16:
        total = (total & 0xFFFF) + (total >> 16)
    return total


def udp6_checksum_ok(src6, dst6, udp):
    """True when the UDP datagram folds to 0xFFFF over the IPv6 pseudo-header."""
    if len(udp) < 8:
        return False
    pseudo = src6 + dst6 + struct.pack(">I", len(udp)) + b"\x00\x00\x00" + bytes([17])
    return fold(pseudo + udp) == 0xFFFF


def icmp6_checksum_ok(src6, dst6, icmp):
    pseudo = src6 + dst6 + struct.pack(">I", len(icmp)) + b"\x00\x00\x00" + bytes([58])
    return fold(pseudo + icmp) == 0xFFFF


def eui64(mac):
    b = bytes(int(x, 16) for x in mac.split(":"))
    return ipaddress.IPv6Address(
        b"\xfe\x80" + b"\x00" * 6 + bytes([b[0] ^ 0x02, b[1], b[2], 0xFF, 0xFE, b[3], b[4], b[5]])
    )


def dns_question(payload):
    """(name, qtype) of the first question, walking the labels."""
    if len(payload) < 12:
        return None, None
    off = 12
    labels = []
    while off < len(payload) and payload[off] != 0:
        n = payload[off] & 0x3F
        if n == 0 or off + 1 + n > len(payload):
            return None, None
        labels.append(payload[off + 1:off + 1 + n].decode("ascii", "replace"))
        off += 1 + n
    if off + 5 > len(payload):
        return None, None
    return ".".join(labels), struct.unpack(">H", payload[off + 1:off + 3])[0]


def dns_first_answer(payload, qend):
    """(type, ttl, rdata) of the first answer record."""
    off = qend
    if payload[off] & 0xC0 == 0xC0:
        off += 2
    else:
        while off < len(payload) and payload[off]:
            off += payload[off] + 1
        off += 1
    if off + 10 > len(payload):
        return None
    rtype, _rclass, ttl, rdlen = struct.unpack(">HHIH", payload[off:off + 10])
    off += 10
    return rtype, ttl, payload[off:off + rdlen]


def run_selftest(port):
    try:
        import serial
    except ImportError:
        sys.exit("pyserial is required for the live form; use --log FILE instead")

    s = serial.Serial(port, 115200, timeout=0.05)
    s.dtr = True
    s.rts = False
    time.sleep(8)  # the CDC port resets the board
    s.reset_input_buffer()
    buf = b""
    for line in ("usbdebug on", "mitm selftest"):
        s.write((line + "\n").encode())
        s.flush()
        end = time.time() + 3.0
        while time.time() < end:
            chunk = s.read(4096)
            if chunk:
                buf += chunk
    s.close()
    return buf.decode("utf-8", "replace")


ap = argparse.ArgumentParser()
ap.add_argument("port", nargs="?", default="/dev/ttyACM0")
ap.add_argument("--log", help="parse a saved `mitm selftest` transcript instead of the board")
args = ap.parse_args()

if args.log:
    text = open(args.log, "r", errors="replace").read()
    print("== parsing %s" % os.path.basename(args.log))
else:
    text = run_selftest(args.port)
    print("== mitm selftest on %s" % args.port)

# The selftest builds the victim and gateway from these MACs; the answer must be
# addressed to the EUI-64 of each, which is what the client's ND cache holds.
VICTIM_MAC = "02:11:22:33:44:55"
GATEWAY_MAC = "02:aa:bb:cc:dd:ee"

v6 = re.findall(
    r"selftest IPv6DNS len=(\d+) v6=(\d) udp=(\d) addr=(\d) cksum=(\d) hex=([0-9a-f]*)", text
)
nd = re.findall(
    r"selftest ND len=(\d+) type=(\d) target=(\d) opt=(\d) cksum=(\d) hex=([0-9a-f]*)", text
)
pttl = re.findall(r"selftest DNS pttl=(\d+) answer_ttl=(-?\d+) len=(\d+)", text)

print("== IPv6/UDP/53 answer frame")
if not check(len(v6) == 1, "selftest printed one IPv6DNS line", "got %d" % len(v6)):
    print("\n%d passed, %d failed" % (passes, fails))
    sys.exit(1)

length, v6ok, udpok, addrok, cksumok, hexs = v6[0]
length = int(length)
check(v6ok == "1" and udpok == "1" and addrok == "1", "board reports v6/udp/addr all set",
      "v6=%s udp=%s addr=%s" % (v6ok, udpok, addrok))
frame = bytes.fromhex(hexs)
check(len(frame) == length, "hex carries the whole frame", "%d/%d bytes" % (len(frame), length))

if len(frame) >= 54:
    src6, dst6 = frame[22:38], frame[38:54]
    udp = frame[54:]
    ip6 = frame[14:54]
    dns6 = udp[8:]

    check(frame[12:14] == b"\x86\xdd", "ethertype is IPv6", frame[12:14].hex())
    check(ip6[0] >> 4 == 6, "version is 6", str(ip6[0] >> 4))
    check(struct.unpack(">H", ip6[4:6])[0] == len(udp), "IPv6 payload length covers the datagram",
          "%d vs %d" % (struct.unpack(">H", ip6[4:6])[0], len(udp)))
    check(ip6[6] == 17, "next header is UDP", str(ip6[6]))
    check(ip6[7] == 64, "hop limit is 64", str(ip6[7]))
    check(ipaddress.IPv6Address(src6) == eui64(GATEWAY_MAC),
          "source is the gateway's link-local (EUI-64)", str(ipaddress.IPv6Address(src6)))
    check(ipaddress.IPv6Address(dst6) == eui64(VICTIM_MAC),
          "destination is the client's link-local", str(ipaddress.IPv6Address(dst6)))

    sport, dport, ulen, stored = struct.unpack(">HHHH", udp[:8])
    check((sport, dport) == (53, 5353), "ports are 53 -> 5353", "%d -> %d" % (sport, dport))
    check(ulen == len(udp), "UDP length covers the datagram", "%d vs %d" % (ulen, len(udp)))
    check(stored != 0, "UDP checksum is not zero (mandatory over IPv6)", "0x%04x" % stored)
    check(udp6_checksum_ok(src6, dst6, udp), "UDP checksum verifies over the pseudo-header",
          "0x%04x" % stored)
    check(cksumok == "1", "board's own cksum flag agrees", cksumok)

    name, qtype = dns_question(dns6)
    check(name == "selftest.invalid", "question name survives the round trip", str(name))
    check(qtype == 1, "question type is A", str(qtype))
    txid, flags, qd, an = struct.unpack(">HHHH", dns6[:8])
    check(txid == 0x4321, "transaction id is the one the builder was given", "0x%04x" % txid)
    check(bool(flags & 0x8000), "QR=1 (a response)", "0x%04x" % flags)
    check(bool(flags & 0x0080), "RA=1 (recursion available)", "0x%04x" % flags)
    check(flags & 0x000F == 0, "RCODE is NOERROR", str(flags & 0xF))
    check((qd, an) == (1, 1), "one question, one answer", "qd=%d an=%d" % (qd, an))

    qend = 12
    while dns6[qend] != 0:
        qend += dns6[qend] + 1
    qend += 5
    ans = dns_first_answer(dns6, qend)
    if ans:
        rtype, ttl, rdata = ans
        check(rtype == 1 and len(rdata) == 4, "answer is an A record", str(rtype))
        check(".".join(str(x) for x in rdata) == "192.0.2.7", "answer carries the pinned address",
              ".".join(str(x) for x in rdata))
        if pttl:
            check(ttl == int(pttl[0][0]), "answer TTL equals the pinned TTL",
                  "%d vs %d" % (ttl, int(pttl[0][0])))
    else:
        check(False, "an answer record is present", "no A record")

    print("== negative controls (the verifier must reject these)")
    bad = bytearray(frame)
    bad[54 + 8 + 12] ^= 0xFF  # one byte of the question name
    check(not udp6_checksum_ok(bytes(bad[22:38]), bytes(bad[38:54]), bytes(bad[54:])),
          "a flipped payload byte breaks the checksum")
    zero = bytearray(frame)
    zero[54 + 6:54 + 8] = b"\x00\x00"
    check(struct.unpack(">H", zero[54 + 6:54 + 8])[0] == 0,
          "zero-checksum variant is the illegal shape", "")
    check(not udp6_checksum_ok(bytes(zero[22:38]), bytes(zero[38:54]), bytes(zero[54:])),
          "a zero UDP checksum does not verify")
else:
    check(False, "frame is at least 54 bytes", str(len(frame)))

print("== Neighbor Advertisement (the claim that makes the answer reachable)")
if check(len(nd) == 1, "selftest printed one ND line", "got %d" % len(nd)):
    nlen, ntype, ntarget, nopt, ncksum, nhex = nd[0]
    nlen = int(nlen)
    nframe = bytes.fromhex(nhex)
    check(ntype == "1" and ntarget == "1" and nopt == "1", "board reports type/target/opt all set",
          "type=%s target=%s opt=%s" % (ntype, ntarget, nopt))
    check(len(nframe) == nlen == 14 + 40 + 32, "frame is one ICMPv6 NA plus its option",
          "%d bytes" % len(nframe))
    if len(nframe) == 14 + 40 + 32:
        nip6 = nframe[14:54]
        nicmp = nframe[54:]
        nsrc, ndst = nip6[8:24], nip6[24:40]
        check(nip6[6] == 58, "next header is ICMPv6", str(nip6[6]))
        check(nip6[7] == 255, "hop limit is 255 (mandatory for ND)", str(nip6[7]))
        check(nicmp[0] == 136, "ICMPv6 type is Neighbor Advertisement", str(nicmp[0]))
        check(nicmp[1] == 0, "code is 0", str(nicmp[1]))
        check(nicmp[4] & 0x20 and not nicmp[4] & 0x40,
              "unsolicited claim carries Override, not Solicited", "0x%02x" % nicmp[4])
        check(nicmp[4] & 0x80 == 0, "R=0 (the board is not claiming to be a router)", "")
        check(ipaddress.IPv6Address(nsrc) == ipaddress.IPv6Address(nicmp[8:24]),
              "source address equals the advertised target", str(ipaddress.IPv6Address(nsrc)))
        check(ipaddress.IPv6Address(nicmp[8:24]) == eui64(GATEWAY_MAC),
              "target is the gateway's link-local", str(ipaddress.IPv6Address(nicmp[8:24])))
        check(ipaddress.IPv6Address(ndst) == eui64(VICTIM_MAC),
              "sent to the client's link-local", str(ipaddress.IPv6Address(ndst)))
        check(icmp6_checksum_ok(nsrc, ndst, nicmp), "ICMPv6 checksum verifies",
              "0x%04x" % struct.unpack(">H", nicmp[2:4])[0])
        check(nicmp[24] == 2 and nicmp[25] == 1, "target link-layer address option is present",
              "%d/%d" % (nicmp[24], nicmp[25]))
        check(nicmp[26:32] == nframe[6:12],
              "option names the frame's own source MAC (the board)", nicmp[26:32].hex())
        check(ncksum == "1", "board's own cksum flag agrees", ncksum)

print("== IPv6 extension-header chain (a real question behind a hop-by-hop header)")


def walk_v6(pkt, base=14):
    """(next header, transport offset) or None, walked from the spec.

    Written independently of the firmware so the two have to agree: this is
    the check that a query behind a hop-by-hop header is followed and a
    fragment is refused.
    """
    if len(pkt) < base + 40:
        return None
    v6 = pkt[base:]
    if v6[0] >> 4 != 6:
        return None
    plen = struct.unpack(">H", v6[4:6])[0]
    end = min(len(v6), 40 + plen)
    off = 40
    nh = v6[6]
    for _ in range(8):
        if nh in (6, 17):
            return nh, off
        if nh in (44, 50, 59):
            return None
        if off + 8 > end:
            return None
        if nh in (0, 43, 60):
            hlen = (v6[off + 1] + 1) * 8
        elif nh == 51:
            hlen = (v6[off + 1] + 2) * 4
        else:
            return None
        if hlen < 8 or off + hlen > end:
            return None
        nh = v6[off]
        off += hlen
    return None


ext = re.findall(
    r"selftest IPv6EXT hbh=(-?\d+) port=(-?\d+) frag=(\d) q=(\S+) qt=(-?\d+)"
    r" hex=([0-9a-f]*) fraghex=([0-9a-f]*)",
    text,
)
if check(len(ext) == 1, "selftest printed one IPv6EXT line", "got %d" % len(ext)):
    hbh, port, frag, qname, qtype, xhex, fhex = ext[0]
    frame = bytes.fromhex(xhex)
    check(walk_v6(frame) == (17, 48),
          "independent walk finds UDP behind the hop-by-hop header", str(walk_v6(frame)))
    check(int(hbh) == 48, "board reports the UDP header at offset 48", hbh)
    if check(len(frame) >= 54 + 8 + 12, "frame carries a DNS question", "%d bytes" % len(frame)):
        ip6 = frame[14:]
        walked = walk_v6(frame)
        udp = frame[14 + walked[1]:] if walked else b""
        check(frame[12:14] == b"\x86\xdd", "ethertype is IPv6", frame[12:14].hex())
        check(ip6[6] == 0, "first next header is hop-by-hop", str(ip6[6]))
        check(ip6[7] == 64, "hop limit is 64", str(ip6[7]))
        check(struct.unpack(">H", ip6[4:6])[0] == len(frame) - 54,
              "payload length covers the chain",
              "%d vs %d" % (struct.unpack(">H", ip6[4:6])[0], len(frame) - 54))
        check(ip6[40] == 17, "hop-by-hop names UDP as its next header", str(ip6[40]))
        check((ip6[41] + 1) * 8 == 8, "hop-by-hop header is one 8-byte unit", str(ip6[41]))
        check(ipaddress.IPv6Address(ip6[8:24]) == eui64("02:11:22:33:44:55"),
              "source is the client's link-local", str(ipaddress.IPv6Address(ip6[8:24])))
        check(ipaddress.IPv6Address(ip6[24:40]) == eui64("02:aa:bb:cc:dd:ee"),
              "destination is the resolver's link-local", str(ipaddress.IPv6Address(ip6[24:40])))
        sport, dport, ulen, _csum = struct.unpack(">HHHH", udp[:8])
        check((sport, dport) == (1234, 53), "ports are 1234 -> 53", "%d -> %d" % (sport, dport))
        check(ulen == len(udp), "UDP length covers the question", "%d vs %d" % (ulen, len(udp)))
        check(int(port) == 53, "board reports the destination port it found", port)
        name, got_type = dns_question(udp[8:])
        check(name == "selftest.invalid", "question behind the chain parses", str(name))
        check(got_type == 1, "question type is A", str(got_type))
        check(qname == "selftest.invalid" and int(qtype) == 1,
              "board's own parse agrees", "%s/%s" % (qname, qtype))

    # The fragment frame is a well-formed fragment with UDP behind it, so the
    # refusal is the walker's rule and not a malformed input.
    fframe = bytes.fromhex(fhex)
    check(len(fframe) >= 14 + 40, "fragment frame is printed whole", "%d bytes" % len(fframe))
    if len(fframe) >= 14 + 40:
        check(fframe[14 + 6] == 44, "fragment frame really is a fragment header",
              str(fframe[14 + 6]))
        check(walk_v6(fframe) is None, "independent walk refuses the fragment")
    check(frag == "1", "board refuses the fragment", frag)

    print("== negative controls (the walk must reject these too)")
    esp = bytearray(frame)
    esp[14 + 40] = 50  # ESP behind the hop-by-hop header
    check(walk_v6(bytes(esp)) is None, "ESP is refused")
    nonh = bytearray(frame)
    nonh[14 + 6] = 59  # no next header
    check(walk_v6(bytes(nonh)) is None, "no-next-header is refused")
    past = bytearray(frame)
    past[14 + 41] = 7  # a 64-byte hop-by-hop header in a 50-byte payload
    check(walk_v6(bytes(past)) is None, "a chain that runs past the payload is refused")

print("\n%d passed, %d failed" % (passes, fails))
sys.exit(1 if fails else 0)
