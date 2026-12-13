#!/usr/bin/env python3
"""
Checks a Direct Join room server from any PC: it plays a host and a guest on two sockets, and reports whether the
server registers the room, finds it, sends the punch request to the host, and closes it again. It also plays
somebody who wants the host's room for themselves, and reports whether the server keeps them out. Then it plays
three games that look for a worldwide room, and reports whether the server sends them to each other as it should.

Run:  python3 check_server.py <server address> [port]      (port default 47800)
Example: python3 check_server.py 203.0.113.10
"""

import ipaddress
import random
import socket
import struct
import sys
import time

MAGIC = 0x50554C53
VERSION = 1
PACKET = struct.Struct(">IBBHIIIIIHH")
REGISTER, REGISTER_ACK, LOOKUP, LOOKUP_ACK, LOOKUP_FAIL, PUNCH_REQUEST, UNREGISTER, REGISTER_TAKEN = range(1, 9)
NAMES = {REGISTER_ACK: "REGISTER_ACK", LOOKUP_ACK: "LOOKUP_ACK", LOOKUP_FAIL: "LOOKUP_FAIL",
         PUNCH_REQUEST: "PUNCH_REQUEST", REGISTER_TAKEN: "REGISTER_TAKEN"}
TEST_ROOM_KEY = 0x7E57  # not a game build's key: a game never finds this test room

WW_MAGIC = 0x50554C57
WW_PACKET = struct.Struct(">IBBBBIIIIIHHIIHHI")
WW_STATUS, WW_PEER, WW_NONE, WW_PUNCH, WW_OK = range(1, 6)
WW_NAMES = {WW_PEER: "PEER", WW_NONE: "NONE", WW_PUNCH: "PUNCH", WW_OK: "OK"}
WW_HOST, WW_CLOSED, WW_WANT = 1, 2, 4


OLD_SERVER = " - this djserver.py is an older one, which lets anybody who knows a player's profile id speak for" \
             " that player: copy the new one over and restart it"


def packet(ptype, pid, code, ip="0.0.0.0", port=0, token=0):
    """token: the host's random number, which the server asks of whoever speaks for a room (REGISTER, UNREGISTER)."""
    ip_value = int.from_bytes(socket.inet_aton(ip), "big")
    return PACKET.pack(MAGIC, VERSION, ptype, token >> 16, TEST_ROOM_KEY, pid, code >> 32, code & 0xFFFFFFFF,
                       ip_value, port, token & 0xFFFF)


def receive(sock, expected):
    try:
        data, _ = sock.recvfrom(64)
    except socket.timeout:
        return None, "no answer"
    except OSError:  # Windows reports "nothing listens on that port" this way
        return None, "no answer (the port is closed)"
    if len(data) != PACKET.size:
        return None, "a %d-byte answer" % len(data)
    fields = PACKET.unpack(data)
    if fields[0] != MAGIC or fields[1] != VERSION:
        return None, "an answer of another protocol"
    if fields[2] != expected:
        return None, "%s instead of %s" % (NAMES.get(fields[2], fields[2]), NAMES[expected])
    return fields, None


class Game:
    """A game for the worldwide check: its socket, and the STATUS messages it sends."""

    def __init__(self, server, pool):
        self.server, self.pool = server, pool
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.sock.settimeout(3.0)
        self.sock.bind(("0.0.0.0", 0))
        self.port = self.sock.getsockname()[1]
        self.pid = random.randrange(1, 2 ** 31)
        self.token = random.randrange(1, 2 ** 32)

    def status(self, flags, players):
        self.sock.sendto(WW_PACKET.pack(WW_MAGIC, 1, WW_STATUS, players, flags, TEST_ROOM_KEY, self.pid, self.pool, 0,
                                        0, self.port, self.port, 0, 0, 0, 0, self.token), self.server)

    def receive(self, expected):
        """The answer's fields as a dict, or None and what went wrong."""
        try:
            data, _ = self.sock.recvfrom(64)
        except socket.timeout:
            return None, "no answer"
        except OSError:
            return None, "no answer (the port is closed)"
        if len(data) != WW_PACKET.size:
            return None, "a %d-byte answer" % len(data)
        f = WW_PACKET.unpack(data)
        if f[0] != WW_MAGIC or f[1] != 1:
            return None, "an answer of another protocol"
        if f[2] != expected:
            return None, "%s instead of %s" % (WW_NAMES.get(f[2], f[2]), WW_NAMES[expected])
        return {"players": f[3], "flags": f[4], "pid": f[6], "count": f[15]}, None


