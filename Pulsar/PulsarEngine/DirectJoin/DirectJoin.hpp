/*
 *   Modified by Optllizer
 *   Based on code by patchzy
 *   Based on original work by Alex Chadwick
 * 
 * Copyright (C) 2026, patchzy
 * Copyright (C) 2026, Optllizer
 * Copyright (C) 2014, Alex Chadwick
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 * SOFTWARE.
 */

#ifndef _PUL_DIRECTJOIN_
#define _PUL_DIRECTJOIN_
#include <kamek.hpp>
#include <core/GS/GT2/GT2Socket.hpp>
#include <core/rvl/DWC/DWCMatch.hpp>

/*
Direct-Join: serverless friend rooms, modelled on the Chadsoft LAN-multiplayer mod
(rmc-local-net): keep the game's OWN friend-room UI, DWC matchmaking, GT2 transport and
host migration, and replace only what the GameSpy servers used to provide:

 1. Login        - skipped entirely (Network/Rating/RatingConnectionBlock.cpp login gate);
                   the GT2 socket + QR2 are brought up locally (DirectLogin.cpp).
 2. Discovery    - the host's public IP travels in a typed 12-digit code (JoinCode.cpp);
                   a UDP LAN beacon covers same-network guests (Net/Broadcast.cpp);
                   a HELLO/HELLO_ACK exchange on the game socket carries the host's
                   profile id + group id and tells the guest its own public endpoint.
 3. Relaying     - pre-connection match commands (RESERVATION/RESV_OK/TELL_ADDR) normally
                   relay through the GP/ServerBrowser servers; DirectTransport.cpp sends
                   the exact same wire frames as raw UDP datagrams straight to the peer's
                   game socket and feeds received ones to DWCi_ProcessRecvMatchCommand.
 4. Self-lookup  - DWC learns its own public endpoint by querying the master server for
                   itself; DirectMatch.cpp fills MatchControl.nodes[0] from our STUN/UPnP
                   result instead and calls DWCi_StartMatch, exactly what the stock
                   ServerBrowser callback would have done.

Everything from the RESERVATION onward (room formation, SELECT/ROOM/RACE, kicks, host
migration, Pulsar's roomKey validation) is stock code running untouched.

Not in the pack this comes from: the room server (DirectJoinServer/djserver.py, its address built in:
DirectJoinEntry.cpp). The host registers its code there; a guest looks the code up,
and the server tells each the other's public address, so both punch through their routers at
once and the host needs no open port. Without a server, nothing changes.

Rooms of 3+: the guests also connect to each other, on their own, a few seconds after a newcomer
is in (DWC's mesh making: DirectMatch.cpp's routing hook). Each one's reservation opens its own
router for the other's next one. Until then, or if they can't, the host relays between them.

Not in the pack this comes from either: worldwide rooms (DirectWorldwide.cpp). The game's own public matching runs as it is
(DWC's "anybody" type, started by the game's own search); only the server list it would ask is replaced: the room server names one console
to join. See DirectWorldwide.cpp's notes.

Not in the pack this comes from either: who is believed. The room server knows a host by a random number that only the two
of them have (Mgr::ServerToken), not by its profile id, which everybody it plays with can read. And a guest takes the host's answer only
from where the host can be (Mgr::IsHostAddress): the address its code stands for, the one the room server gave, or the guest's own home.
*/

