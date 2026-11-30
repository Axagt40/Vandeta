#!/usr/bin/env python3
"""UDP transport for the Netwar lobby.

The engine used to serve host lists on TCP 5601 and the engine itself on TCP
5600.  Both were separate connections that a phone in Wi-Fi power save could
miss, and the TCP listener cost a socket per peer.  Everything now rides on
UDP 5601:

  * host lists are broadcast datagrams, chunked, tagged with the run token and
    a chunk index, so a stale chunk from an earlier session is ignored;
  * the engine version travels in the existing UDP/5599 heartbeat, and a peer
    that is behind asks for it on 5601 in chunks, acknowledging a bitmap.

Only the pure framing helpers are needed to test the protocol; the socket
class is a thin loop over them.
"""

import base64
import ipaddress
import json
import os
import socket
import struct
import threading
import time

PORT = 5601
MAGIC = "nwudp1"
CHUNK = 1000
LIST_TTL = 30.0
ENGINE_TTL = 8.0
ENGINE_MAX = 2 * 1024 * 1024


def split_chunks(data, size=CHUNK):
    return [data[i:i + size] for i in range(0, len(data), size)] or [b""]


def join_chunks(parts, count):
    if len(parts) != count:
        return None
    try:
        return b"".join(parts[i] for i in range(count))
    except KeyError:
        return None


def bitmap_missing(count, have):
    return [i for i in range(count) if i not in have]


