# Direct Join room server

The room server lets Direct Join players connect without forwarding a port. A host's game registers its room
code with the server. When a guest types that code, the server tells the guest where the host is and tells the
host where the guest is, and both games send packets to each other at the same moment, which opens their routers
for each other ("UDP hole punching"). In rooms of 3 or more, the guests then connect to each other the same way,
without the server; until they have, or if two of them can't, the host passes their data on. Race traffic never
goes through the server: it only introduces players, so it adds no lag and needs almost no bandwidth.

It also finds **worldwide rooms**: a game that looks for a worldwide race is told which console to join, and that console is told
to expect it. That needs this `djserver.py` (see "Updating" below); friend rooms work with any version.

And it checks **who may speak for a room** (see "Whose room is it" below). Its first version took anybody who sent a host's profile
id for that host, so somebody else could have a room's guests sent to them: replace an older `djserver.py` with this one.
`check_server.py` tells which one a server runs.

Files here:

| File | What it is |
| --- | --- |
| `djserver.py` | The server. Python 3.7 or newer, nothing else to install. |
| `djserver.service` | Runs it as a service on Linux (systemd), restarting it if it stops. |
| `check_server.py` | Tests a running server from any PC. |

## What you need

- A machine that is always on and has a public IPv4 address, such as a free cloud VM (for example Oracle Cloud's
  "Always Free" VMs) or a small rented server. Only this machine needs an open port; players need nothing.
- One UDP port open on it. The default is 47800.

## 1. Set up the machine

These steps assume Ubuntu, which comes with Python 3.

1. Create the VM, note its **public IP address**, and log in with SSH.
2. In the cloud provider's firewall, allow incoming **UDP port 47800** from anywhere (`0.0.0.0/0`). On Oracle
   Cloud that is an "ingress rule" in the VM's network security list.
3. Allow the same port in the VM's own firewall:
   - Oracle Cloud's Ubuntu images block everything but SSH by default:
     ```
     sudo iptables -I INPUT -p udp --dport 47800 -j ACCEPT
     sudo netfilter-persistent save
     ```
   - On images that use ufw: `sudo ufw allow 47800/udp`

## 2. Install the server

From your PC, copy the two files over (replace `ubuntu@203.0.113.10` with your user and IP):

```
scp djserver.py djserver.service ubuntu@203.0.113.10:/tmp/
```

Then, on the VM:

```
sudo mkdir -p /opt/djserver
sudo mv /tmp/djserver.py /opt/djserver/
sudo mv /tmp/djserver.service /etc/systemd/system/
sudo systemctl daemon-reload
sudo systemctl enable --now djserver
sudo systemctl status djserver
```

`status` should say "active (running)". The service starts again by itself after a reboot.

## 3. Check it from your PC

```
python check_server.py 203.0.113.10
```

It should end with "All good: the server works." If the register step gets no answer, the port is still
closed in one of the two firewalls from step 1.

## 4. Point the game at it

The address is built into the code: `traversalServerHost` (a domain name or an IP address) and `traversalServerPort`
near the top of `Pulsar/PulsarEngine/DirectJoin/DirectJoinEntry.cpp`. It is `server.renverse.xyz`, port 47800
(Renverse's server). To use another server, change them and rebuild `Code.pul`; everybody needs that same
`Code.pul`. An empty name turns the room server off.

When a host creates a room, the code screen then shows **Room server: connected**. Other things it can show:

- **no answer**: the server didn't reply (it's down, or the port is closed).
- **not found**: the server's name couldn't be found.
- **code in use**: the room of this code is somebody else's at that moment. That is another host behind the same public address, or
  the host's own game of a moment ago that was closed without leaving the room: the game keeps asking every 10 seconds, and has its
  room back about 25 seconds after the old game's last message (games from before the token stop asking: open the room again).

## Whose room is it

A guest is sent to whatever address a room is registered at. So the server lets nobody but a room's host register it, move it or close
it:

- **The host's token.** With its first message the host's game sends a random number that only it and the server know. Every later
  message for that room must carry it. A host's profile id is not enough any more: everybody the host plays with can read that.
- **The code's own address.** A room code is made from the host's public address. A game that registers a code from the very address
  the code stands for is that code's host: it gets the room even if somebody else registered the code first, and from then on nobody
  at another address can register that code for 30 days (the server keeps this in memory, so a restart forgets it).
- **Hosts it can't check** (the game couldn't find its public address, sits behind a second router, or reaches the server from another
  address than its code's): their room belongs to whoever registers the code first, and is then kept by the token.
- **Older games** (from before the token) send no token. Their room is kept by the profile id and the address it was
  registered from.
- The server never passes on a profile id or a token.
- Worldwide: a game on the list is known by its profile id and the address it sends from (and its token while it is there), so nobody
  elsewhere can change its entry or take it off the list.

Two limits. Players behind one public address (one home, or an internet provider that shares one address between customers) can't be
told apart by address. And players the server sees at a home-network address, which are those on its own network, are taken at their
word about their public address: run the server where it sees the internet's players at their real addresses (a plain port forward
does that; a proxy or a container network that hides them doesn't).

`check_server.py` plays somebody who wants a host's room with the host's profile id ("the host's profile id alone doesn't get somebody
else the room", "nor does it close the room", "worldwide: nobody else can take a game off the list").

## Worldwide rooms

Nothing to set up: the same server, the same port. In the game, "Worldwide" (after picking Direct Connection) asks this server for
players. Without a server that knows worldwide rooms, the game says after a few seconds that the room server didn't answer.

- The server only names who to join. Who hosts a room, the votes and the races are between the consoles, as in friend rooms.
- A game is sent to the fullest room that is open. While a room is only closed for a moment (its race is about to start), the others
  wait for it, so that everybody ends up in the same room. With no room at all, the newer of two games joins the one that has been
  looking longer.
- A game that stops looking, or leaves, is forgotten at once, or after 30 seconds without a message from it.
- `check_server.py` tests this as well (the lines starting with "worldwide:").
- The activity line in the log also counts worldwide rooms and games that are looking.

## Good to know

- **Logs:** `journalctl -u djserver` shows a line every 10 minutes with how many rooms are open and how many
  lookups there were. Add `--verbose` to the `ExecStart` line to also log each room opened and closed. It never
  logs IP addresses.
- **Privacy:** the server sees the public IP address of every player who hosts or joins, as any matchmaking
  server does.
- **What it can't fix:** a few connections are too strict for hole punching (some mobile hotspots, some
  internet providers that share one public address between many customers). Those players may still fail to
  connect. A relay mode could be added later for them.
- **Running it at home:** forward UDP port 47800 on the router to the server machine, and use the home's public
  address (or a domain name pointing at it) as the server's address in the code. Players on that same home network reach
  the server through the router, so the server sees them at a home-network address (such as `192.168.1.1`),
  which is no use to anyone outside. For them it tells the others the public address their game sends instead.
  `check_server.py` run from that network says so in a `note` line and checks it.
- **Updating:** copy the new `djserver.py` to `/opt/djserver/` and run `sudo systemctl restart djserver`. Rooms that are open come
  back by themselves within 10 seconds (each host's next message), games that look for a worldwide room within 2.
- **Another port:** change `--port` in `djserver.service`, run `sudo systemctl daemon-reload` and
  `sudo systemctl restart djserver`, open that port instead, and use it as `traversalServerPort` in the code.
- **Without a server:** with an empty server name in the code, Direct Join works as before, and the host may
  need an open port.
