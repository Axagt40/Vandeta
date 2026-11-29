#!/usr/bin/env python3
"""Tests for netwar/arp.py.

Run: python3 netwar/tests/test_arp.py
No pytest, no root, no interface: the golden run and the rollback run use the
fake link, so the whole file is safe on any machine.
"""
import contextlib
import io
import os
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.abspath(os.path.join(HERE, "..")))

import arp  # noqa: E402
import linkops  # noqa: E402

ROOT = os.path.abspath(os.path.join(HERE, ".."))
FIXTURE = os.path.join(ROOT, "testdata", "recon_181.json")
GOLDEN_TXT = os.path.join(ROOT, "testdata", "golden_181.txt")
GOLDEN_PCAP = os.path.join(ROOT, "testdata", "golden_181.pcap")


def surface():
    args = arp.build_parser().parse_args([])
    site = arp.load_site(args)
    rows = arp.read_host_file(FIXTURE)
    hosts, dropped = arp.select_hosts(rows, site)
    return site, hosts, dropped


def frames_of(pcap_path):
    with open(pcap_path, "rb") as fh:
        data = fh.read()
    if data[:4] != b"\xd4\xc3\xb2\xa1":
        raise AssertionError("not a little-endian pcap")
    out = []
    off = 24
    while off < len(data):
        _sec, _usec, incl, orig = struct.unpack("<IIII", data[off:off + 16])
        off += 16
        frame = data[off:off + incl]
        assert len(frame) == orig == 42
        out.append(frame)
        off += incl
    return out


class FixtureTests(unittest.TestCase):
    def test_fixture_size(self):
        site, hosts, dropped = surface()
        self.assertEqual(len(hosts), 181)
        self.assertEqual(dropped, 0)
        self.assertEqual(len({h.ip for h in hosts}), 181)
        self.assertEqual(len({h.mac for h in hosts}), 181)

    def test_gateway_self_and_exclude_are_dropped(self):
        site, hosts, _ = surface()
        rows = [(site["gateway_ip"], site["gateway_mac"]),
                (site["my_ip"], "02:00:5a:00:00:99"),
                ("192.168.50.90", "02:00:5a:00:00:98")] + \
               [(h.ip, h.mac) for h in hosts]
        site["exclude_nets"] = [arp.ipaddress.ip_network("192.168.50.90/32")]
        kept, dropped = arp.select_hosts(rows, site)
        self.assertEqual(len(kept), 180)
        self.assertEqual(dropped, 4)
        self.assertNotIn(site["gateway_ip"], [h.ip for h in kept])
        self.assertNotIn(site["my_ip"], [h.ip for h in kept])
        self.assertNotIn("192.168.50.90", [h.ip for h in kept])