namespace Pulsar {
namespace DirectJoin {

enum Mode {
    MODE_OFF,
    MODE_HOST,
    MODE_GUEST,
    MODE_WORLDWIDE  // a worldwide room (DirectWorldwide.cpp): host or guest as the game's own matching makes it, and it can change
};

enum Stage {
    STAGE_IDLE,
    STAGE_BRINGUP,  // creating the GT2 socket + QR2 offline (host: fixed port)
    STAGE_DISCOVERY,  // host: UPnP port-map + STUN on the task thread
    STAGE_HOST_READY,  // code known, LAN beacon on, answering HELLOs; UI may enter the room
    STAGE_HELLO,  // guest: probing the host with HELLOs
    STAGE_GUEST_READY,  // HELLO_ACK received; UI may enter the room
    STAGE_IN_ROOM,  // stock matchmaking owns everything from here
    STAGE_FAILED,
    STAGE_WW_SERVER,  // worldwide: asking the room server where it sees us (after bring-up and the address discovery)
    STAGE_WW_READY,  // worldwide: it answered; the UI may start the game's own search
    STAGE_WW_ROOM  // worldwide: the game's search and rooms own everything from here (Mgr::WorldwideTick goes with them)
};

enum FailReason {
    FAIL_NONE,
    FAIL_ACTIVATE,  // offline socket/QR2 bring-up failed
    FAIL_NO_ADDRESS,  // host couldn't determine any usable own IP
    FAIL_HOST_UNREACHABLE,  // guest HELLOs went unanswered
    FAIL_HOST_ROOM_CLOSED,  // host answered, but never opened its room
    FAIL_NO_SERVER,  // worldwide: the room server didn't answer
    FAIL_SERVER_NOT_FOUND  // worldwide: no room server, or its name couldn't be looked up
};

// The host binds a fixed, code-predictable game port (via the DWCi_GT2Startup rand hook)
// so the code only needs to carry 3 variant bits instead of a 16-bit port. Guests keep
// the stock random port. Variants also let two hosts share one NAT / one Dolphin PC.
static const u16 HOST_PORT_BASE = 51000;  // must stay within DWCi_GT2Startup's 0xC000..0xFFFF window
static const u16 HOST_PORT_VARIANTS = 8;

// Wire format of the tiny discovery handshake (PPC native byte order = network order).
// Only ever for players who aren't connected yet: see IsControlPacket.
struct ControlPacket {
    enum Type {
        HELLO = 1,  // guest->host: "is a direct room here?"
        HELLO_ACK = 2,  // host->guest: host pid + group id + the guest's observed endpoint
        // 3 (KEEP_ALIVE) and 5 (PEER_PUNCH) went to connected players in earlier versions: don't reuse them
        PUNCH = 4  // host->newcomer, not in the pack this comes from: opens the sender's router for the receiver; ignored on arrival
    };
    u32 magic;  // 'PULJ'
    u8 version;
    u8 type;
    u16 flags;
    u32 roomKey;  // build gate, same as ResvInfo
    u32 pid;  // sender profile id
    u32 groupId;  // HELLO_ACK: host's DWC group id (0 if the room isn't open yet)
    u32 ipA;  // HELLO_ACK: guest's observed public ip
    u16 portA;  // HELLO_ACK: guest's observed public port
    u16 pad;
};

static const u32 CONTROL_MAGIC = 0x50554C4A;  // 'PULJ'
static const u8 CONTROL_VERSION = 2;
// ControlPacket::flags, worldwide rooms only (0 in a friend room's packets, as before them)
static const u16 CONTROL_FLAG_CANT_TAKE = 1;  // HELLO_ACK: the sender can't take a newcomer now (it is no room's host, or busy with another one)
static const u16 CONTROL_FLAG_WORLDWIDE = 2;  // HELLO, HELLO_ACK: about a worldwide room; a friend room's host doesn't answer such a HELLO

// DirectTransport.cpp: true for one that came from a connected player, which is none of the game's packets (Network/PacketExpansion.cpp)
bool IsControlPacket(const void* data, u32 size);

static const u32 HELLO_INTERVAL_FRAMES = 20;  // ~3/s
static const u32 HELLO_TIMEOUT_FRAMES = 20 * 60;  // ~20s -> FAIL_HOST_UNREACHABLE
static const u32 HELLO_ROOM_TIMEOUT_FRAMES = 120 * 60;  // host answered but hasn't opened its room yet

// The room server's datagram (DirectJoinServer/djserver.py has the same layout and the types' meaning).
// Its size (32) differs from ControlPacket's (28), and only the configured server is listened to.
struct TraversalPacket {
    enum Type {
        REGISTER = 1,  // host -> server: this code is my room (repeated as a keep-alive); ip/port = our public address
        REGISTER_ACK = 2,  // server -> host: ip/port = the host as guests will be told
        LOOKUP = 3,  // guest -> server: where is the room with this code? ip/port = our public address
        LOOKUP_ACK = 4,  // server -> guest: ip/port = the host
        LOOKUP_FAIL = 5,  // server -> guest: no such room right now
        PUNCH_REQUEST = 6,  // server -> host: ip/port = a guest that wants in
        UNREGISTER = 7,  // host -> server: the room is closed
        REGISTER_TAKEN = 8  // server -> host: this code's room is somebody else's there right now
    };
    u32 magic;  // 'PULS'
    u8 version;
    u8 type;
    u16 tokenHi;  // REGISTER, UNREGISTER: our token's high half (Mgr::ServerToken), else 0. It was "flags", always 0, before the token
    u32 roomKey;
    u32 pid;
    u32 codeHi;  // the 12-digit room code
    u32 codeLo;
    // In REGISTER/LOOKUP: our public address as we know it (0 when we don't). The server uses it only when it sees
    // us at a home-network address, i.e. it runs on our own network: that address is no use to the other players.
    u32 ip;
    u16 port;
    u16 tokenLo;  // the token's low half (it was padding, always 0)
};

static const u32 TRAVERSAL_MAGIC = 0x50554C53;  // 'PULS'
static const u8 TRAVERSAL_VERSION = 1;
static const u16 TRAVERSAL_DEFAULT_PORT = 47800;
static const u32 TRAVERSAL_KEEPALIVE_MS = 10000;  // host: REGISTER once the server knows the room, or says it is somebody else's
static const u32 TRAVERSAL_RETRY_MS = 2000;  // host: REGISTER until it does; guest: LOOKUP until the host answers
static const u32 TRAVERSAL_SILENT_MS = 25000;  // host: no answer to 2 keep-alives in a row means the server is gone

// The room server's datagram for worldwide rooms (DirectJoinServer/djserver.py has the same layout, and how it picks). 48 bytes: neither
// ControlPacket's size nor TraversalPacket's
struct WorldwidePacket {
    enum Type {
        STATUS = 1,  // game -> server, every few seconds while it looks or hosts; once with flags 0 when it has joined somebody
        PEER = 2,  // server -> a game that looks: join this console
        NONE = 3,  // server -> a game that looks: nobody right now
        PUNCH = 4,  // server -> the console named in a PEER: that one is coming, open the router for it
        OK = 5  // server -> a game that doesn't look: noted
    };
    enum Flags {
        FLAG_HOST = 1,  // STATUS: can take a newcomer (hosts a room, or looks alone)
        FLAG_CLOSED = 2,  // STATUS: the room is closed for now (a race is starting)
        FLAG_WANT = 4,  // STATUS: looks for a room
        FLAG_BUSY = 1  // NONE: a room exists but is closed: wait for it
    };
    u32 magic;  // 'PULW'
    u8 version;
    u8 type;
    u8 players;  // STATUS: consoles in our room, ours included; PEER: in the named one's
    u8 flags;
    u32 roomKey;
    u32 pid;  // ours; in PEER and PUNCH the named console's
    u32 pool;  // which worldwide (mode and region): only the same meet
    u32 groupId;
    u32 ip;  // STATUS: our public address as we know it (as TraversalPacket's); PEER, PUNCH: the named console's
    u16 port;
    u16 lanPort;  // STATUS: ours; PEER, PUNCH: the named console's, with lanIp
    u32 lanIp;  // STATUS: ours; PEER, PUNCH: the named console's when it is behind our own public address (same home), else 0
    u32 selfIp;  // from the server: where it sees us, as the others are told
    u16 selfPort;
    u16 count;  // from the server: players in this pool
    u32 token;  // STATUS: our token (Mgr::ServerToken); answers repeat it (0 in PUNCH)
};

static const u32 WORLDWIDE_MAGIC = 0x50554C57;  // 'PULW'
static const u8 WORLDWIDE_VERSION = 1;
// A pool = the kind of race ('vs' or 'bt') and the pack's region for it (Network/Region.cpp: 0x36B, 0x36C for Online TT), as the game's
// own search has them in its filter. This one is the VS races', and what the first message asks with before a mode is picked
static const u32 WORLDWIDE_POOL_VS = 0x7673036B;
static const u32 WORLDWIDE_POOL_BATTLE_KIND = 0x62740000;  // 'bt', to which the region is added
static const u32 WORLDWIDE_POOL_VS_KIND = 0x76730000;  // 'vs'
static const u32 WORLDWIDE_IDLE_MS = 10000;  // a message to the room server while no search runs (the game's mode page): keeps the router's entry for our socket
static const u32 WORLDWIDE_LOOK_MS = 2000;  // STATUS while looking alone
static const u32 WORLDWIDE_HOST_MS = 5000;  // STATUS as a room's host (and at once when its players or its open/closed change)
static const u32 WORLDWIDE_HELLO_MS = 333;  // HELLO to the named console
static const u32 WORLDWIDE_HELLO_TIMEOUT_MS = 5000;  // it never answered: ask the room server again
static const u32 WORLDWIDE_SERVER_TIMEOUT_MS = 10000;  // the room server never answered the first STATUS: FAIL_NO_SERVER

// Whether the menus offer worldwide rooms (DirectWorldwide.cpp)
extern bool worldwideOffered;

// The room server built into the code (DirectJoinEntry.cpp), used whenever there is one; false if its name is left empty
bool GetTraversalServer(const char*& host, u16& port);

// The room server's state, for a status display in the room (none uses it yet in this pack). Live for a host, whose keep-alives the server answers every
// 10 s; a guest only talks to it until the host answers, so for a guest it is whether the server answered then
enum TraversalStatus {
    TRAVERSAL_OFF,  // no server is built in
    TRAVERSAL_NOT_FOUND,  // its name couldn't be looked up
    TRAVERSAL_NO_ANSWER,
    TRAVERSAL_CONNECTED,
    TRAVERSAL_CODE_IN_USE  // host: somebody else has this room code there right now
};
TraversalStatus GetTraversalStatus();

class Mgr {
   public:
    static Mgr sInstance;

