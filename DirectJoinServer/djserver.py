#!/usr/bin/env python3
"""
Direct Join room server (a "traversal server") for Pulsar's Direct Join.

It introduces Direct Join hosts and guests to each other, so that nobody has to forward a port. A host registers
its room code here. When a guest looks the code up, the server tells the guest where the host is and tells the
host where the guest is. Both then send packets to each other at the same time, which opens their routers for
each other ("UDP hole punching"). Race traffic never goes through this server: it only introduces players.

Needs Python 3.7 or newer and nothing else. Run: python3 djserver.py --port 47800

Protocol: one 32-byte UDP datagram per message, big-endian (the Wii's byte order).
   0  u32 magic    'PULS' (0x50554C53)
   4  u8  version  1
   5  u8  type     see below
   6  u16 flags    0
   8  u32 roomKey  the game build's room key: a guest only finds rooms of the same build
  12  u32 pid      a profile id (the sender's, or the one named by the type)
  16  u32 codeHi   the 12-digit room code as a number: its high 32 bits
  20  u32 codeLo   its low 32 bits
  24  u32 ip       an IPv4 address, a.b.c.d = a<<24 | b<<16 | c<<8 | d (what it is depends on the type)
  28  u16 port
  30  u16 pad      0
Types:
  1 REGISTER        host -> server: this code is my room. The host sends it again every ~10 s, which also keeps
                    its router open for the server's punch requests. ip/port = the host's own public address as
                    it knows it (0 if it doesn't), see below.
  2 REGISTER_ACK    server -> host: ip/port = the host as other players will be told
  3 LOOKUP          guest -> server: where is the room with this code? The guest repeats it until the host answers.
                    ip/port = the guest's own public address as it knows it (0 if it doesn't).
  4 LOOKUP_ACK      server -> guest: ip/port = the host, pid = the host's
  5 LOOKUP_FAIL     server -> guest: no such room right now (or one of another build)
  6 PUNCH_REQUEST   server -> host: ip/port = a guest that wants in, pid = the guest's
  7 UNREGISTER      host -> server: the room is closed
  8 REGISTER_TAKEN  server -> host: another host (another pid) holds this code right now; pid = that host's

A player on the server's own network reaches it through their shared router, which passes the traffic on from
its home-network address (192.168.x.x and such): that address is no use to anyone else. For such a player, the
server tells the others the public address the game gave in its REGISTER/LOOKUP instead (and its game port,
which most routers keep as the public one). Its own replies still go where it sees the player.
"""

import argparse
import asyncio
import ipaddress
import logging
import socket
import struct
import time

MAGIC = 0x50554C53
VERSION = 1
PACKET = struct.Struct(">IBBHIIIIIHH")
assert PACKET.size == 32

REGISTER, REGISTER_ACK, LOOKUP, LOOKUP_ACK, LOOKUP_FAIL, PUNCH_REQUEST, UNREGISTER, REGISTER_TAKEN = range(1, 9)

MAX_CODE = 10 ** 12  # 12 decimal digits

log = logging.getLogger("djserver")


def ip_to_int(text):
    return int.from_bytes(socket.inet_aton(text), "big")


def int_to_ip(value):
    return socket.inet_ntoa(struct.pack(">I", value))


def is_public(ip_text):
    try:
        return ipaddress.ip_address(ip_text).is_global
    except ValueError:
        return False


def public_endpoint(addr, claimed_ip, claimed_port):
    """Where other players can reach a player the server sees at addr: addr itself, unless that is a home-network
    address (the player is on the server's own network) and the game gave a public address of its own."""
    if is_public(addr[0]) or claimed_ip == 0:
        return addr
    claimed = int_to_ip(claimed_ip)
    if not is_public(claimed):
        return addr
    return (claimed, claimed_port or addr[1])


class Room:
    __slots__ = ("addr", "public", "room_key", "pid", "last_seen")

    def __init__(self, addr, public, room_key, pid, now):
        self.addr = addr  # where the server sees the host: its own sends go there
        self.public = public  # where guests are told the host is (public_endpoint)
        self.room_key = room_key
        self.pid = pid
        self.last_seen = now


class RateLimiter:
    """A token bucket per source address: `rate` packets a second, `burst` at once."""

    def __init__(self, rate, burst):
        self.rate = rate
        self.burst = burst
        self.buckets = {}

    def allow(self, ip, now):
        tokens, last = self.buckets.get(ip, (self.burst, now))
        tokens = min(self.burst, tokens + (now - last) * self.rate)
        allowed = tokens >= 1.0
        self.buckets[ip] = (tokens - 1.0 if allowed else tokens, now)
        return allowed

    def forget_idle(self, now, idle):
        for ip in [ip for ip, (_, last) in self.buckets.items() if now - last > idle]:
            del self.buckets[ip]