class FrameTests(unittest.TestCase):
    def setUp(self):
        self.site, self.hosts, _ = surface()

    def test_every_claim_is_broadcast(self):
        # Task001: client isolation drops unicast, so op=2 must carry ff:ff..
        for host in self.hosts:
            frame = arp.poison_broadcast(host, self.site)
            self.assertEqual(frame[0:6], b"\xff" * 6)
            self.assertEqual(struct.unpack("!H", frame[20:22])[0], arp.ARP_REP)
            self.assertEqual(frame[22:28], arp.mac_bytes(self.site["my_mac"]))
            self.assertEqual(frame[28:32], arp.ip_bytes(self.site["gateway_ip"]))
            self.assertEqual(frame[32:38], arp.mac_bytes(host.mac))
            self.assertEqual(struct.unpack("!H", frame[12:14])[0], arp.ETH_P_ARP)

    def test_op1_twin(self):
        # Task002: same claim, tha zero, tpa host IP, right after op=2
        for host in self.hosts[:20]:
            rep = arp.poison_broadcast(host, self.site)
            req = arp.poison_request(host, self.site)
            self.assertEqual(req[0:6], b"\xff" * 6)
            self.assertEqual(struct.unpack("!H", req[20:22])[0], arp.ARP_REQ)
            self.assertEqual(req[22:28], rep[22:28])      # sha
            self.assertEqual(req[28:32], rep[28:32])      # spa
            self.assertEqual(req[32:38], b"\x00" * 6)     # tha
            self.assertEqual(req[38:42], rep[38:42])      # tpa
            self.assertEqual(req[:20], rep[:20])          # eth + arp header
            self.assertEqual(req[21], 1)                  # op=1
            self.assertEqual(rep[21], 2)                  # op=2
            self.assertEqual(req[22:32], rep[22:32])      # sha + spa
            self.assertEqual(req[32:38], b"\x00" * 6)     # tha zero
            self.assertEqual(req[38:42], rep[38:42])      # tpa host IP

    def test_gateway_claim_is_broadcast(self):
        # Task 1: the gateway pass is broadcast too - an isolated segment
        # drops a unicast claim before the gateway ever sees it.
        for host in self.hosts[:20]:
            frame = arp.poison_gateway(host, self.site)
            self.assertEqual(frame[0:6], b"\xff" * 6)
            self.assertEqual(struct.unpack("!H", frame[20:22])[0], arp.ARP_REP)
            self.assertEqual(frame[22:28], arp.mac_bytes(self.site["my_mac"]))
            self.assertEqual(frame[28:32], arp.ip_bytes(host.ip))
            self.assertEqual(frame[32:38], arp.mac_bytes(self.site["gateway_mac"]))
            self.assertEqual(frame[38:42], arp.ip_bytes(self.site["gateway_ip"]))

    def test_rollback_frame(self):
        # Task006: real gateway MAC in the payload, broadcast, our L2 source
        host = self.hosts[0]
        frame = arp.restore_frame(host, self.site)
        self.assertEqual(frame[0:6], b"\xff" * 6)
        self.assertEqual(frame[6:12], arp.mac_bytes(self.site["my_mac"]))
        self.assertEqual(frame[22:28], arp.mac_bytes(self.site["gateway_mac"]))
        self.assertEqual(frame[28:32], arp.ip_bytes(self.site["gateway_ip"]))
        self.assertEqual(frame[38:42], arp.ip_bytes(host.ip))

    def test_source_is_the_station_on_every_frame(self):
        # Task 2 item 1: destination is broadcast byte for byte on all four
        # cut frames and the restore frame, and the source stays our MAC.
        host = self.hosts[0]
        mine = arp.mac_bytes(self.site["my_mac"])
        frames = [arp.poison_broadcast(host, self.site),
                  arp.poison_request(host, self.site),
                  arp.poison_gateway(host, self.site),
                  arp.restore_frame(host, self.site)]
        for frame in frames:
            self.assertEqual(frame[:6], b"\xff" * 6)
            self.assertEqual(frame[6:12], mine)
            self.assertEqual(struct.unpack("!H", frame[12:14])[0],
                             arp.ETH_P_ARP)