    Mgr() : mode(MODE_OFF), stage(STAGE_IDLE), failReason(FAIL_NONE) {}

    static bool IsActive() { return sInstance.mode != MODE_OFF; }
    static bool IsHost() { return sInstance.mode == MODE_HOST; }
    static bool IsGuest() { return sInstance.mode == MODE_GUEST; }
    static bool IsWorldwide() { return sInstance.mode == MODE_WORLDWIDE; }

    // UI entry points
    void StartHost();  // begin bring-up on a fixed port, then discovery
    void StartJoin();  // begin bring-up on a random port; target set by SetJoinTarget
    void StartWorldwide();  // begin bring-up on a random port, then ask the room server where it sees us
    void SetJoinTarget(u32 hostIp, u32 portVariant);  // from a decoded join code
    void Reset();  // back to MODE_OFF, restores the tapped callback, closes beacon sockets
    void CleanupOnExit();  // Reset + schedule a clean RKNet/DWC shutdown (pre-room aborts)
    void Update();  // pumped every menu frame while on the connect screen

    // DirectLogin.cpp
    bool BringUpDwcOffline();  // idempotent socket/QR2/state bring-up; true once live
    //static bool HasEstablishedProfile();
    static u32 GetSavedProfileId();
    static u32 ServerToken();  // the random number the room server knows this game by; never 0, the same until the game is closed
    static void StirServerToken();  // a moment the player chose (a button press): its time goes into the token to come