def check_worldwide(server, report):
    """Three games look for a worldwide room: the newer ones are sent to the oldest, and wait while its room is closed."""
    pool = random.randrange(1, 2 ** 31)  # a pool of its own: real games never see these
    a, b, c = Game(server, pool), Game(server, pool), Game(server, pool)

    def named(fields, error, game, what):
        if error or fields["pid"] == game.pid:
            return error
        return "it named another game than %s" % what

    a.status(WW_WANT | WW_HOST, 1)
    fields, error = a.receive(WW_NONE)
    if error == "no answer":
        error += " - this djserver.py is an older one, without worldwide rooms: copy the new one over and restart it"
    report("worldwide: the first game that looks is told to wait", fields, error)
    if error:
        return
    b.status(WW_WANT | WW_HOST, 1)
    fields, error = b.receive(WW_PEER)
    report("worldwide: a second game is sent to the first", fields, named(fields, error, a, "the first"))
    fields, error = a.receive(WW_PUNCH)
    report("worldwide: the first game is told the second is coming", fields, named(fields, error, b, "the second"))
    a.status(WW_WANT | WW_HOST, 1)
    fields, error = a.receive(WW_NONE)
    report("worldwide: the first game is never sent to the newer one", fields, error)
    # somebody else says "that one left" with the first game's profile id, but not its token
    stranger = Game(server, pool)
    stranger.pid = a.pid
    stranger.status(0, 1)
    time.sleep(0.3)
    c.status(WW_WANT | WW_HOST, 1)
    fields, error = c.receive(WW_PEER)
    error = named(fields, error, a, "the first")
    if error:
        error += OLD_SERVER
    report("worldwide: nobody else can take a game off the list", fields, error)
    (b if error else a).receive(WW_PUNCH)  # whoever was named is told that the third is coming
    c.status(0, 1)
    c.receive(WW_OK)
    a.status(WW_HOST, 2)  # the first two are a room now, hosted by the first
    fields, error = a.receive(WW_OK)
    report("worldwide: a room's host is noted", fields, error)
    b.status(0, 2)
    fields, error = b.receive(WW_OK)
    report("worldwide: a game that joined is forgotten", fields, error)
    c.status(WW_WANT | WW_HOST, 1)
    fields, error = c.receive(WW_PEER)
    error = named(fields, error, a, "the room's host")
    if not error and fields["players"] != 2:
        error = "it said the room has %d players instead of 2" % fields["players"]
    report("worldwide: a third game is sent to the room", fields, error)
    a.receive(WW_PUNCH)
    a.status(WW_HOST | WW_CLOSED, 2)  # the room's race is starting
    a.receive(WW_OK)
    time.sleep(0.3)
    c.status(WW_WANT | WW_HOST, 1)
    fields, error = c.receive(WW_NONE)
    if not error and not fields["flags"] & 1:
        error = "it didn't say that a room exists"
    report("worldwide: while the room is closed, the third game waits for it", fields, error)
    for game in (a, c):  # leave nothing behind
        game.status(0, 1)
        game.receive(WW_OK)


def endpoint(fields):
    return "%s:%d" % (socket.inet_ntoa(struct.pack(">I", fields[8])), fields[9])


def is_public(ip_text):
    try:
        return ipaddress.ip_address(ip_text).is_global
    except ValueError:
        return False