class ScheduleTests(unittest.TestCase):
    def setUp(self):
        _, self.hosts, _ = surface()

    def test_partition_for_each_worker_count(self):
        # Task003: every entry to exactly one worker, union covers the table
        for n in range(1, 9):
            plan = arp.build_plan(self.hosts, n, 300, op1_only=False)
            self.assertEqual(plan["workers"], min(n, len(self.hosts)))
            seen = []
            for entry in plan["groups"]:
                seen.extend(entry["hosts"])
            self.assertEqual(len(seen), len(self.hosts))
            self.assertEqual(len({h.ip for h in seen}), len(self.hosts))
            self.assertEqual({h.ip for h in seen},
                             {h.ip for h in self.hosts})

    def test_entry_goes_to_i_mod_n(self):
        ordered = sorted(self.hosts, key=lambda h: arp.ipkey(h.ip))
        for n in (1, 2, 3, 5, 8):
            plan = arp.build_plan(ordered, n, 300, op1_only=False)
            for index, entry in enumerate(plan["groups"]):
                for host in entry["hosts"]:
                    pos = ordered.index(host)
                    self.assertEqual(pos % plan["workers"], index)

    def test_plan_is_the_shard_without_pacing(self):
        # Task 3: a pass is the whole shard; no per-target offset or spacing
        plan = arp.build_plan(self.hosts, 4, 5000, op1_only=False)
        self.assertEqual(plan["pass_interval_ms"], 5000)
        for entry in plan["groups"]:
            self.assertEqual(sorted(entry), ["hosts", "index"])

    def test_120_fps_cap(self):
        # Task003: 181 hosts * 3 frames in a 300 ms pass is over the cap
        plan = arp.build_plan(self.hosts, 1, 300, op1_only=False)
        self.assertEqual(plan["total_frames"], 543)
        self.assertGreater(plan["floor_ms"], 300)
        self.assertAlmostEqual(plan["pass_interval_ms"], 543000.0 / 120)
        self.assertLessEqual(plan["rate_fps"], 120.0 + 1e-9)
        plan = arp.build_plan(self.hosts, 8, 60000, op1_only=False)
        self.assertAlmostEqual(plan["pass_interval_ms"], 60000)

    def test_dai_plan_is_op1_only(self):
        # 400 ms is the DAI interval, but the 120 fps cap still wins at 181 hosts
        plan = arp.build_plan(self.hosts, 1, 400, op1_only=True)
        self.assertEqual(plan["total_frames"], 181)
        self.assertAlmostEqual(plan["pass_interval_ms"], 181000.0 / 120)
        self.assertLessEqual(plan["rate_fps"], 120.0 + 1e-9)

    def test_overrun_warns_and_keeps_the_interval(self):
        # Task 4: a measured pass below the interval is silent; above it the
        # warning names the configured value and does not lower it
        self.assertIsNone(arp.overrun_line(300, 300))
        line = arp.overrun_line(412, 300)
        self.assertIn("pass overrun", line)
        self.assertIn("pass_interval_ms=300", line)


class PassTests(unittest.TestCase):
    def setUp(self):
        self.site, self.hosts, _ = surface()

    def test_pass_is_a_burst_of_3n_frames(self):
        # Task 3: the whole shard goes out back to back, then the caller sleeps
        sent = []
        sink = type("Sink", (), {"send": lambda _self, frame: sent.append(frame)})()
        stop = threading.Event()
        subset = self.hosts[:20]
        plan, duration = arp.run_pass(self.site, subset, sink, stop, 1, False)
        self.assertEqual(len(sent), 60)
        self.assertEqual(plan["total_frames"], 60)
        self.assertLess(duration, 200)
        self.assertEqual(len({frame[:6] for frame in sent}), 1)
        self.assertEqual(list(sent[0][:6]), [0xFF] * 6)


class RATests(unittest.TestCase):
    def setUp(self):
        self.site, self.hosts, _ = surface()

    def test_ra_goes_out_twice_per_host(self):
        # Task 1: all-nodes multicast and unicast to the host MAC, station src
        macs = [h.mac for h in self.hosts[:3]]
        frames = linkops.ra_frames(self.site["my_mac"], macs)
        self.assertEqual(len(frames), 6)
        mine = arp.mac_bytes(self.site["my_mac"])
        for index, mac in enumerate(macs):
            multicast, unicast = frames[2 * index], frames[2 * index + 1]
            self.assertEqual(multicast[0:6], b"\x33\x33\x00\x00\x00\x01")
            self.assertEqual(unicast[0:6], arp.mac_bytes(mac))
            for frame in (multicast, unicast):
                self.assertEqual(frame[6:12], mine)
                self.assertEqual(frame[54], 134)

    def test_ra_without_hosts_is_one_multicast(self):
        frames = linkops.ra_frames(self.site["my_mac"], [])
        self.assertEqual(len(frames), 1)
        self.assertEqual(frames[0][0:6], b"\x33\x33\x00\x00\x00\x01")


