#!/usr/bin/env python3
"""
Checks a Direct Join room server from any PC: it plays a host and a guest on two sockets, and reports whether the
server registers the room, finds it, sends the punch request to the host, and closes it again.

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


def packet(ptype, pid, code, ip="0.0.0.0", port=0):
    ip_value = int.from_bytes(socket.inet_aton(ip), "big")
    return PACKET.pack(MAGIC, VERSION, ptype, 0, TEST_ROOM_KEY, pid, code >> 32, code & 0xFFFFFFFF, ip_value, port, 0)


def receive(sock, expected):
    try:
        data, _ = sock.recvfrom(64)
    except socket.timeout:
        return None, "no answer"
    if len(data) != PACKET.size:
        return None, "a %d-byte answer" % len(data)
    fields = PACKET.unpack(data)
    if fields[0] != MAGIC or fields[1] != VERSION:
        return None, "an answer of another protocol"
    if fields[2] != expected:
        return None, "%s instead of %s" % (NAMES.get(fields[2], fields[2]), NAMES[expected])
    return fields, None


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
    host.sendto(packet(REGISTER, host_pid, code), server)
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
        host.sendto(packet(REGISTER, host_pid, code, claim, host_port), server)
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

    host.sendto(packet(REGISTER, random.randrange(1, 2 ** 31), code), server)  # someone else claiming the code
    fields, error = receive(host, REGISTER_TAKEN)
    report("a second host can't take the code", fields, error)

    # The close and the lookup leave from two sockets at once: the network may swap them, or lose one. So wait a
    # moment between them, and try once more before calling it a failure.
    for _ in range(2):
        host.sendto(packet(UNREGISTER, host_pid, code), server)
        time.sleep(0.5)
        guest.sendto(packet(LOOKUP, guest_pid, code), server)
        fields, error = receive(guest, LOOKUP_FAIL)
        if not error:
            break
    report("close the room", fields, error)

    print("\nAll good: the server works." if ok else "\nSomething failed (see above).")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
