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
*/

namespace Pulsar {
namespace DirectJoin {

enum Mode {
    MODE_OFF,
    MODE_HOST,
    MODE_GUEST
};

enum Stage {
    STAGE_IDLE,
    STAGE_BRINGUP,  // creating the GT2 socket + QR2 offline (host: fixed port)
    STAGE_DISCOVERY,  // host: UPnP port-map + STUN on the task thread
    STAGE_HOST_READY,  // code known, LAN beacon on, answering HELLOs; UI may enter the room
    STAGE_HELLO,  // guest: probing the host with HELLOs
    STAGE_GUEST_READY,  // HELLO_ACK received; UI may enter the room
    STAGE_IN_ROOM,  // stock matchmaking owns everything from here
    STAGE_FAILED
};

enum FailReason {
    FAIL_NONE,
    FAIL_ACTIVATE,  // offline socket/QR2 bring-up failed
    FAIL_NO_ADDRESS,  // host couldn't determine any usable own IP
    FAIL_HOST_UNREACHABLE,  // guest HELLOs went unanswered
    FAIL_HOST_ROOM_CLOSED  // host answered, but never opened its room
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
        REGISTER_TAKEN = 8  // server -> host: another host holds this code
    };
    u32 magic;  // 'PULS'
    u8 version;
    u8 type;
    u16 flags;
    u32 roomKey;
    u32 pid;
    u32 codeHi;  // the 12-digit room code
    u32 codeLo;
    // In REGISTER/LOOKUP: our public address as we know it (0 when we don't). The server uses it only when it sees
    // us at a home-network address, i.e. it runs on our own network: that address is no use to the other players.
    u32 ip;
    u16 port;
    u16 pad;
};

static const u32 TRAVERSAL_MAGIC = 0x50554C53;  // 'PULS'
static const u8 TRAVERSAL_VERSION = 1;
static const u16 TRAVERSAL_DEFAULT_PORT = 47800;
static const u32 TRAVERSAL_KEEPALIVE_MS = 10000;  // host: REGISTER once the server knows the room
static const u32 TRAVERSAL_RETRY_MS = 2000;  // host: REGISTER until it does; guest: LOOKUP until the host answers
static const u32 TRAVERSAL_SILENT_MS = 25000;  // host: no answer to 2 keep-alives in a row means the server is gone

// The room server built into the code (DirectJoinEntry.cpp), used whenever there is one; false if its name is left empty
bool GetTraversalServer(const char*& host, u16& port);

// The room server's state, for a status display in the room (none uses it yet in this pack). Live for a host, whose keep-alives the server answers every
// 10 s; a guest only talks to it until the host answers, so for a guest it is whether the server answered then
enum TraversalStatus {
    TRAVERSAL_OFF,  // no server is built in
    TRAVERSAL_NOT_FOUND,  // its name couldn't be looked up
    TRAVERSAL_NO_ANSWER,
    TRAVERSAL_CONNECTED,
    TRAVERSAL_CODE_IN_USE  // host: another host has this room code there
};
TraversalStatus GetTraversalStatus();

class Mgr {
   public:
    static Mgr sInstance;

    Mgr() : mode(MODE_OFF), stage(STAGE_IDLE), failReason(FAIL_NONE) {}

    static bool IsActive() { return sInstance.mode != MODE_OFF; }
    static bool IsHost() { return sInstance.mode == MODE_HOST; }
    static bool IsGuest() { return sInstance.mode == MODE_GUEST; }

    // UI entry points
    void StartHost();  // begin bring-up on a fixed port, then discovery
    void StartJoin();  // begin bring-up on a random port; target set by SetJoinTarget
    void SetJoinTarget(u32 hostIp, u32 portVariant);  // from a decoded join code
    void Reset();  // back to MODE_OFF, restores the tapped callback, closes beacon sockets
    void CleanupOnExit();  // Reset + schedule a clean RKNet/DWC shutdown (pre-room aborts)
    void Update();  // pumped every menu frame while on the connect screen

    // DirectLogin.cpp
    bool BringUpDwcOffline();  // idempotent socket/QR2/state bring-up; true once live
    //static bool HasEstablishedProfile();
    static u32 GetSavedProfileId();

    // DirectTransport.cpp
    void InstallSocketTap();
    void SendControl(u32 ip, u16 port, u8 type, u32 groupId = 0, u32 ipA = 0, u16 portA = 0);
    void OnControlPacket(u32 srcIp, u16 srcPort, const ControlPacket& packet);

    // DirectTransport.cpp, the room server (not in the pack this comes from)
    void ResolveTraversalServer();  // task thread: the configured server's address, into traversalIp/Port
    void SendTraversal(u8 type);  // to the server, from the game socket, about joinCode
    void OnTraversalPacket(u32 srcIp, u16 srcPort, const TraversalPacket& packet);
    void TraversalHostTick();  // host: (re)register the code; menu, room and race frames
    void TraversalGuestTick();  // guest: look the code up until the host answers; menu frames
    void PunchTo(u32 ip, u16 port);  // a datagram that opens our router for that endpoint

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
    volatile bool traversalTaken;  // host: another host holds our code there
    u64 traversalLastSend;  // OS time of the last REGISTER (host) or LOOKUP (guest)
    volatile u32 traversalHostIp;  // guest: the host as the server sees it, 0 until it answers
    volatile u16 traversalHostPort;
    u16 pad_traversal;
    volatile u32 traversalAnswerMs;  // OS time in ms of the server's last answer (network thread), 0: none yet this session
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
