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
 
#include <DirectJoin/DirectJoin.hpp>
#include <DirectJoin/Net/IOSSocket.hpp>
#include <runtimeWrite.hpp>
#include <MarioKartWii/RKNet/RKNetController.hpp>
#include <core/rvl/DWC/DWCCore.hpp>
#include <core/rvl/DWC/DWCMatch.hpp>
#include <core/rvl/OS/OS.hpp>
#include <include/c_string.h>

/*
Serverless room formation. The stock friend-room flow is:

 HOST : mainNetworkLoop sees ROOMTYPE_FROOM_HOST -> DWC_SetupGameServer -> SB self-lookup
        (learn own public endpoint from the master) -> SBCallback inserts self into
        nodes[0] + DWCi_StartMatch -> SV_WAITING, room joinable.
 GUEST: mainNetworkLoop sees ROOMTYPE_FROOM_NONHOST -> DWC_ConnectToGameServerAsync, whose
        friend-specified path needs a live GP buddy list. The group-id path
        (DWC_ConnectToGameServerFromGroupID, used for joining friends' worldwides) instead
        does: SB self-lookup -> insert self + StartMatch -> SB group search -> newNodeInfo =
        host + DWCi_ConnectToGameServerAsync(hostPid) -> SendResvCommand straight at the
        host's public endpoint.

Only the ServerBrowser lookups involve a server, and everything they produce we already
know: our own endpoint from UPnP/STUN (host) or the HELLO_ACK (guest), and the host's
endpoint from the join code / HELLO_ACK. So these wrappers run the stock entry points
(with the SB query suppressed in DirectTransport.cpp) and then perform the callbacks'
writes themselves. Both run on the RKNet network thread, same as the real SB callbacks.
*/