    // DirectTransport.cpp
    void InstallSocketTap();
    void SendControl(u32 ip, u16 port, u8 type, u32 groupId = 0, u32 ipA = 0, u16 portA = 0, u16 flags = 0);
    void OnControlPacket(u32 srcIp, u16 srcPort, const ControlPacket& packet);
    bool IsHostAddress(u32 ip) const;  // guest: whether the room's host can be at this address (a HELLO_ACK from elsewhere is nobody's)
    bool HostMayBeHome() const;  // guest: whether the host can be on our own network

    // DirectTransport.cpp, the room server (not in the pack this comes from)
    void ResolveTraversalServer();  // task thread: the configured server's address, into traversalIp/Port
    void SendTraversal(u8 type);  // to the server, from the game socket, about joinCode
    void OnTraversalPacket(u32 srcIp, u16 srcPort, const TraversalPacket& packet);
    void TraversalHostTick();  // host: (re)register the code; menu, room and race frames
    void TraversalGuestTick();  // guest: look the code up until the host answers; menu frames
    void PunchTo(u32 ip, u16 port);  // a datagram that opens our router for that endpoint

    // DirectWorldwide.cpp (not in the pack this comes from). Everything but the first two runs on the network thread
    void WorldwideUpdate();  // menu thread, from Update: the stages before the game's search starts
    void SendWorldwideStatus(u8 flags, u8 players);
    void OnWorldwideSearchStarted();  // after the game's DWC_ConnectToAnybodyAsync: the self lookup, then looking
    void WorldwideTick();  // every pass of the network loop
    void OnWorldwidePacket(u32 srcIp, u16 srcPort, const WorldwidePacket& packet);
    void OnWorldwideHello(u32 srcIp, u16 srcPort, const ControlPacket& packet);
    void OnWorldwideHelloAck(u32 srcIp, u16 srcPort, const ControlPacket& packet);
    void DropWorldwidePeer(const char* why, u32 avoidMs);
    void WorldwideRoute(DWC::MatchControl& mc) const;  // where to connect to whoever answered our reservation
    bool WorldwideTellAddress(const DWC::MatchControl& mc, u32& ip, u16& port) const;  // what TELL_ADDR tells it, if not our public address
    void WorldwideHomeAddress(u32& ip, u16& port) const;  // a match command's destination, for a console in our own home