class UdpLobby(threading.Thread):
    """Broadcast host lists and serve/fetch the engine over UDP 5601."""

    def __init__(self, agent_id, broadcast_addrs, engine=None, port=PORT):
        threading.Thread.__init__(self, daemon=True)
        self.agent_id = agent_id
        self.bcast = list(broadcast_addrs or ["255.255.255.255"])
        self.engine_path = engine
        self.port = port
        self.token = "%x%s" % (int(time.time()), os.urandom(4).hex())
        self.lock = threading.Lock()
        self.stop_evt = threading.Event()
        self.lists = {}          # agent id -> (token, hosts, seen_at)
        self.parts = {}          # (id, token) -> {index: bytes}
        self.fetch = {}          # request id -> {index: bytes}
        self.fetch_n = {}
        self.fetch_done = threading.Event()
        self.sent = 0
        self.received = 0
        self._published = {}
        self.sock = None
        try:
            self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
            self.sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
            self.sock.setsockopt(socket.SOL_SOCKET, socket.SO_BROADCAST, 1)
            self.sock.bind(("", port))
            self.sock.settimeout(0.4)
        except OSError as e:
            self.sock = None
            self.error = str(e)

    # -- host lists ---------------------------------------------------------
    def publish(self, hosts):
        if not self.sock:
            return 0
        payload = json.dumps(hosts, separators=(",", ":")).encode()
        with self.lock:
            self._published = dict(hosts)
        chunks = split_chunks(payload)
        for index, chunk in enumerate(chunks):
            msg = {"m": MAGIC, "t": "hosts", "id": self.agent_id,
                   "tok": self.token, "i": index, "n": len(chunks),
                   "d": base64.b64encode(chunk).decode()}
            data = json.dumps(msg).encode()
            for addr in self.bcast:
                try:
                    self.sock.sendto(data, (addr, self.port))
                    self.sent += 1
                except OSError:
                    pass
        return len(chunks)

    def _on_hosts(self, msg):
        key = (msg.get("id"), msg.get("tok"))
        try:
            index, count = int(msg["i"]), int(msg["n"])
            chunk = base64.b64decode(msg.get("d", ""))
        except Exception:
            return
        if count <= 0 or count > 256 or not 0 <= index < count:
            return
        with self.lock:
            slot = self.parts.setdefault(key, {})
            slot[index] = chunk
            data = join_chunks(slot, count)
            if data is None:
                return
            self.parts.pop(key, None)
            try:
                hosts = json.loads(data.decode())
            except ValueError:
                return
            if isinstance(hosts, dict):
                clean = {ip: mac for ip, mac in hosts.items()
                         if isinstance(ip, str) and isinstance(mac, str)}
                self.lists[key[0]] = (key[1], clean, time.time())

    def hosts(self):
        now = time.time()
        out = {}
        with self.lock:
            for key in [k for k, v in self.lists.items()
                        if now - v[2] > LIST_TTL]:
                self.lists.pop(key, None)
            for _tok, hosts, _at in self.lists.values():
                out.update(hosts)
        return out

    # -- engine transfer ----------------------------------------------------
    def _serve_engine(self, msg, addr):
        try:
            with open(self.engine_path, "rb") as fh:
                data = fh.read(ENGINE_MAX + 1)
        except Exception:
            return
        if len(data) > ENGINE_MAX:
            return
        chunks = split_chunks(data)
        with self.lock:
            self._engine_cache = data
        rid = str(msg.get("id") or "?")
        for index, chunk in enumerate(chunks):
            reply = {"m": MAGIC, "t": "eng", "id": rid, "i": index,
                     "n": len(chunks), "d": base64.b64encode(chunk).decode()}
            try:
                self.sock.sendto(json.dumps(reply).encode(), addr)
            except OSError:
                return

    def _on_eng(self, msg, addr):
        rid = str(msg.get("id") or "?")
        try:
            index, count = int(msg["i"]), int(msg["n"])
            chunk = base64.b64decode(msg.get("d", ""))
        except Exception:
            return
        with self.lock:
            self.fetch.setdefault(rid, {})[index] = chunk
            self.fetch_n[rid] = count
            have = self.fetch[rid]
            if len(have) == count:
                data = b"".join(have[i] for i in range(count))
                self._engine_result = {rid: data}
                self.fetch.pop(rid, None)
                self.fetch_n.pop(rid, None)
                self.fetch_done.set()
                return
            missing = bitmap_missing(count, have)
        ack = {"m": MAGIC, "t": "eng-ack", "id": rid, "bits": missing}
        try:
            self.sock.sendto(json.dumps(ack).encode(), addr)
        except OSError:
            pass

    def fetch_engine(self, ip, timeout=ENGINE_TTL):
        if not self.sock or not ip:
            return None
        rid = "%s-%x" % (self.agent_id, int(time.time() * 1000))
        self._engine_result = {}
        self.fetch_done.clear()
        req = {"m": MAGIC, "t": "eng-req", "id": rid}
        data = json.dumps(req).encode()
        deadline = time.monotonic() + timeout
        tries = 0
        while time.monotonic() < deadline:
            if self.fetch_done.wait(0.2):
                return self._engine_result.get(rid)
            if tries < 3:
                try:
                    self.sock.sendto(data, (ip, self.port))
                except OSError:
                    pass
                tries += 1
            with self.lock:
                if rid in self.fetch_n and self.fetch_n[rid]:
                    # ask again for whatever is still missing
                    missing = bitmap_missing(self.fetch_n[rid],
                                             self.fetch.get(rid, {}))
                    if missing:
                        try:
                            self.sock.sendto(
                                json.dumps({"m": MAGIC, "t": "eng-ack",
                                            "id": rid,
                                            "bits": missing}).encode(),
                                (ip, self.port))
                        except OSError:
                            pass
        return None

    # -- loop ---------------------------------------------------------------
    def run(self):
        if not self.sock:
            return
        while not self.stop_evt.is_set():
            try:
                data, addr = self.sock.recvfrom(2048)
            except socket.timeout:
                continue
            except OSError:
                return
            try:
                msg = json.loads(data.decode("utf-8", "replace"))
            except ValueError:
                continue
            if msg.get("m") != MAGIC:
                continue
            self.received += 1
            kind = msg.get("t")
            if kind == "hosts":
                self._on_hosts(msg)
            elif kind == "hosts-req":
                with self.lock:
                    hosts = dict(self._published)
                self.publish(hosts)
            elif kind == "eng-req":
                self._serve_engine(msg, addr)
            elif kind == "eng":
                self._on_eng(msg, addr)
            elif kind == "eng-ack":
                rid = str(msg.get("id") or "?")
                missing = msg.get("bits") or []
                if isinstance(missing, list) and len(missing) < 64:
                    with self.lock:
                        data = getattr(self, "_engine_cache", None)
                    if data:
                        chunks = split_chunks(data)
                        for index in missing:
                            if 0 <= index < len(chunks):
                                reply = {"m": MAGIC, "t": "eng", "id": rid,
                                         "i": index, "n": len(chunks),
                                         "d": base64.b64encode(
                                             chunks[index]).decode()}
                                try:
                                    self.sock.sendto(
                                        json.dumps(reply).encode(), addr)
                                except OSError:
                                    break

    def stop(self):
        self.stop_evt.set()
        try:
            if self.sock:
                self.sock.close()
        except OSError:
            pass