class RoomServer(asyncio.DatagramProtocol):
    def __init__(self, ttl, max_rooms, limiter):
        self.ttl = ttl
        self.max_rooms = max_rooms
        self.limiter = limiter
        self.rooms = {}  # room code -> Room
        self.transport = None
        self.counts = {"registers": 0, "lookups": 0, "found": 0, "ignored": 0}

    def connection_made(self, transport):
        self.transport = transport

    def error_received(self, exc):
        # an ICMP error for an earlier send (a player that went away): nothing to do
        log.debug("socket error: %s", exc)

    def datagram_received(self, data, addr):
        now = time.monotonic()
        if len(data) != PACKET.size or not self.limiter.allow(addr[0], now):
            self.counts["ignored"] += 1
            return
        magic, version, ptype, _flags, room_key, pid, code_hi, code_lo, ip, port, _pad = PACKET.unpack(data)
        code = (code_hi << 32) | code_lo
        if magic != MAGIC or version != VERSION or code >= MAX_CODE:
            self.counts["ignored"] += 1
            return
        if ptype == REGISTER:
            self.on_register(addr, public_endpoint(addr, ip, port), room_key, pid, code, now)
        elif ptype == LOOKUP:
            self.on_lookup(addr, public_endpoint(addr, ip, port), room_key, pid, code, now)
        elif ptype == UNREGISTER:
            self.on_unregister(addr, pid, code)
        else:
            self.counts["ignored"] += 1

    def send(self, addr, ptype, room_key, pid, code, target=None):
        ip, port = (ip_to_int(target[0]), target[1]) if target is not None else (0, 0)
        packet = PACKET.pack(MAGIC, VERSION, ptype, 0, room_key, pid, code >> 32, code & 0xFFFFFFFF, ip, port, 0)
        self.transport.sendto(packet, addr)

    def live_room(self, code, now):
        room = self.rooms.get(code)
        if room is not None and now - room.last_seen > self.ttl:
            del self.rooms[code]
            return None
        return room

    def on_register(self, addr, public, room_key, pid, code, now):
        self.counts["registers"] += 1
        room = self.live_room(code, now)
        if room is not None and room.pid != pid:
            self.send(addr, REGISTER_TAKEN, room_key, room.pid, code)
            return
        if room is None:
            if len(self.rooms) >= self.max_rooms:
                return
            self.rooms[code] = Room(addr, public, room_key, pid, now)
            log.debug("room %012d opened", code)
        else:
            room.addr = addr  # the host's router may have given it another port meanwhile
            room.public = public
            room.room_key = room_key
            room.last_seen = now
        self.send(addr, REGISTER_ACK, room_key, pid, code, public)

    def on_lookup(self, addr, public, room_key, pid, code, now):
        self.counts["lookups"] += 1
        room = self.live_room(code, now)
        if room is None or room.room_key != room_key:
            self.send(addr, LOOKUP_FAIL, room_key, pid, code)
            return
        self.counts["found"] += 1
        self.send(addr, LOOKUP_ACK, room_key, room.pid, code, room.public)
        self.send(room.addr, PUNCH_REQUEST, room_key, pid, code, public)

    def on_unregister(self, addr, pid, code):
        room = self.rooms.get(code)
        if room is not None and room.pid == pid and room.addr == addr:
            del self.rooms[code]
            log.debug("room %012d closed", code)

    def sweep(self, now):
        for code in [code for code, room in self.rooms.items() if now - room.last_seen > self.ttl]:
            del self.rooms[code]
        self.limiter.forget_idle(now, 120.0)


async def serve(args):
    loop = asyncio.get_running_loop()
    server = RoomServer(args.ttl, args.max_rooms, RateLimiter(args.rate, args.burst))
    transport, _ = await loop.create_datagram_endpoint(lambda: server, local_addr=(args.host, args.port))
    log.info("Direct Join room server listening on UDP %s:%d", args.host, args.port)
    last_report = time.monotonic()
    try:
        while True:
            await asyncio.sleep(10)
            now = time.monotonic()
            server.sweep(now)
            if now - last_report >= args.report:
                c = server.counts
                log.info("rooms open %d | last %d min: registers %d, lookups %d (found %d), ignored %d",
                         len(server.rooms), round((now - last_report) / 60), c["registers"], c["lookups"],
                         c["found"], c["ignored"])
                for key in c:
                    c[key] = 0
                last_report = now
    finally:
        transport.close()


def main():
    parser = argparse.ArgumentParser(description="Direct Join room server (introduces hosts and guests).")
    parser.add_argument("--host", default="0.0.0.0", help="address to listen on (default: all)")
    parser.add_argument("--port", type=int, default=47800, help="UDP port to listen on (default: 47800)")
    parser.add_argument("--ttl", type=float, default=180.0, help="seconds a room is kept without a keep-alive")
    parser.add_argument("--max-rooms", type=int, default=20000, help="most rooms kept at once")
    parser.add_argument("--rate", type=float, default=20.0, help="packets a second allowed per address")
    parser.add_argument("--burst", type=float, default=40.0, help="packets at once allowed per address")
    parser.add_argument("--report", type=float, default=600.0, help="seconds between activity lines in the log")
    parser.add_argument("--verbose", action="store_true", help="log every room opened and closed")
    args = parser.parse_args()
    logging.basicConfig(level=logging.DEBUG if args.verbose else logging.INFO,
                        format="%(asctime)s %(levelname)s %(message)s")
    try:
        asyncio.run(serve(args))
    except KeyboardInterrupt:
        pass


if __name__ == "__main__":
    main()