class TrialTests(unittest.TestCase):
    def setUp(self):
        self.site, self.hosts, _ = surface()

    def trial_with(self, answers):
        calls = []

        def fake(cmd, timeout=5):
            calls.append(cmd)
            return 0, answers.get(cmd[-1], "")

        original = arp.run_quiet
        arp.run_quiet = fake
        try:
            with contextlib.redirect_stdout(io.StringIO()) as out:
                verdict = arp.trial(self.site, self.hosts[0], None,
                                    simulate=False, seconds=0.01)
        finally:
            arp.run_quiet = original
        return verdict, out.getvalue(), calls

    def test_phase_a_gateway_silent_is_blocked(self):
        # Task 2: the gateway must answer arping too, not only the host
        verdict, out, calls = self.trial_with({})
        self.assertEqual(verdict, "blocked")
        self.assertIn("ARP blocked", out)
        self.assertEqual(calls[0][-1], self.site["gateway_ip"])

    def test_phase_a_host_silent_is_blocked(self):
        verdict, out, calls = self.trial_with(
            {self.site["gateway_ip"]: "reply " + self.site["gateway_mac"]})
        self.assertEqual(verdict, "blocked")
        self.assertIn("ARP blocked", out)
        self.assertEqual(calls[1][-1], self.hosts[0].ip)


class GoldenTests(unittest.TestCase):
    def run_dry(self, tmp, *extra):
        pcap = os.path.join(tmp, "golden_181.pcap")
        proc = subprocess.run(
            [sys.executable, os.path.join(ROOT, "arp.py"),
             "--dry-run", "--hosts", FIXTURE, "--pcap", pcap] + list(extra),
            capture_output=True, text=True, timeout=120)
        self.assertEqual(proc.returncode, 0, proc.stderr)
        return proc.stdout.encode(), pcap

    def test_golden_byte_for_byte(self):
        # Task001/002: --dry-run against the fixtures, byte for byte
        with tempfile.TemporaryDirectory() as tmp:
            out, pcap = self.run_dry(tmp)
            with open(GOLDEN_TXT, "rb") as fh:
                self.assertEqual(out, fh.read())
            with open(GOLDEN_PCAP, "rb") as fh:
                want = fh.read()
            with open(pcap, "rb") as fh:
                self.assertEqual(fh.read(), want)

    def test_golden_frames_are_the_pair_and_the_gateway_pass(self):
        with tempfile.TemporaryDirectory() as tmp:
            out, pcap = self.run_dry(tmp)
            frames = frames_of(pcap)
            self.assertEqual(len(frames), 543)
            self.assertEqual(frames[0][0:6], b"\xff" * 6)
            self.assertEqual(struct.unpack("!H", frames[0][20:22])[0], 2)
            self.assertEqual(struct.unpack("!H", frames[1][20:22])[0], 1)
            # the gateway pass is the last 181 frames, broadcast like the rest
            for frame in frames[-181:]:
                self.assertEqual(frame[0:6], b"\xff" * 6)


