# Direct Join room server

The room server lets Direct Join players connect without forwarding a port. A host's game registers its room
code with the server. When a guest types that code, the server tells the guest where the host is and tells the
host where the guest is, and both games send packets to each other at the same moment, which opens their routers
for each other ("UDP hole punching"). In rooms of 3 or more, the guests then connect to each other the same way,
without the server; until they have, or if two of them can't, the host passes their data on. Race traffic never
goes through the server: it only introduces players, so it adds no lag and needs almost no bandwidth.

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
- **code in use**: another host behind the same public address has the same code at that moment.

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
- **Updating:** copy the new `djserver.py` to `/opt/djserver/` and run `sudo systemctl restart djserver`.
- **Another port:** change `--port` in `djserver.service`, run `sudo systemctl daemon-reload` and
  `sudo systemctl restart djserver`, open that port instead, and use it as `traversalServerPort` in the code.
- **Without a server:** with an empty server name in the code, Direct Join works as before, and the host may
  need an open port.