namespace Pulsar {
namespace DirectJoin {

// What DWCi_SBCallback does when the self-lookup finds us: put our own NodeInfo at the
// front of the node list (the game learns its own public endpoint this way). advanceMatch
// runs DWCi_StartMatch (host -> SV_WAITING); the guest keeps state at CL_WAIT_RESV and
// drives the reservation itself.
void Mgr::CompleteSelfLookup(bool isHost, bool advanceMatch) {
    DWC::MatchControl* mc = DWC::MatchControl::sInstance;
    if (mc == nullptr) return;

    DWC::NodeInfo self;
    memset(&self, 0, sizeof(self));
    self.pid = mc->profileID;
    self.publicIP = mc->qr2IP;
    self.publicPort = mc->qr2Port;
    self.localIP = lanIp;  // cached at bring-up; this runs on the RKNet thread
    self.localPort = localPort;
    self.aid = isHost ? 0 : 0xFF;  // host: first free aid (list is empty); guest: unassigned
    // Deliberately 0, and it is load-bearing. The peer's DWCi_NNStartupAsync route
    // selection branches on the hasPrivateAddresses it receives in our RESV_OK/RESERVATION:
    // nonzero takes the "same NAT?" branch, which reads ServerBrowserGetMyPublicIPAddr -
    // a plain load off the ServerBrowser, which is null serverless (DSI at DAR 0x6f0).
    // Zero takes the "not behind NAT" branch, which connects straight to the advertised
    // public endpoint - which for Direct-Join is the address the HELLO/HELLO_ACK exchange
    // already proved reachable AND hole-punched. That is the path we want either way.
    self.hasPrivateAddresses = 0;
    self.connectionUserData = mc->userData;

    // A second hosting attempt in one session must not insert a duplicate: aid 0 would
    // collide and DWC_GetAidBitmap would fold both nodes into bit 0.
    for (int i = 0; i < mc->nodeCount; ++i) {
        if (mc->nodes[i].pid == self.pid) {
            OS::Report("DJ: self already at node %d, replacing\n", i);
            mc->nodes[i] = self;
            mc->nodes[i].aid = isHost ? mc->nodes[i].aid : 0xFF;
            mc->sbUpdateRequestTime = 0;
            if (advanceMatch) DWC::DWCi_StartMatch();
            return;
        }
    }
    if (mc->nodeCount < 32) {
        for (int i = mc->nodeCount; i > 0; --i) mc->nodes[i] = mc->nodes[i - 1];
        mc->nodes[0] = self;
        ++mc->nodeCount;
    } else {
        // Not recoverable: SendResvCommand walks the list for our own pid and dereferences
        // whatever the search left behind if we aren't in it.
        OS::Report("DJ: node list full (%d), cannot insert self\n", mc->nodeCount);
        return;
    }
    mc->sbUpdateRequestTime = 0;  // clear the suppressed SB update's 30s timeout
    if (advanceMatch) DWC::DWCi_StartMatch();  // SERVER branch returns before any SB update
    OS::Report("DJ: self-lookup done (%s, %08x:%d)\n", isHost ? "host" : "guest", self.publicIP, self.publicPort);
}

// --- Host: called from the shared DWC_SetupGameServer callsite wrapper -------------------
// (Network/Matchmaking.cpp already owns those callsites for the infinite-matchmaking
// patch, so we can't add a second kmCall there; it calls this after the stock setup runs.)
void OnHostRoomSetup(bool setupSucceeded) {
    Mgr& mgr = Mgr::sInstance;
    if (!Mgr::IsHost() || mgr.stage == STAGE_IN_ROOM) return;
    if (!setupSucceeded) {
        // DWC_SetupGameServer bails ("But ignored.") unless DWCi_IsError() is clear and DWC
        // is in DWC_STATE_ONLINE. mainNetworkLoop still advances connectionState and leaves
        // roomType at FROOM_HOST, so the FriendRoomWaiting retry can never re-trigger it -
        // put DWC back in the state it wants so the next loop iteration succeeds.
        DWC::FriendsMatchControl* fmc = DWC::FriendsMatchControl::sInstance;
        OS::Report("DJ: DWC_SetupGameServer refused (dwcState=%d)\n", fmc != nullptr ? fmc->state : -1);
        if (fmc != nullptr) fmc->state = DWC::DWC_STATE_ONLINE;
        RKNet::Controller* controller = RKNet::Controller::sInstance;
        if (controller != nullptr) controller->roomType = RKNet::ROOMTYPE_NONE;  // let the page retry
        return;
    }
    mgr.CompleteSelfLookup(true, true);  // insert self + StartMatch -> SV_WAITING, room open
    mgr.stage = STAGE_IN_ROOM;
    const DWC::MatchControl* mc = DWC::MatchControl::sInstance;
    OS::Report("DJ: room open, group=%08x\n", mc != nullptr ? mc->groupId : 0);
}

// --- Hook: the null-ServerBrowser bail inside DWCi_ConnectToGameServerFromGroupId -------
// With no GameSpy login ServerBrowserNewA returns null, and the stock code answers that
// with `if (sb == NULL && DWCi_HandleSBError(5) != 0) return 0;`. DWCi_HandleSBError ends
// by calling MatchControl.matchedCallback - which this function has not assigned yet at
// that point (DWCi_SetMatchCommonParam runs in the other branch), so the call lands on
// address 0. Confirmed on Dolphin: ISI, SRR0 = 0, R12 = 0, from the bctrl at 0x800e2b74.
//
// Returning 0 makes the bail fall through and run the rest of the function with a null
// ServerBrowser - exactly the state DWC_SetupGameServer already leaves the host in. The
// two ServerBrowser calls that follow are both already neutralised: DWCi_QR2Startup by
// UI/PlayerCount.cpp's hook_QR2Startup (0x800d62c0) and DWCi_SBUpdateAsync's
// ServerBrowserClear / ServerBrowserLimitUpdateA by DirectTransport.cpp's
// GateServerBrowserClear and hook_ServerBrowserLimitUpdateA, which reports success - so
// the second DWCi_HandleSBError at the tail sees 0 and the function returns 1.
static int SkipNullServerBrowserBail(int sbError) {
    if (Mgr::IsActive()) {
        OS::Report("DJ: ignoring SB error %d (serverless, no ServerBrowser)\n", sbError);
        return 0;
    }
    return DWC::DWCi_HandleSBError(sbError);
}
kmCall(0x800d6224, SkipNullServerBrowserBail);

// What the ServerBrowser group-search callback would have written: the host's record,
// addressed at the endpoint its HELLO_ACK came from. hasPrivateAddresses stays 0 for the
// same reason it does in CompleteSelfLookup - it selects the direct route on both sides.
static void FillHostNodeInfo(DWC::MatchControl& mc) {
    const Mgr& mgr = Mgr::sInstance;
    memset(&mc.newNodeInfo, 0, sizeof(mc.newNodeInfo));
    mc.newNodeInfo.pid = mgr.hostPid;
    mc.newNodeInfo.publicIP = mgr.hostIp;
    mc.newNodeInfo.publicPort = mgr.hostPort;
    mc.newNodeInfo.localIP = mgr.hostLanIp;
    mc.newNodeInfo.localPort = mgr.hostLanPort != 0 ? mgr.hostLanPort : mgr.hostPort;
    mc.newNodeInfo.aid = 0xFF;
    mc.newNodeInfo.hasPrivateAddresses = 0;
}

// --- Guest: the DWC_ConnectToGameServerAsync callsite in mainNetworkLoop ----------------
static BOOL GuestConnectToRoom(u32 friendIdx, void* matchedCb, void* matchedParam, void* newClientCb, void* newClientParam,
                               void* attemptCb, void* userData, void* attemptParam) {
    Mgr& mgr = Mgr::sInstance;
    if (!Mgr::IsGuest()) {
        return DWC::DWC_ConnectToGameServerAsync(friendIdx, matchedCb, matchedParam, newClientCb, newClientParam, attemptCb,
                                                 userData, attemptParam);
    }
    // Ensure DWC is in the ONLINE precondition FromGroupID checks (bring-up sets this, but
    // mainNetworkLoop runs in between).
    DWC::FriendsMatchControl* fmc = DWC::FriendsMatchControl::sInstance;
    if (fmc != nullptr) fmc->state = DWC::DWC_STATE_ONLINE;

    // The group id only needs to be nonzero: FromGroupID sets connectGroupId=1 and moves DWC
    // to DWC_STATE_MATCHING + match state CL_WAIT_RESV + matchType GUEST, wiring the RKNet
    // callbacks. The ServerBrowser group search it seeds is suppressed (we already know the
    // host from the code + HELLO_ACK).
    const u32 groupId = mgr.hostGroupId != 0 ? mgr.hostGroupId : mgr.hostPid + 100000000;
    const BOOL ret = DWC::DWC_ConnectToGameServerFromGroupID(groupId, matchedCb, matchedParam, newClientCb, newClientParam,
                                                             attemptCb, userData, attemptParam);
    if (ret == 0) return 0;

    DWC::MatchControl* mc = DWC::MatchControl::sInstance;
    if (mc == nullptr) return 0;

    // Emulate the ServerBrowser callbacks: learn our own endpoint (self -> nodes[0]) and
    // point newNodeInfo at the host, using the endpoint the HELLO_ACK proved reachable.
    mgr.CompleteSelfLookup(false, false);  // insert self only; state stays CL_WAIT_RESV
    FillHostNodeInfo(*mc);

    // Send the RESERVATION straight to the host, from the same state the stock SB callback
    // sends it in (CL_WAIT_RESV - the RESV_OK/RESV_DENY handling expects it, and the match
    // process retries the command from that state if the first datagram is lost).
    mc->state = DWC::DWC_MATCH_STATE_CL_WAIT_RESV;
    OS::Report("DJ: reserving with pid=%u at %08x:%d\n", mgr.hostPid, mgr.hostIp, mgr.hostPort);
    DWC::DWCi_SendResvCommand(mgr.hostPid, 0);
    mgr.stage = STAGE_IN_ROOM;
    return ret;
}
kmCall(0x806577e4, GuestConnectToRoom);

// --- Guest: reservation retry ------------------------------------------------------------
// DWCi_SendResvCommand arms a 6 s, single-datagram timeout. On expiry, DWCi_MatchProcess's
// CL_WAIT_RESV case calls DWCi_RetryReserving, which for a group-id guest (connectGroupId
// is 1 after FromGroupID) wipes newNodeInfo, moves to CL_SEARCH_GROUPID_HOST and kicks off a
// ServerBrowser group search. Serverless that search never completes AND its retry counter
// is only advanced by the SB callback, so the guest parks in that state silently forever.
// We already know the host, so just re-send the reservation and stay in CL_WAIT_RESV; the
// stock scResvRetryCount still bounds this at 6 attempts before the normal failure path.
static BOOL RetryReservingDirect(u32 profileId) {
    if (!Mgr::IsGuest()) return DWC::DWCi_RetryReserving(profileId);
    Mgr& mgr = Mgr::sInstance;
    DWC::MatchControl* mc = DWC::MatchControl::sInstance;
    if (mc == nullptr) return 0;
    OS::Report("DJ: reservation timed out, resending to pid=%u at %08x:%d\n", mgr.hostPid, mgr.hostIp, mgr.hostPort);
    FillHostNodeInfo(*mc);
    mc->state = DWC::DWC_MATCH_STATE_CL_WAIT_RESV;
    DWC::DWCi_SendResvCommand(mgr.hostPid, 0);
    return 1;
}
kmCall(0x800d66ac, RetryReservingDirect);

// --- Guest: route selection inside DWCi_NNStartupAsync ------------------------------------
// Reached from the RESV_OK handler. With hasPrivateAddresses 0 (see CompleteSelfLookup) the
// stock code tests whether WE are behind NAT by looking at SOGetHostID(), and only takes the
// direct "connect to the advertised public endpoint" path when that address is public. For
// Direct-Join the advertised endpoint is already the one the HELLO exchange proved reachable
// and hole-punched, so report a non-private address to force that path - the alternative is
// GameSpy NAT negotiation, which needs the master and natneg servers we do not have.
//
// This hook also runs at exactly the right moment to re-point newNodeInfo: RESV_OK overwrote
// it with the host's ADVERTISED endpoint (its STUN result), which is wrong whenever the two
// peers share a NAT. The proven endpoint is the HELLO_ACK's source address.
//
// Not in the pack this comes from: only when it is the host that answered. In rooms of 3+ the guests reserve
// with each other the same way (mesh making, DWCi_MatchProcess's CL_WAITING case), and that pack pointed those
// at the host too, so two guests never got a connection of their own. Another guest's advertised endpoint is
// where the host sees it, and where the reservation it just answered went: right as it is.
kmRuntimeUse(0x801ede88);  // SOGetHostID
static u32 NNSelfAddressForRouting() {
    typedef u32 (*SOGetHostIDFn)(void);
    const SOGetHostIDFn soGetHostID = reinterpret_cast<SOGetHostIDFn>(kmRuntimeAddr(0x801ede88));
    if (Mgr::IsWorldwide()) {  // a worldwide room: whoever answered our reservation, host or guest (DirectWorldwide.cpp)
        DWC::MatchControl* wwMc = DWC::MatchControl::sInstance;
        if (wwMc != nullptr) Mgr::sInstance.WorldwideRoute(*wwMc);
        return 0x01010101;
    }
    if (!Mgr::IsGuest()) return soGetHostID();
    Mgr& mgr = Mgr::sInstance;
    DWC::MatchControl* mc = DWC::MatchControl::sInstance;
    if (mc != nullptr && mc->newNodeInfo.pid != mgr.hostPid) {
        OS::Report("DJ: routing to another guest %08x:%d pid=%u\n", mc->newNodeInfo.publicIP, mc->newNodeInfo.publicPort,
                   mc->newNodeInfo.pid);
    } else if (mc != nullptr && mgr.hostIp != 0) {
        OS::Report("DJ: routing to host %08x:%d (RESV_OK advertised %08x:%d)\n", mgr.hostIp, mgr.hostPort,
                   mc->newNodeInfo.publicIP, mc->newNodeInfo.publicPort);
        mc->newNodeInfo.publicIP = mgr.hostIp;
        mc->newNodeInfo.publicPort = mgr.hostPort;
    }
    return 0x01010101;  // any address outside 10/8, 172.16/12 and 192.168/16
}
kmCall(0x800dba5c, NNSelfAddressForRouting);

// --- Guest: another guest doesn't answer (not in the pack this comes from) ---------------
// DWC stops trying to connect two guests after 5 failed retries (NodeInfo::nnTryCount), but doesn't count a
// reservation nobody answers: its servers always deliver one. Here two guests may have no way to each other
// (one on the host's own network, a strict router), and would try for the whole session, busy 6 seconds of
// every 9 and deaf to the room's changes meanwhile. So these count too. The host goes on relaying between them.
static BOOL StopMeshMakingUnanswered() {
    DWC::MatchControl* mc = DWC::MatchControl::sInstance;
    if ((Mgr::IsGuest() || Mgr::IsWorldwide()) && mc != nullptr && mc->inMeshMaking != 0) {  // only a guest tries other guests
        const int count = mc->nodeCount < 32 ? mc->nodeCount : 32;
        for (int i = 0; i < count; ++i) {
            DWC::NodeInfo& node = mc->nodes[i];
            if (node.pid != mc->newNodeInfo.pid) continue;
            ++node.nnTryCount;
            OS::Report("DJ: no answer from guest %08x:%d pid=%u (%d)\n", node.publicIP, node.publicPort, node.pid, node.nnTryCount);
            break;
        }
    }
    return DWC::DWCi_StopMeshMaking();
}
kmCall(0x800d66b4, StopMeshMakingUnanswered);

// --- Guest: a newcomer is announced while we are busy (not in the pack this comes from) ---
// When somebody joins, the host sends everybody a SYN, and closes whoever doesn't answer it within 7 seconds (5 per
// member in the game: Race/WiiLinkCodes.cpp). DWC only answers while it waits (CL_WAITING): not while it tries to
// connect to another guest, nor while a cancelled join isn't confirmed yet. The command that ends those first (NEW_PID_AID) is a plain datagram: when it
// got lost, a newcomer cost this guest its place. The SYN is sent until it arrives, so it ends them as well here.
static void ProcessSynWhileBusy(u8 aid, u32 type, void* data) {
    DWC::MatchControl* mc = DWC::MatchControl::sInstance;
    // a worldwide room's guest as well (hostState 2 is its host)
    const bool isGuest = Mgr::IsGuest() || (Mgr::IsWorldwide() && mc != nullptr && mc->hostState != 2);
    if (isGuest && type == 1 && mc != nullptr && mc->state != DWC::DWC_MATCH_STATE_CL_WAITING) {
        const DWC::MatchState state = mc->state;
        if (DWC::DWCi_StopMeshMaking() == 1 || state == DWC::DWC_MATCH_STATE_CL_CANCEL_SYN) {
            OS::Report("DJ: newcomer announced while busy (state %d)\n", state);
            mc->state = DWC::DWC_MATCH_STATE_CL_WAITING;
        }
    }
    DWC::DWCi_ProcessMatchSynPacket(aid, type, data);
}
kmCall(0x800e918c, ProcessSynWhileBusy);

// --- Guest: locking the room for a race while busy (not in the pack this comes from) ------
// When a race starts, RKNet's main loop asks DWC to suspend matching until it is so for everybody, and the room waits
// for that (and the other way round after the race). A guest's request is one message to the host, but DWC only sends
// it while it waits (CL_WAITING). Here guests can be busy connecting to each other for a minute after a newcomer:
// nobody could start until they were done. It doesn't matter for the request, so send it in between all the same.
static BOOL RequestSuspendMatchWhileBusy(BOOL suspend) {
    DWC::MatchControl* mc = DWC::MatchControl::sInstance;
    if (!(Mgr::IsGuest() || Mgr::IsWorldwide()) || mc == nullptr || mc->inMeshMaking == 0) return DWC::DWC_RequestSuspendMatchAsync(suspend);
    const DWC::MatchState state = mc->state;
    mc->state = DWC::DWC_MATCH_STATE_CL_WAITING;
    const BOOL ret = DWC::DWC_RequestSuspendMatchAsync(suspend);
    mc->state = state;
    return ret;
}
kmCall(0x80657960, RequestSuspendMatchWhileBusy);  // suspend
kmCall(0x80657980, RequestSuspendMatchWhileBusy);  // resume

// --- Guest: the TELL_ADDR payload --------------------------------------------------------
// TELL_ADDR tells the host where to gt2Connect back to us, and stock fills it with
// SOGetHostID() + gt2GetLocalPort() - our LAN address. That is right on one subnet and wrong
// across a NAT. MatchControl.qr2IP/qr2Port hold the endpoint the host observed our HELLO
// from, which is correct in both cases (and identical to the stock values on a LAN).
static u32 TellAddrSelfIp() {
    typedef u32 (*SOGetHostIDFn)(void);
    const SOGetHostIDFn soGetHostID = reinterpret_cast<SOGetHostIDFn>(kmRuntimeAddr(0x801ede88));
    const DWC::MatchControl* mc = DWC::MatchControl::sInstance;
    if (Mgr::IsWorldwide() && mc != nullptr) {  // DirectWorldwide.cpp: the address that console can reach, if not the public one
        u32 ip = 0;
        u16 port = 0;
        if (Mgr::sInstance.WorldwideTellAddress(*mc, ip, port)) return ip;
    }
    if (Mgr::IsActive() && mc != nullptr && mc->qr2IP != 0) return mc->qr2IP;
    return soGetHostID();
}
kmCall(0x800dbb38, TellAddrSelfIp);

kmRuntimeUse(0x8010acd4);  // gt2GetLocalPort
static u32 TellAddrSelfPort(void* socket) {
    typedef u32 (*Gt2GetLocalPortFn)(void*);
    const Gt2GetLocalPortFn gt2GetLocalPort = reinterpret_cast<Gt2GetLocalPortFn>(kmRuntimeAddr(0x8010acd4));
    const DWC::MatchControl* mc = DWC::MatchControl::sInstance;
    if (Mgr::IsWorldwide() && mc != nullptr) {
        u32 ip = 0;
        u16 port = 0;
        if (Mgr::sInstance.WorldwideTellAddress(*mc, ip, port)) return port;
    }
    if (Mgr::IsActive() && mc != nullptr && mc->qr2Port != 0) return mc->qr2Port;
    return gt2GetLocalPort(socket);
}
kmCall(0x800dbb4c, TellAddrSelfPort);

}  // namespace DirectJoin
}  // namespace Pulsar
