#ifndef _PUL_DIRECTSECURITY_
#define _PUL_DIRECTSECURITY_
#include <kamek.hpp>
#include <MarioKartWii/RKNet/RKNetController.hpp>

/*
Direct Join's protection against harmful packets from the other players in a room. Not in the pack Direct Join comes from.

On Retro WFC the server's payload (Network/WiiLink.cpp) closes the game's known holes; Direct Join has no server and unloads that payload,
so the game was back to what it shipped with, between consoles that talk to each other directly. These are the payload's fixes for what
another player can send, re-implemented for this pack from wfc-patcher-wii (github.com/WiiLink24/wfc-patcher-wii, payload/wwfcSecurity.cpp
and mkwSecurity.cpp, (c) WiiLink, used under its own BSD-style license, whose notice is in DirectSecurity.cpp; this is an altered version).
Online communications credit to WiiLink WFC - https://wfc.wiilink.ca

1. RACE packets (the game's own packets in rooms, votes and races), IsRacePacketValid:
   - every section has at least the size the game sends and at most the room its buffer has, and the packet is as long as its sections;
   - a ROOM packet that starts the room's race comes from the host;
   - a USER packet has the 2 Mii places every console sends, a real friend code, and a VR and BR of at most 30000;
   - in a race, an EVENT packet only names items that exist.
   A packet that fails is not looked at, and the host closes the connection of the player it came from (Network/PacketExpansion.cpp's
   CheckPacket, which did the checksum and the upper sizes before).
2. Match commands, the messages DWC's consoles use to form the room: none longer than the game's 0x80-byte buffer for them, both from
   a connected player (the hook in DirectSecurity.cpp) and from one who isn't yet (DirectTransport.cpp's HandleMatchFrame, which stands
   in for the server's relay here).

Everything only acts while Direct Join is on (Mgr::IsActive): on Retro WFC the payload does all of this itself, in the same places.

Left out, with the reasons:
- the payload's fixes for what a server sends (friend status, buddy messages, the server-relayed match command): Direct Join has no
  login, no friend list and no QR2, so nothing can reach that code;
- its "aggressive" checks of characters, vehicles, tracks and items: they only fit the unchanged game (the payload itself turns them off
  in friend rooms), and would turn down this pack's own tracks and packets.
*/

namespace Pulsar {
namespace DirectJoin {
namespace Security {

//the longest data a match command carries: the game's buffers for it are this big
const u32 maxMatchCommandData = 0x80;

//A RACE packet as it came in from aid, already known to have the right checksum: false if the game must not look at it
bool IsRacePacketValid(const RKNet::RACEPacketHeader& packet, u32 size, u8 aid);

//Says so in the log, at most once a second per player
void ReportBadPacket(u8 aid, const char* what);

}//namespace Security
}//namespace DirectJoin
}//namespace Pulsar

//the hook on the game's check of a match command's length, in assembly (DirectSecurity.cpp); declared here so a test build can call it
extern "C" void DirectJoinMatchCommandGuard();

#endif