class RunTests(unittest.TestCase):
    def test_fake_link_timeout_and_rollback_order(self):
        # Task006: timeout fires, rollback order correct, exit 0
        with tempfile.TemporaryDirectory() as tmp:
            pcap = os.path.join(tmp, "run.pcap")
            proc = subprocess.run(
                [sys.executable, os.path.join(ROOT, "arp.py"),
                 "--fake-link", pcap, "--hosts", FIXTURE,
                 "--timeout-s", "0.3", "--engage", "--trial-result", "pass"],
                capture_output=True, text=True, timeout=60)
            self.assertEqual(proc.returncode, 0, proc.stderr)
            out = proc.stdout
            self.assertIn("timeout_s=0.3 reached", out)
            i_timeout = out.index("timeout_s=0.3 reached")
            i_frames = out.index("rollback: restore frames written=")
            i_power = out.index("rollback: iw dev wlan0 set power_save")
            i_neigh = out.index("rollback: ip neigh replace 192.168.50.1")
            self.assertLess(i_timeout, i_frames)
            self.assertLess(i_frames, i_power)
            self.assertLess(i_power, i_neigh)
            self.assertIn("done: exit 0", out)
            frames = frames_of(pcap)
            # 2 restore rounds after the run, one broadcast per host per round
            restore = frames[-362:]
            self.assertEqual(len(restore), 362)
            for frame in restore:
                self.assertEqual(frame[0:6], b"\xff" * 6)
                self.assertEqual(frame[22:28],
                                 arp.mac_bytes("fa:92:bf:6d:b8:40"))
                self.assertEqual(frame[28:32], arp.ip_bytes("192.168.50.1"))

    def test_trial_result_dai_switches_to_op1_only(self):
        # Task005: forced DAI branch is reachable without hardware
        with tempfile.TemporaryDirectory() as tmp:
            pcap = os.path.join(tmp, "dai.pcap")
            proc = subprocess.run(
                [sys.executable, os.path.join(ROOT, "arp.py"),
                 "--fake-link", pcap, "--hosts", FIXTURE,
                 "--timeout-s", "0.2", "--trial-result", "dai"],
                capture_output=True, text=True, timeout=60)
            self.assertEqual(proc.returncode, 0, proc.stderr)
            self.assertIn("op=1 only at 400 ms", proc.stdout)
            frames = frames_of(pcap)
            for frame in frames[:10]:
                self.assertEqual(struct.unpack("!H", frame[20:22])[0], 1)

    def test_trial_result_blocked_aborts_before_the_cut(self):
        # Task 2 item 2: phase A failure is its own verdict, not "DAI"
        with tempfile.TemporaryDirectory() as tmp:
            pcap = os.path.join(tmp, "blocked.pcap")
            proc = subprocess.run(
                [sys.executable, os.path.join(ROOT, "arp.py"),
                 "--fake-link", pcap, "--hosts", FIXTURE, "--engage",
                 "--trial-result", "blocked"],
                capture_output=True, text=True, timeout=60)
            self.assertEqual(proc.returncode, 1, proc.stdout)
            self.assertIn("ARP blocked", proc.stdout)
            self.assertIn("forced result=blocked", proc.stdout)

    def test_small_host_table_is_refused(self):
        with tempfile.TemporaryDirectory() as tmp:
            fixture = os.path.join(tmp, "small.json")
            with open(fixture, "w") as fh:
                fh.write('{"hosts": [{"ip": "192.168.50.3", '
                         '"mac": "02:00:00:00:00:03"}]}')
            proc = subprocess.run(
                [sys.executable, os.path.join(ROOT, "arp.py"),
                 "--dry-run", "--hosts", fixture, "--pcap",
                 os.path.join(tmp, "x.pcap")],
                capture_output=True, text=True, timeout=30)
            self.assertEqual(proc.returncode, 2)
            self.assertIn("need at least 20", proc.stdout)


class ControlTests(unittest.TestCase):
    def test_control_iface_must_differ(self):
        # Task 2: startup assertion, not a runtime surprise
        proc = subprocess.run(
            [sys.executable, os.path.join(ROOT, "arp.py"), "--dry-run",
             "--hosts", FIXTURE, "--control-iface", "wlan0",
             "--iface", "wlan0"],
            capture_output=True, text=True, timeout=30)
        self.assertEqual(proc.returncode, 2)
        self.assertIn("control_iface and iface", proc.stdout)

    def test_engine_control_iface_must_differ(self):
        # Task 2 item 5: the same assertion in the engine, before any socket
        proc = subprocess.run(
            [sys.executable, os.path.join(ROOT, "netwar.py"), "--selftest",
             "--iface", "wlan0", "--control-iface", "wlan0"],
            capture_output=True, text=True, timeout=60)
        self.assertEqual(proc.returncode, 2, proc.stdout)
        self.assertIn("control_iface and iface are the same", proc.stdout)

    def test_control_subnet_and_peers_are_excluded(self):
        # Task 3: the control link's own address/subnet and every peer are
        # added to --exclude without the caller spelling them out.
        site, hosts, _ = surface()
        rows = [(site["gateway_ip"], site["gateway_mac"]),
                (site["my_ip"], "02:00:5a:00:00:99")] + \
               [(h.ip, h.mac) for h in hosts]
        site["exclude_nets"] = [arp.ipaddress.ip_network("192.168.50.77/32"),
                                arp.ipaddress.ip_network("192.168.50.88/32")]
        kept, dropped = arp.select_hosts(rows, site)
        self.assertEqual(len(kept), 179)
        self.assertEqual(dropped, 4)
        self.assertNotIn("192.168.50.77", [h.ip for h in kept])
        self.assertNotIn("192.168.50.88", [h.ip for h in kept])