def main():
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    server = (socket.gethostbyname(sys.argv[1]), int(sys.argv[2]) if len(sys.argv) > 2 else 47800)
    host = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    guest = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    for sock in (host, guest):
        sock.settimeout(3.0)
        sock.bind(("0.0.0.0", 0))
    host_port, guest_port = host.getsockname()[1], guest.getsockname()[1]
    code = random.randrange(10 ** 11, 10 ** 12)
    host_pid, guest_pid = random.randrange(1, 2 ** 31), random.randrange(1, 2 ** 31)
    host_token = random.randrange(1, 2 ** 32)
    ok = True

    def report(step, fields, error, detail=""):
        nonlocal ok
        if error:
            ok = False
            print("FAIL  %s: %s" % (step, error))
        else:
            print("ok    %s%s" % (step, detail))

    def expect(fields, error, wanted):
        if error or endpoint(fields) == wanted:
            return error
        return "it said %s instead of %s" % (endpoint(fields), wanted)

    print("Checking the room server at %s:%d (test room %012d)" % (server[0], server[1], code))
    host.sendto(packet(REGISTER, host_pid, code, token=host_token), server)
    fields, error = receive(host, REGISTER_ACK)
    report("register", fields, error, "" if error else " (it sees this PC at %s)" % endpoint(fields))
    if error:
        print("\nThe server didn't answer: check that it runs, and that UDP port %d is open in the cloud firewall"
              " AND in the server's own firewall." % server[1])
        return 1

    # A server on this PC's own network sees it at a home-network address (its router's, say). The game then also
    # sends its public address, and the server must tell the other players that one: played here with the server's
    # address, which is this network's public address when the server runs at home.
    claim = None
    if not is_public(endpoint(fields).split(":")[0]):
        print("note  that is a home-network address: the server runs on this PC's own network")
        if is_public(server[0]):
            claim = server[0]
        else:
            print("note  give the server's public name or address to also check what players here are told")

    if claim is not None:
        host.sendto(packet(REGISTER, host_pid, code, claim, host_port, host_token), server)
        fields, error = receive(host, REGISTER_ACK)
        wanted = "%s:%d" % (claim, host_port)
        error = expect(fields, error, wanted)
        if error and fields is not None:
            error += " - this djserver.py is an older one: copy the new one over and restart it"
        report("a host on the server's network is shown at its public address", fields, error,
               "" if error else " (%s)" % wanted)
        if error:
            claim = None  # the rest is checked as before

    guest.sendto(packet(LOOKUP, guest_pid, code, claim or "0.0.0.0", guest_port if claim else 0), server)
    fields, error = receive(guest, LOOKUP_ACK)
    if claim is not None:
        error = expect(fields, error, "%s:%d" % (claim, host_port))
    report("lookup", fields, error, "" if error else " (host at %s)" % endpoint(fields))
    fields, error = receive(host, PUNCH_REQUEST)
    if claim is not None:
        error = expect(fields, error, "%s:%d" % (claim, guest_port))
    report("punch request to the host", fields, error, "" if error else " (guest at %s)" % endpoint(fields))

    # Somebody who knows the host's profile id (everybody the host plays with does) says the room is theirs: from
    # the guest's socket, without the host's token. The server must keep the room where it is.
    other_token = host_token ^ 0x5A5A5A5A
    guest.sendto(packet(REGISTER, host_pid, code, token=other_token), server)
    fields, error = receive(guest, REGISTER_TAKEN)
    if error and fields is None and "REGISTER_ACK" in error:
        error += OLD_SERVER
        # that server has moved the room to the guest's socket: back to the host's, for the checks that follow
        host.sendto(packet(REGISTER, host_pid, code, claim or "0.0.0.0", host_port if claim else 0, host_token), server)
        receive(host, REGISTER_ACK)
    report("the host's profile id alone doesn't get somebody else the room", fields, error)
    guest.sendto(packet(UNREGISTER, host_pid, code, token=other_token), server)
    time.sleep(0.3)
    guest.sendto(packet(LOOKUP, guest_pid, code), server)
    fields, error = receive(guest, LOOKUP_ACK)
    if not error and fields[5] != 0:
        error = "it passes the host's profile id on" + OLD_SERVER
    report("nor does it close the room", fields, error)
    receive(host, PUNCH_REQUEST)

    host.sendto(packet(REGISTER, random.randrange(1, 2 ** 31), code), server)  # someone else claiming the code
    fields, error = receive(host, REGISTER_TAKEN)
    report("a second host can't take the code", fields, error)

    # The close and the lookup leave from two sockets at once: the network may swap them, or lose one. So wait a
    # moment between them, and try once more before calling it a failure.
    for _ in range(2):
        host.sendto(packet(UNREGISTER, host_pid, code, token=host_token), server)
        time.sleep(0.5)
        guest.sendto(packet(LOOKUP, guest_pid, code), server)
        fields, error = receive(guest, LOOKUP_FAIL)
        if not error:
            break
    report("close the room", fields, error)

    check_worldwide(server, report)

    print("\nAll good: the server works." if ok else "\nSomething failed (see above).")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