    // DirectMatch.cpp: what the stock ServerBrowser self-lookup callback would have done -
    // insert our own NodeInfo at nodes[0]. advanceMatch runs DWCi_StartMatch afterwards
    // (host: -> SV_WAITING). The guest instead drives the reservation itself.
    void CompleteSelfLookup(bool isHost, bool advanceMatch);

    GT2::Socket* GetGameSocket() const;

    // True SDK ABI of the unrecognized-message callback: the repo header declares the
    // socket parameter by value, but the game passes GT2Socket* (a pointer)
    typedef int (*RawUnrecognizedCb)(GT2::Socket* socket, u32 ip, u16 port, u8* message, int len);

    Mode mode;
    Stage stage;
    FailReason failReason;
    u32 stageFrames;

    u16 portVariant;  // host: current fixed-port bind attempt; guest: from the code
    u16 localPort;  // our bound game port, once the socket is up
    u32 lanIp;  // cached at bring-up: the IOSSocket shim is single-threaded (menu thread),
                // and this is also read from the RKNet thread (CompleteSelfLookup)

    // guest side (targets; hostIp/hostPort re-learned from the HELLO_ACK's source address,
    // which is the address that provably works, LAN or WAN)
    u32 hostIp;
    u16 hostPort;
    u32 hostLanIp;  // from the LAN beacon, 0 if none seen
    u16 hostLanPort;  // the beacon's game port; hostPort is the public one
    bool hostSeen;  // a HELLO_ACK arrived, even if the room wasn't open yet
    bool helloSent;  // a HELLO went out for the code typed: no answer can be the host's before
    u32 codeIp;  // the address the typed code stands for (hostIp is that too, until the host answers from another one)
    u32 hostPid;  // from HELLO_ACK
    u32 hostGroupId;  // from HELLO_ACK
    u32 helloCountdown;

    // own public endpoint discovery (host: UPnP+STUN before showing the code; guest: STUN
    // while the code is being typed - both peers knowing their true public IP is what lets
    // the stock local-vs-public route selection detect a shared NAT and use LAN addresses)
    u32 publicIp;  // own public, or LAN ip fallback
    u64 joinCode;
    volatile u32 discoveredIp;  // written by the task thread
    volatile bool discoveryDone;
    volatile bool portMapped;
    volatile bool cgnatSuspected;
    u8 pad_discovery; // Keep 4-byte struct alignment

