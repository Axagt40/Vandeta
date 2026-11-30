#!/usr/bin/env python3
"""Tests for netwar/transport.py - framing only, no sockets are required."""
import base64
import json
import os
import sys
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.abspath(os.path.join(HERE, "..")))

import transport  # noqa: E402


class FramingTests(unittest.TestCase):
    def test_split_and_join_round_trip(self):
        data = os.urandom(5000)
        chunks = transport.split_chunks(data, 1000)
        self.assertEqual(len(chunks), 5)
        self.assertEqual(transport.join_chunks(
            {i: c for i, c in enumerate(chunks)}, 5), data)

    def test_join_refuses_a_short_set(self):
        self.assertIsNone(transport.join_chunks({0: b"a"}, 2))

    def test_bitmap_lists_only_missing_indices(self):
        self.assertEqual(transport.bitmap_missing(5, {0, 2, 4}), [1, 3])


class HostAssemblyTests(unittest.TestCase):
    def test_chunks_assemble_per_token(self):
        lobby = transport.UdpLobby("me", [], port=0)
        hosts = {"192.168.1.%d" % i: "02:00:00:00:00:%02x" % i
                 for i in range(1, 6)}
        data = json.dumps(hosts).encode()
        chunks = transport.split_chunks(data, 20)
        for index, chunk in enumerate(chunks):
            lobby._on_hosts({"id": "peer", "tok": "t1", "i": index,
                             "n": len(chunks),
                             "d": base64.b64encode(chunk).decode()})
        self.assertEqual(lobby.hosts(), hosts)

    def test_a_new_token_replaces_the_old_list(self):
        lobby = transport.UdpLobby("me", [], port=0)
        for tok, ip in (("t1", "192.168.1.10"), ("t2", "192.168.1.11")):
            data = json.dumps({ip: "02:00:00:00:00:01"}).encode()
            lobby._on_hosts({"id": "peer", "tok": tok, "i": 0, "n": 1,
                             "d": base64.b64encode(data).decode()})
        self.assertEqual(list(lobby.hosts()), ["192.168.1.11"])

    def test_a_partial_list_is_not_published(self):
        lobby = transport.UdpLobby("me", [], port=0)
        data = json.dumps({"192.168.1.5": "02:00:00:00:00:05"}).encode()
        lobby._on_hosts({"id": "peer", "tok": "t", "i": 0, "n": 2,
                         "d": base64.b64encode(data).decode()})
        self.assertEqual(lobby.hosts(), {})


if __name__ == "__main__":
    unittest.main(verbosity=2)