class LinkopsTests(unittest.TestCase):
    def test_ra_carries_a_dead_router_and_withdraws(self):
        live = linkops.ra_frame("02:00:5a:00:00:01")
        dead = linkops.ra_frame("02:00:5a:00:00:01", withdraw=True)
        self.assertEqual(live[0:6], b"\x33\x33\x00\x00\x00\x01")
        self.assertEqual(live[54], 134)
        self.assertEqual(struct.unpack("!H", live[60:62])[0],
                         linkops.RA_LIFETIME_S)
        self.assertEqual(struct.unpack("!H", dead[60:62])[0], 0)
        # the advertised prefix is documentation space, never the live one
        self.assertIn(socket.inet_pton(socket.AF_INET6, "fd00:dead:beef::"),
                      live)
        self.assertEqual(linkops.ra_withdrawn([live, dead]), True)

    def test_dhcp_offer_points_at_a_dead_gateway(self):
        frame = linkops.dhcp_packet(2, 0x12345678, "02:00:00:00:00:aa",
                                    "192.0.2.55", "192.0.2.254",
                                    linkops.DHCP_DEAD_GATEWAY,
                                    linkops.DHCP_DEAD_DNS)
        self.assertEqual(frame[0:6], b"\xff" * 6)
        self.assertEqual(struct.unpack("!H", frame[12:14])[0], 0x0800)
        udp = 14 + 20
        self.assertEqual(struct.unpack("!H", frame[udp:udp + 2])[0], 67)
        self.assertEqual(struct.unpack("!H", frame[udp + 2:udp + 4])[0], 68)
        payload = frame[udp + 8:]
        self.assertEqual(struct.unpack("!I", payload[236:240])[0], 0x63825363)
        self.assertIn(b"\x35\x01\x02", payload)          # DHCPOFFER
        self.assertIn(b"\x03\x04" + socket.inet_aton(
            linkops.DHCP_DEAD_GATEWAY), payload)
        parsed = linkops.parse_dhcp(frame)
        # parse_dhcp only accepts BOOTREQUEST, so an offer is not one
        self.assertIsNone(parsed)

    def test_host_table_follows_chatter(self):
        table = linkops.HostTable(arp.ipaddress.ip_network("192.168.50.0/24"),
                                  {"192.168.50.1"})
        self.assertTrue(table.update("192.168.50.10", "02:00:00:00:00:0a"))
        self.assertFalse(table.update("192.168.50.1", "02:00:00:00:00:01"))
        self.assertFalse(table.update("10.0.0.5", "02:00:00:00:00:05"))
        self.assertEqual(len(table), 1)

    def test_engine_ra_advertises_a_dead_router(self):
        # Task 2 item 3: the engine hands out a dead default, not lifetime 0
        import netwar
        live = netwar.ra_frame("02:00:5a:00:00:01", "fe80::1")
        dead = netwar.ra_frame("02:00:5a:00:00:01", "fe80::1",
                               withdraw=True)
        self.assertEqual(live[0:6], b"\x33\x33\x00\x00\x00\x01")
        self.assertEqual(live[54], 134)                      # ICMPv6 RA
        self.assertEqual(struct.unpack("!H", live[60:62])[0],
                         netwar.RA_LIFETIME_S)
        self.assertEqual(struct.unpack("!H", dead[60:62])[0], 0)
        self.assertEqual(live[59], 0x01)                     # high preference
        self.assertIn(socket.inet_pton(socket.AF_INET6, netwar.RA_PREFIX6),
                      live)


if __name__ == "__main__":
    unittest.main(verbosity=2)
