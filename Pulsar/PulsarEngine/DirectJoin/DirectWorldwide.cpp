/*
Worldwide rooms on Direct Join. Not in the pack Direct Join comes from.

A worldwide room needs a server for one thing only: to know who else is looking. Everything else is the game's own code, running between
the consoles, and it is left as it is:
 - the game's search (Pages::GlobeSearch, RKNet::Controller::StartSearchRegion) calls DWC_ConnectToAnybodyAsync, DWC's "anybody" matching;
 - a console that looks waits in DWC_MATCH_STATE_CL_SEARCH_HOST. It takes the first reservation that comes and becomes the room's host by
   that, all in DWC; later ones join the host. A host that leaves is replaced by DWC itself. A reservation that gets no answer, or a
   refusal, sends DWC back to looking by itself (no error), which the friend room's matching types do not do;
 - voting, the races, the room closing for a race's start and newcomers watching until the next one: RKNet and the pages, as on any server.

What the game would ask GameSpy's server list is answered by Direct Join's room server instead (DirectJoinServer/djserver.py, the
WorldwidePacket of DirectJoin.hpp):
 - while it looks alone, a console sends STATUS every 2 s. The server answers PEER (join this console), or NONE. It names the fullest open
   room; nobody while a room is only closed for a race's start (so everybody waits for the same room); else the console that has been
   looking the longest, so of two that look the newer joins the older and they never ask each other;
 - the named console gets PUNCH, and sends a packet toward the newcomer: both routers are open for each other;
 - the newcomer sends HELLOs to the named console until its HELLO_ACK comes. That one says in its flags whether the console can take
   anybody right now. Then the reservation goes out, as the server list's callback would have sent it (DWCi_SBCallback);
 - a room's host sends STATUS every 5 s, and at once when its players or its open/closed state change; a guest says once that it looks
   no more. So the server always knows each room's host, also after a host change.

Addresses. The room's list of players must hold everybody's public address, for the others to connect to: it is what the room server sees
us at (wwSelfIp/Port, into MatchControl::qr2IP/qr2Port before the search). Two consoles in one home (or two Dolphins on one PC) can't
reach each other there, as routers rarely send packets for their own public address back inside: the room server gives such two each
other's home-network address, a match command for a console behind our own public address goes to its home address (the room's list has
both), and so does the connection.

Threads: the stages before the search (WorldwideUpdate) run on the menu thread, as Mgr::Update. Everything else runs on the network
thread, where DWC runs: WorldwideTick is called from RKNet's loop, and the packets arrive in GT2's callback.
*/

#include <DirectJoin/DirectJoin.hpp>
#include <DirectJoin/Net/IOSSocket.hpp>
#include <Network/RoomKey.hpp>
#include <runtimeWrite.hpp>
#include <MarioKartWii/RKNet/RKNetController.hpp>
#include <core/rvl/DWC/DWCCore.hpp>
#include <core/rvl/DWC/DWCMatch.hpp>
#include <core/rvl/OS/OS.hpp>
#include <include/c_string.h>
#include <PulsarSystem.hpp>

extern "C" {
BOOL DWC_ConnectToAnybodyAsync(u8 numEntry, const char* addFilter, void* matchedCb, void* matchedParam, void* newClientCb,
                               void* newClientParam, void* evalCb, void* evalParam, void* attemptCb, void* userData,
                               void* attemptParam);  // 800d1840
void DWC_ProcessFriendsMatch(void);  // 800d115c
u32 DWC_GetAidBitmap(void);  // 800d24b4
BOOL DWC_IsServerMyself(void);  // 800d2760
BOOL DWC_GetSuspendMatch(void);  // 800d49b4
}