    bool GuestEndpointSettled() const { return discoveryDone || stageFrames > 3 * 60; }

    bool enteredRoom;  // room entry handed to the stock friend-room flow
    u8 pad_room[3];
    RawUnrecognizedCb originalUnrecognizedCb;
    bool tapInstalled;
    u8 pad_tap[3];

    // the room server: written on the task thread (address) and the network thread (answers), read on
    // the menu thread; all reset by Reset()
    volatile u32 traversalIp;  // 0: no server (none configured, not found yet, or not found)
    volatile u16 traversalPort;
    volatile bool traversalRegistered;  // host: the server answered a REGISTER
    volatile bool traversalTaken;  // host: the server's last answer was that our code's room is somebody else's
    u64 traversalLastSend;  // OS time of the last REGISTER (host) or LOOKUP (guest)
    volatile u32 traversalHostIp;  // guest: the host as the server sees it, 0 until it answers
    volatile u16 traversalHostPort;
    u16 pad_traversal;
    volatile u32 traversalAnswerMs;  // OS time in ms of the server's last answer (network thread), 0: none yet this session

    // worldwide rooms (DirectWorldwide.cpp), all reset by Reset(). The first block is written on the network thread and read on the menu
    // thread; the rest belongs to the network thread
    volatile u32 wwSelfIp;  // where the room server sees us, 0 until it answers: our public address for the room's list
    volatile u16 wwSelfPort;
    volatile u16 wwCount;  // players in our pool, as the server's last answer said
    volatile bool wwBusy;  // its last answer: a room exists but is closed, we wait for it
    volatile bool wwSearching;  // the game's search or room is under way (from its DWC_ConnectToAnybodyAsync to its leaving)
    bool wwRetrySearch;  // DWC refused the search: have the network loop ask again
    u8 wwRetries;
    u32 wwToken;  // ServerToken()
    u32 wwPool;  // the pool of the search under way (set when the game starts it, from its kind of race and the region)
    u32 wwPeerPid;  // the console the room server named, 0: none
    u32 wwPeerIp;  // its public address; where its HELLO_ACK came from once wwPeerSeen
    u32 wwPeerLanIp;  // its home-network address when it is in our own home, else 0
    u16 wwPeerPort;
    u16 wwPeerLanPort;
    bool wwPeerSeen;  // it answered, our reservation is with it
    bool wwSaidLeft;  // the server was told that we look no more
    u16 wwSeenPort;  // where the peer saw us: told to it alone (TELL_ADDR), in a home it differs from our public address
    u32 wwSeenIp;
    u32 wwPeerSinceMs;
    u32 wwAvoidPid;  // not that one again until wwAvoidUntilMs
    u32 wwAvoidUntilMs;
    u32 wwNextStatusMs;
    u32 wwNextHelloMs;
    u32 wwLeftUntilMs;  // as a guest: "not looking any more" is repeated until then, against a lost one
    s32 wwLastState;
    s32 wwLastPlayers;
    s32 wwLastFlags;
};

// Called every menu frame from the WFCConnect per-frame hook (Network/CancelConnection.cpp).
void DirectJoinPump();

// Called from the shared DWC_SetupGameServer callsite wrapper (Network/Matchmaking.cpp)
// after the stock setup runs; completes the serverless host room when Direct-Join hosting.
void OnHostRoomSetup(bool setupSucceeded);

// Server setting helpers (DirectJoinEntry.cpp).
bool IsDirectJoinSelected();
// Called from the DWC_LoginAsync callsite wrapper; true = Direct-Join took over, skip login.
bool HandleLoginGate();

// DirectErrors.cpp, not in the pack this comes from: clears DWC's last error, fatal ones
// included (DWC's own clear keeps those), with the network down. See its comment.
void ClearDWCError();

}  // namespace DirectJoin
}  // namespace Pulsar
#endif