namespace Pulsar {
namespace DirectJoin {

// The menus offer worldwide rooms (the "Worldwide / Friend Room" question, DirectJoinUI.cpp). Off, Direct Join is as it was before them
bool worldwideOffered = true;

static u32 NowMs() {
    return static_cast<u32>(OS::TicksToMilliseconds(OS::GetTime()));
}

// now is at or past `at`. Both are the console's clock in milliseconds, cut to 32 bits: a number that wraps around every 49 days, so
// `at` must be a time set from the clock (a "next time" left at 0 is in the past on some days and in the future on others: in a first
// version that kept every console whose clock wasn't in the right 25 days from ever asking the room server)
static bool IsPast(u32 now, u32 at) {
    return static_cast<s32>(now - at) >= 0;
}

static u32 CountPlayers() {
    u32 bitmap = DWC_GetAidBitmap();
    u32 count = 0;
    for (; bitmap != 0; bitmap >>= 1) count += bitmap & 1;
    return count;
}

void Mgr::StartWorldwide() {
    Reset();
    mode = MODE_WORLDWIDE;
    stage = STAGE_BRINGUP;
    // what the room server knows us by, with our profile id and the address it sees us at (in a first version a number from the clock that
    // only matched answers to questions: anybody could speak for any profile id there)
    wwToken = ServerToken();
    wwPool = WORLDWIDE_POOL_VS;
    wwLastPlayers = -1;
    wwLastFlags = -1;
}

void Mgr::SendWorldwideStatus(u8 flags, u8 players) {
    const DWC::FriendsMatchControl* fmc = DWC::FriendsMatchControl::sInstance;
    const u32 serverIp = traversalIp;
    if (fmc == nullptr || fmc->gt2Socket == nullptr || serverIp == 0) return;
    const DWC::MatchControl* mc = DWC::MatchControl::sInstance;
    WorldwidePacket packet;
    memset(&packet, 0, sizeof(packet));
    packet.magic = WORLDWIDE_MAGIC;
    packet.version = WORLDWIDE_VERSION;
    packet.type = WorldwidePacket::STATUS;
    packet.players = players;
    packet.flags = flags;
    packet.roomKey = Network::HARD_CODED_ROOM_KEY;
    packet.pid = GetSavedProfileId();
    packet.pool = wwPool;
    packet.groupId = mc != nullptr ? mc->groupId : 0;
    packet.ip = discoveredIp;  // as TraversalPacket's: only used by a server on our own network
    packet.port = localPort;
    packet.lanPort = localPort;
    packet.lanIp = lanIp;
    packet.token = wwToken;
    Net::SendToRaw(static_cast<s32>(fmc->gt2Socket->socket), serverIp, traversalPort, &packet, sizeof(packet));
}

// The stages before the game's search, on the menu thread: after the socket is up (BringUpDwcOffline) and the address task has found the
// room server (GuestStunTask), ask it where it sees us. Its answer arrives on the network thread (OnWorldwidePacket)
void Mgr::WorldwideUpdate() {
    if (stage != STAGE_WW_SERVER) return;
    const u32 now = NowMs();
    if (!discoveryDone) {
        if (stageFrames > 12 * 60) {  // the task never came back
            failReason = FAIL_NO_SERVER;
            stage = STAGE_FAILED;
        }
        wwPeerSinceMs = 0;
        return;
    }
    if (wwPeerSinceMs == 0) {  // the server's time to answer starts when its address is known, and the first STATUS goes out now
        wwPeerSinceMs = now != 0 ? now : 1;
        wwNextStatusMs = now;
    }
    if (traversalIp == 0) {
        OS::Report("DJ: worldwide: the room server's address wasn't found\n");
        failReason = FAIL_SERVER_NOT_FOUND;
        stage = STAGE_FAILED;
        return;
    }
    if (wwSelfIp != 0) {
        DWC::MatchControl* mc = DWC::MatchControl::sInstance;
        if (mc != nullptr) {
            mc->qr2IP = wwSelfIp;
            mc->qr2Port = wwSelfPort;
        }
        publicIp = wwSelfIp;
        OS::Report("DJ: worldwide: the room server sees us at %08x:%d\n", wwSelfIp, wwSelfPort);
        stage = STAGE_WW_READY;
        stageFrames = 0;
        return;
    }
    if (now - wwPeerSinceMs > WORLDWIDE_SERVER_TIMEOUT_MS) {
        OS::Report("DJ: worldwide: no answer from the room server\n");
        failReason = FAIL_NO_SERVER;
        stage = STAGE_FAILED;
        return;
    }
    if (IsPast(now, wwNextStatusMs)) {
        // with no flags: the server says where it sees us, and doesn't list us (no mode is picked yet: nobody may be sent to us)
        wwNextStatusMs = now + 1000;
        SendWorldwideStatus(0, 1);
    }
}

// --- Hook: the null server browser inside DWCi_ConnectToAnybodyAsync ---------------------
// As DirectMatch.cpp's SkipNullServerBrowserBail does for DWCi_ConnectToGameServerFromGroupId: with no GameSpy login there is no
// server browser, and the game answers that with DWCi_HandleSBError(5), which would end the search with an error. Going on with none is
// the state Direct Join's friend rooms already run in: its updates are suppressed (DirectJoinHooks.cpp), QR2 too.
static int SkipNullServerBrowserBailAnybody(int sbError) {
    if (Mgr::IsActive()) return 0;
    return DWC::DWCi_HandleSBError(sbError);
}
kmCall(0x800d53ac, SkipNullServerBrowserBailAnybody);

// --- Hook: the game's worldwide search (RKNet::Controller::ConnectToAnybodyAsync's DWC call) ---
// The game's own call, then what the server list's answer to "where am I" would have done: our own record at the head of the list, and
// the match's start (DWC_MATCH_STATE_CL_SEARCH_HOST for this matching type)
static BOOL WorldwideSearch(u8 numEntry, const char* addFilter, void* matchedCb, void* matchedParam, void* newClientCb,
                            void* newClientParam, void* evalCb, void* evalParam, void* attemptCb, void* userData,
                            void* attemptParam) {
    Mgr& mgr = Mgr::sInstance;
    if (!Mgr::IsWorldwide()) {
        return DWC_ConnectToAnybodyAsync(numEntry, addFilter, matchedCb, matchedParam, newClientCb, newClientParam, evalCb, evalParam,
                                         attemptCb, userData, attemptParam);
    }
    DWC::FriendsMatchControl* fmc = DWC::FriendsMatchControl::sInstance;
    if (fmc != nullptr) fmc->state = DWC::DWC_STATE_ONLINE;  // what the call wants, as DirectMatch.cpp's GuestConnectToRoom
    const BOOL ret = DWC_ConnectToAnybodyAsync(numEntry, addFilter, matchedCb, matchedParam, newClientCb, newClientParam, evalCb,
                                               evalParam, attemptCb, userData, attemptParam);
    if (ret == 0) {
        // RKNet's loop goes on as if the search ran: have it ask again (WorldwideTick), a few times
        OS::Report("DJ: worldwide: DWC refused the search (dwcState=%d)\n", fmc != nullptr ? fmc->state : -1);
        mgr.wwRetrySearch = mgr.wwRetries < 5;
        ++mgr.wwRetries;
        return 0;
    }
    mgr.OnWorldwideSearchStarted();
    return ret;
}
kmCall(0x806595a0, WorldwideSearch);

void Mgr::OnWorldwideSearchStarted() {
    DWC::MatchControl* mc = DWC::MatchControl::sInstance;
    if (mc == nullptr) return;
    // which worldwide: the kind of race the game's mode page started (VS or battle), and the region it set (0x36C is Online TT)
    const RKNet::Controller* controller = RKNet::Controller::sInstance;
    const bool isBattle = controller != nullptr &&
                          (controller->roomType == RKNet::ROOMTYPE_BT_WW || controller->roomType == RKNet::ROOMTYPE_BT_REGIONAL);
    const u32 region = System::sInstance != nullptr ? System::sInstance->netMgr.region : 0x36B;
    wwPool = (isBattle ? WORLDWIDE_POOL_BATTLE_KIND : WORLDWIDE_POOL_VS_KIND) | (region & 0xFFFF);
    mc->qr2IP = wwSelfIp;
    mc->qr2Port = wwSelfPort;
    CompleteSelfLookup(false, true);
    wwPeerPid = 0;
    wwPeerSeen = false;
    wwSeenIp = 0;
    wwSaidLeft = false;
    wwLeftUntilMs = 0;
    wwRetries = 0;
    wwLastState = mc->state;
    wwLastPlayers = -1;
    wwLastFlags = -1;
    wwNextStatusMs = NowMs();
    stage = STAGE_WW_ROOM;
    wwSearching = true;
    OS::Report("DJ: worldwide: looking for players (pool %08x, state %d)\n", wwPool, mc->state);
}

void Mgr::DropWorldwidePeer(const char* why, u32 avoidMs) {
    const u32 now = NowMs();
    if (wwPeerPid != 0) OS::Report("DJ: worldwide: giving up on pid %u (%s)\n", wwPeerPid, why);
    wwAvoidPid = wwPeerPid;
    wwAvoidUntilMs = now + avoidMs;
    wwPeerPid = 0;
    wwPeerSeen = false;
    wwNextStatusMs = now + 300;
}

// --- Hook: RKNet's network loop (RKNet::Controller::MainLoop's DWC_ProcessFriendsMatch) ---
static void ProcessFriendsMatchAndWorldwide() {
    DWC_ProcessFriendsMatch();
    Mgr::sInstance.WorldwideTick();
}
kmCall(0x80657688, ProcessFriendsMatchAndWorldwide);

void Mgr::WorldwideTick() {
    if (mode != MODE_WORLDWIDE) return;
    RKNet::Controller* controller = RKNet::Controller::sInstance;
    DWC::FriendsMatchControl* fmc = DWC::FriendsMatchControl::sInstance;
    DWC::MatchControl* mc = DWC::MatchControl::sInstance;
    if (controller == nullptr || fmc == nullptr || mc == nullptr || fmc->gt2Socket == nullptr) return;
    if (wwRetrySearch) {  // DWC refused the search: the loop asks again when it is idle with a room type set
        wwRetrySearch = false;
        if (controller->connectionState == RKNet::CONNECTIONSTATE_ROOM && controller->roomType != RKNet::ROOMTYPE_NONE) {
            fmc->state = DWC::DWC_STATE_ONLINE;
            controller->connectionState = RKNet::CONNECTIONSTATE_IDLE;
        }
        return;
    }
    const u32 now = NowMs();
    if (!wwSearching) {
        // no search under way (the game's mode page, before a search or between two): a message to the room server now and then keeps
        // the router's entry for our socket, so that our public port is still the one the server told us when the next search starts
        if (wwSelfIp != 0 && (stage == STAGE_WW_READY || stage == STAGE_WW_ROOM) && IsPast(now, wwNextStatusMs)) {
            wwNextStatusMs = now + WORLDWIDE_IDLE_MS;
            SendWorldwideStatus(0, 1);
        }
        return;
    }
    if (controller->roomType == RKNet::ROOMTYPE_NONE) {
        // the game left its search or its room (the loop closed the connections and cancelled the match): the room server forgets us,
        // until the game's next search
        OS::Report("DJ: worldwide: the game stopped looking\n");
        wwSearching = false;
        wwPeerPid = 0;
        wwPeerSeen = false;
        wwNextStatusMs = now + WORLDWIDE_IDLE_MS;
        SendWorldwideStatus(0, 1);
        return;
    }
    mc->sbUpdateRequestTime = 0;  // the server browser's updates never answer here: no timeout for them

    if (mc->state == DWC::DWC_MATCH_STATE_SEARCH_OWN) {
        // a newcomer that never arrived: DWC starts its search over, and asks the server list for itself again. Answer as at the start
        OS::Report("DJ: worldwide: DWC starts looking again\n");
        mc->qr2IP = wwSelfIp;
        mc->qr2Port = wwSelfPort;
        CompleteSelfLookup(false, true);
    }
    const s32 state = mc->state;
    const u32 players = CountPlayers();
    if (state == DWC::DWC_MATCH_STATE_CL_SEARCH_HOST && wwLastState == DWC::DWC_MATCH_STATE_CL_WAIT_RESV && wwPeerPid != 0) {
        DropWorldwidePeer("no answer, refused or busy", 4000);  // DWC went back to looking by itself
    }
    wwLastState = state;

    if (players < 2) {
        wwLastPlayers = -1;  // a room to come says so at once
        wwLastFlags = -1;
        if (state == DWC::DWC_MATCH_STATE_SV_WAITING) {
            // host of nobody (the others left, or a newcomer never arrived): it can't join anybody now, but can be joined
            if (IsPast(now, wwNextStatusMs)) {
                wwNextStatusMs = now + WORLDWIDE_LOOK_MS;
                SendWorldwideStatus(WorldwidePacket::FLAG_HOST, 1);
            }
            return;
        }
        if (state != DWC::DWC_MATCH_STATE_CL_SEARCH_HOST) return;  // a reservation, ours or somebody's, is on its way
        if (wwPeerPid == 0) {
            if (IsPast(now, wwNextStatusMs)) {
                wwNextStatusMs = now + WORLDWIDE_LOOK_MS;
                SendWorldwideStatus(WorldwidePacket::FLAG_WANT | WorldwidePacket::FLAG_HOST, 1);
            }
            return;
        }
        if (wwPeerSeen) return;
        if (now - wwPeerSinceMs > WORLDWIDE_HELLO_TIMEOUT_MS) {
            DropWorldwidePeer("unreachable", 8000);
            return;
        }
        if (IsPast(now, wwNextHelloMs)) {
            wwNextHelloMs = now + WORLDWIDE_HELLO_MS;
            SendControl(wwPeerIp, wwPeerPort, ControlPacket::HELLO, 0, 0, 0, CONTROL_FLAG_WORLDWIDE);
            if (wwPeerLanIp != 0) SendControl(wwPeerLanIp, wwPeerLanPort, ControlPacket::HELLO, 0, 0, 0, CONTROL_FLAG_WORLDWIDE);
        }
        return;
    }

    // in a room
    wwPeerPid = 0;
    wwPeerSeen = false;
    if (DWC_IsServerMyself()) {
        const s32 flags = WorldwidePacket::FLAG_HOST | (DWC_GetSuspendMatch() ? WorldwidePacket::FLAG_CLOSED : 0);
        if (IsPast(now, wwNextStatusMs) || static_cast<s32>(players) != wwLastPlayers || flags != wwLastFlags) {
            wwNextStatusMs = now + WORLDWIDE_HOST_MS;
            wwLastPlayers = players;
            wwLastFlags = flags;
            wwLeftUntilMs = 0;
            SendWorldwideStatus(static_cast<u8>(flags), static_cast<u8>(players));
        }
    } else if (wwLastFlags != 0) {  // a guest now: the server is told that we look no more, a few times against a lost one
        wwLastFlags = 0;
        wwLastPlayers = players;
        wwLeftUntilMs = now + 2500;
        wwNextStatusMs = now;
    } else if (wwLeftUntilMs != 0 && IsPast(now, wwNextStatusMs)) {
        wwNextStatusMs = now + 1000;
        SendWorldwideStatus(0, static_cast<u8>(players));
        if (IsPast(now, wwLeftUntilMs)) wwLeftUntilMs = 0;
    }
}

// The room server's answers (DirectTransport.cpp's tap hands them over)
void Mgr::OnWorldwidePacket(u32 srcIp, u16 srcPort, const WorldwidePacket& packet) {
    if (mode != MODE_WORLDWIDE || traversalIp == 0 || srcIp != traversalIp || srcPort != traversalPort) return;  // only our server
    if (packet.version != WORLDWIDE_VERSION || packet.roomKey != Network::HARD_CODED_ROOM_KEY || packet.pool != wwPool) return;
    if (packet.type != WorldwidePacket::PUNCH && packet.token != wwToken) return;  // an earlier session's
    const u32 now = NowMs();
    traversalAnswerMs = now != 0 ? now : 1;
    DWC::MatchControl* mc = DWC::MatchControl::sInstance;
    if (packet.selfIp != 0 && wwSelfIp == 0) {
        wwSelfPort = packet.selfPort;
        wwSelfIp = packet.selfIp;  // last: WorldwideUpdate reads the pair from the menu thread
    } else if (packet.selfIp != 0 && (packet.selfIp != wwSelfIp || packet.selfPort != wwSelfPort) && wwSearching && mc != nullptr &&
               mc->state == DWC::DWC_MATCH_STATE_CL_SEARCH_HOST && wwPeerPid == 0 && CountPlayers() < 2) {
        // the router gave our socket another public address meanwhile. While we look alone and are after nobody, what the room's list
        // will say about us can still follow: our own record and what reservations carry
        OS::Report("DJ: worldwide: the room server sees us at %08x:%d now\n", packet.selfIp, packet.selfPort);
        wwSelfPort = packet.selfPort;
        wwSelfIp = packet.selfIp;
        mc->qr2IP = packet.selfIp;
        mc->qr2Port = packet.selfPort;
        const int count = mc->nodeCount < 32 ? mc->nodeCount : 32;
        for (int i = 0; i < count; ++i) {
            if (mc->nodes[i].pid != static_cast<u32>(mc->profileID)) continue;
            mc->nodes[i].publicIP = packet.selfIp;
            mc->nodes[i].publicPort = packet.selfPort;
        }
    }
    wwCount = packet.count;
    switch (packet.type) {
        case WorldwidePacket::PEER: {
            wwBusy = false;
            if (!wwSearching || wwPeerPid != 0 || mc == nullptr) return;
            if (mc->state != DWC::DWC_MATCH_STATE_CL_SEARCH_HOST || CountPlayers() >= 2) return;  // not looking any more
            if (packet.pid == 0 || packet.pid == GetSavedProfileId() || packet.ip == 0 || packet.port == 0) return;
            if (packet.pid == wwAvoidPid && !IsPast(now, wwAvoidUntilMs)) return;
            wwPeerIp = packet.ip;
            wwPeerPort = packet.port;
            wwPeerLanIp = packet.lanIp;
            wwPeerLanPort = packet.lanPort;
            wwPeerSeen = false;
            wwPeerSinceMs = now;
            wwNextHelloMs = now;
            wwPeerPid = packet.pid;
            OS::Report("DJ: worldwide: the room server names pid %u at %08x:%d (%d there)\n", packet.pid, packet.ip, packet.port,
                       packet.players);
            break;
        }
        case WorldwidePacket::NONE:
            wwBusy = (packet.flags & WorldwidePacket::FLAG_BUSY) != 0;
            break;
        case WorldwidePacket::PUNCH:
            if (!wwSearching) return;
            OS::Report("DJ: worldwide: %08x:%d is coming, punching\n", packet.ip, packet.port);
            PunchTo(packet.ip, packet.port);
            if (packet.lanIp != 0) PunchTo(packet.lanIp, packet.lanPort);
            break;
        default:
            break;
    }
}

// A newcomer's HELLO. Answered by whoever looks for a worldwide room or is in one; the flags say whether it can take the newcomer now: a
// console that looks alone and isn't after somebody itself, a host of nobody, or a room's host that isn't busy with another newcomer
void Mgr::OnWorldwideHello(u32 srcIp, u16 srcPort, const ControlPacket& packet) {
    if (!wwSearching || (packet.flags & CONTROL_FLAG_WORLDWIDE) == 0) return;
    const DWC::MatchControl* mc = DWC::MatchControl::sInstance;
    if (mc == nullptr) return;
    const s32 state = mc->state;
    bool canTake;
    if (CountPlayers() < 2) {
        canTake = (state == DWC::DWC_MATCH_STATE_CL_SEARCH_HOST && wwPeerPid == 0) || state == DWC::DWC_MATCH_STATE_SV_WAITING;
    } else {
        canTake = DWC_IsServerMyself() && state == DWC::DWC_MATCH_STATE_SV_WAITING && !DWC_GetSuspendMatch();  // nor closed for a race's start
    }
    SendControl(srcIp, srcPort, ControlPacket::HELLO_ACK, mc->groupId, srcIp, srcPort,
                CONTROL_FLAG_WORLDWIDE | (canTake ? 0 : CONTROL_FLAG_CANT_TAKE));
}

// The named console's answer: the reservation goes to where it came from, as DWC's server list callback sends it (newNodeInfo, state,
// DWCi_SendResvCommand). DWC then goes on by itself: connected, or back to looking after 6 seconds without an answer or after a refusal
void Mgr::OnWorldwideHelloAck(u32 srcIp, u16 srcPort, const ControlPacket& packet) {
    DWC::MatchControl* mc = DWC::MatchControl::sInstance;
    if (!wwSearching || mc == nullptr || (packet.flags & CONTROL_FLAG_WORLDWIDE) == 0) return;
    if (wwPeerPid == 0 || packet.pid != wwPeerPid || wwPeerSeen) return;
    // only from where our HELLOs went: the address the room server named, or the home-network one it gave for a console of our own home
    // (in a first version the named console's profile id was enough, from any address: anybody could answer in its place)
    if (srcIp != wwPeerIp && (wwPeerLanIp == 0 || srcIp != wwPeerLanIp)) return;
    if (mc->state != DWC::DWC_MATCH_STATE_CL_SEARCH_HOST || CountPlayers() >= 2) return;
    if ((packet.flags & CONTROL_FLAG_CANT_TAKE) != 0) {
        DropWorldwidePeer("it can't take anybody now", 1000);
        return;
    }
    wwPeerSeen = true;
    wwPeerIp = srcIp;
    wwPeerPort = srcPort;
    wwSeenIp = packet.ipA;
    wwSeenPort = packet.portA;
    memset(&mc->newNodeInfo, 0, sizeof(mc->newNodeInfo));
    mc->newNodeInfo.pid = wwPeerPid;
    mc->newNodeInfo.publicIP = srcIp;
    mc->newNodeInfo.publicPort = srcPort;
    mc->newNodeInfo.localIP = wwPeerLanIp;
    mc->newNodeInfo.localPort = wwPeerLanPort != 0 ? wwPeerLanPort : srcPort;
    mc->newNodeInfo.aid = 0xFF;
    mc->newNodeInfo.hasPrivateAddresses = 0;  // as DirectMatch.cpp's FillHostNodeInfo
    mc->state = DWC::DWC_MATCH_STATE_CL_WAIT_RESV;
    wwLastState = DWC::DWC_MATCH_STATE_CL_WAIT_RESV;
    OS::Report("DJ: worldwide: pid %u answered from %08x:%d, asking to join (it saw us at %08x:%d)\n", wwPeerPid, srcIp, srcPort,
               packet.ipA, packet.portA);
    DWC::DWCi_SendResvCommand(wwPeerPid, 0);
}

// Where to connect to whoever answered our reservation (DirectMatch.cpp's routing hook): the console the room server named, at the
// address its HELLO_ACK came from; a console behind our own public address (another guest of our home), at its home-network address;
// anybody else at the public address the room's list has
void Mgr::WorldwideRoute(DWC::MatchControl& mc) const {
    DWC::NodeInfo& node = mc.newNodeInfo;
    if (wwPeerPid != 0 && wwPeerSeen && node.pid == wwPeerPid) {
        node.publicIP = wwPeerIp;
        node.publicPort = wwPeerPort;
    } else if (mc.qr2IP != 0 && node.publicIP == mc.qr2IP && node.localIP != 0) {
        OS::Report("DJ: worldwide: pid %u is in our home, connecting to %08x:%d\n", node.pid, node.localIP, node.localPort);
        node.publicIP = node.localIP;
        node.publicPort = node.localPort;
    }
}

// What TELL_ADDR tells that console to connect back to (DirectMatch.cpp's hooks), when it isn't our public address: the address the named
// console saw us at, or our home-network address for a console of our own home (WorldwideRoute may have put its home address in already)
bool Mgr::WorldwideTellAddress(const DWC::MatchControl& mc, u32& ip, u16& port) const {
    const DWC::NodeInfo& node = mc.newNodeInfo;
    if (wwPeerPid != 0 && wwPeerSeen && wwSeenIp != 0 && node.pid == wwPeerPid) {
        ip = wwSeenIp;
        port = wwSeenPort;
        return true;
    }
    if (node.localIP != 0 && lanIp != 0 && ((mc.qr2IP != 0 && node.publicIP == mc.qr2IP) || node.publicIP == node.localIP)) {
        ip = lanIp;
        port = localPort;
        return true;
    }
    return false;
}

// A match command (DirectTransport.cpp's SendMatchFrameDirect) for a console behind our own public address goes to its home-network
// address, which the room's list holds next to the public one (as the newcomer's own record does while it joins)
void Mgr::WorldwideHomeAddress(u32& ip, u16& port) const {
    const DWC::MatchControl* mc = DWC::MatchControl::sInstance;
    if (mc == nullptr || mc->qr2IP == 0 || ip != mc->qr2IP) return;
    const int count = mc->nodeCount < 32 ? mc->nodeCount : 32;
    for (int i = 0; i < count + 2; ++i) {
        const DWC::NodeInfo& node = i < count ? mc->nodes[i] : (i == count ? mc->newNodeInfo : mc->newClientInfo);
        if (node.publicIP != ip || node.publicPort != port || node.localIP == 0 || node.pid == static_cast<u32>(mc->profileID)) continue;
        ip = node.localIP;
        port = node.localPort;
        return;
    }
}

}  // namespace DirectJoin
}  // namespace Pulsar
