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
#include <DirectJoin/DirectSecurity.hpp>
#include <DirectJoin/Net/IOSSocket.hpp>
#include <Network/RoomKey.hpp>
#include <runtimeWrite.hpp>
#include <core/rvl/DWC/DWCCore.hpp>
#include <core/rvl/DWC/DWCMatch.hpp>
#include <core/rvl/OS/OS.hpp>
#include <include/c_string.h>

/*
Serverless transport for DWC's pre-connection match commands.

DWCi_SendMatchCommand builds one 0x14-byte frame (magic 0xbb49cc4d, version 0x5a, type,
payload size, own qr2 port/ip, own pid + payload) and hands it to one of three legs:
GT2-unreliable for already-connected peers (works serverless, untouched), a GP buddy
message, or ServerBrowserSendMessageToServerA, which asks the master server to relay it.
The last is the only leg reached offline (gpIsBuddy is false with no GP login), and its
frame is fully built by the time it's called - so the hook below just sends those exact
bytes as a raw UDP datagram to the peer's game socket instead.

On the receiving side such a datagram matches no GT2 connection, so it lands in the
socket's unrecognized-message callback; our tap parses the frame the same way
DWCi_QR2ClientMsgCallback does and feeds it to DWCi_ProcessRecvMatchCommand with the
OBSERVED source address - which the stock code then uses for its replies, keeping every
answer NAT-correct for free. The tap also serves the tiny HELLO/HELLO_ACK discovery
handshake that runs before any match command flows.
*/

namespace Pulsar {
namespace DirectJoin {

static const u32 MATCH_FRAME_MAGIC = 0xbb49cc4d;
static const u32 MATCH_CMD_VERSION = 0x5a;

// The game's GT2 socket owns the bound UDP fd; reusing it keeps our control traffic on
// the exact NAT mapping the game established.
static s32 GetRawSocketFd() {
    GT2::Socket* s = Mgr::sInstance.GetGameSocket();
    if (s == nullptr) return -1;
    return static_cast<s32>(s->socket);
}

void Mgr::SendControl(u32 ip, u16 port, u8 type, u32 groupId, u32 ipA, u16 portA, u16 flags) {
    const s32 fd = GetRawSocketFd();
    if (fd < 0) return;
    ControlPacket packet;
    memset(&packet, 0, sizeof(packet));
    packet.magic = CONTROL_MAGIC;
    packet.version = CONTROL_VERSION;
    packet.type = type;
    packet.flags = flags;
    packet.roomKey = Network::HARD_CODED_ROOM_KEY;
    packet.pid = GetSavedProfileId();
    packet.groupId = groupId;
    packet.ipA = ipA;
    packet.portA = portA;
    Net::SendToRaw(fd, ip, port, &packet, sizeof(packet));
}

// An address of the internet: not one of a home network, nor one a provider shares between its customers
static bool IsPublicAddress(u32 ip) {
    const u32 a = ip >> 24;
    if (a == 0 || a == 10 || a == 127 || a >= 224) return false;
    if ((ip & 0xFFF00000) == 0xAC100000) return false;  // 172.16.0.0/12
    if ((ip & 0xFFFF0000) == 0xC0A80000) return false;  // 192.168.0.0/16
    if ((ip & 0xFFC00000) == 0x64400000) return false;  // 100.64.0.0/10
    if ((ip & 0xFFFF0000) == 0xA9FE0000) return false;  // 169.254.0.0/16
    return true;
}

// Not in the pack this comes from, where a guest took the first HELLO_ACK from any address for the host's: whoever sent one in time was
// the room's host for that guest. The host's answer comes from where a HELLO for it went:
//  - the address the typed code stands for, or the one the room server gave for that code (its answers are only taken from the server's
//    own address, OnTraversalPacket);
//  - for a host in our own home, an address of our own network: its LAN beacon's, or any on our subnet (a router that sends a packet for
//    its own public address back inside lets the host answer from its home address; two Dolphins on one PC answer from the PC's).
// The last only while the host can be here at all (HostMayBeHome). Otherwise somebody on a shared network (a dormitory, a hotel) could
// play the host of any code typed there.
bool Mgr::IsHostAddress(u32 ip) const {
    if (ip == 0 || codeIp == 0) return false;
    if (ip == codeIp) return true;
    const u32 serverSaid = traversalHostIp;
    if (serverSaid != 0 && ip == serverSaid) return true;
    if (!HostMayBeHome()) return false;
    if (hostLanIp != 0 && ip == hostLanIp) return true;
    return lanIp != 0 && (ip & 0xFFFFFF00) == (lanIp & 0xFFFFFF00);
}

// The host can be on our own network when its code stands for our own public address, or the room server sees it there (a host whose
// router told it another address than the internet sees); when the code stands for no public address (a host that never found its own:
// such a code only works at home); or when we don't know our own public address (no internet: a home game is all there can be).
bool Mgr::HostMayBeHome() const {
    const u32 own = discoveredIp;
    if (own == 0 || !IsPublicAddress(codeIp)) return true;
    return codeIp == own || traversalHostIp == own;
}

void Mgr::OnControlPacket(u32 srcIp, u16 srcPort, const ControlPacket& packet) {
    if (packet.magic != CONTROL_MAGIC || packet.version != CONTROL_VERSION) return;
    if (packet.roomKey != Network::HARD_CODED_ROOM_KEY) return;  // wrong build, ignore

    switch (packet.type) {
        case ControlPacket::HELLO: {
            if (mode == MODE_WORLDWIDE) {  // DirectWorldwide.cpp
                OnWorldwideHello(srcIp, srcPort, packet);
                return;
            }
            if ((packet.flags & CONTROL_FLAG_WORLDWIDE) != 0) return;  // somebody looking for a worldwide room: not this friend room
            if (mode != MODE_HOST || (stage != STAGE_HOST_READY && stage != STAGE_IN_ROOM)) return;
            const DWC::MatchControl* mc = DWC::MatchControl::sInstance;
            const u32 groupId = (mc != nullptr) ? mc->groupId : 0;
            OS::Report("DJ: HELLO from %08x:%d pid=%08x\n", srcIp, srcPort, packet.pid);
            SendControl(srcIp, srcPort, ControlPacket::HELLO_ACK, groupId, srcIp, srcPort);
            break;
        }
        case ControlPacket::HELLO_ACK: {
            if (mode == MODE_WORLDWIDE) {  // DirectWorldwide.cpp
                OnWorldwideHelloAck(srcIp, srcPort, packet);
                return;
            }
            if (mode != MODE_GUEST || stage != STAGE_HELLO) return;
            if (!helloSent || !IsHostAddress(srcIp)) {  // nobody we asked: see IsHostAddress
                static u32 reported = 0;
                if (reported < 8) {
                    ++reported;
                    OS::Report("DJ: HELLO_ACK from %08x:%d ignored: the host isn't there\n", srcIp, srcPort);
                }
                return;
            }
            if (!hostSeen) {
                OS::Report("DJ: HELLO_ACK host=%08x:%d pid=%08x group=%08x us=%08x:%d\n", srcIp, srcPort, packet.pid,
                           packet.groupId, packet.ipA, packet.portA);
            }
            hostSeen = true;
            if (packet.groupId == 0) return;  // keep probing; UI shows "waiting for host"
            hostPid = packet.pid;
            hostGroupId = packet.groupId;
            hostIp = srcIp;
            hostPort = srcPort;
            
            DWC::MatchControl* mc = DWC::MatchControl::sInstance;
            publicIp = packet.ipA != 0 ? packet.ipA : discoveredIp;
            if (mc != nullptr && publicIp != 0) {
                mc->qr2IP = publicIp;
                mc->qr2Port = packet.portA != 0 ? packet.portA : localPort;
            }
            stage = STAGE_GUEST_READY;
            stageFrames = 0;
            break;
        }
        case ControlPacket::PUNCH:
            break;  // only there to open the sender's router; arriving means it worked
        default:
            break;
    }
}

// Not in the pack this comes from. Control packets are for players we have no connection to yet: only those reach the tap below. Once two
// players are connected, GT2 hands whatever comes from the other one to the game as that player's packet, and Pulsar closes the connection
// of anyone who sends a malformed one (CheckPacket, Network/PacketExpansion.cpp). The first version of the room server client had the host
// send every guest in the room one when somebody knocked (PEER_PUNCH), so each guest left the room as soon as a third player came. Never
// send one to a connected player.
// One can still arrive late (a repeated HELLO, a punch the room server asked for) or from a host with an older build: CheckPacket asks here
// first, and ignores them.
bool IsControlPacket(const void* data, u32 size) {
    return size == sizeof(ControlPacket) && reinterpret_cast<const ControlPacket*>(data)->magic == CONTROL_MAGIC;
}

// A received serverless match-command frame; parse like DWCi_QR2ClientMsgCallback
// (magic + version 0x5a, LE-swapped port/pid) and hand it to the stock processor.
static bool HandleMatchFrame(u32 srcIp, u16 srcPort, const u8* msg, int len) {
    if (len < 0x14) return false;
    if (msg[4] != MATCH_CMD_VERSION || msg[5] != 0 || msg[6] != 0 || msg[7] != 0) return true;  // ours, but wrong version
    const u8 type = msg[8];
    const u8 sizeAppended = msg[9];
    if (len != 0x14 + sizeAppended) return true;
    // Not in the pack this comes from: no more data than the game's own buffers for a match command hold (DirectSecurity.hpp).
    // Anybody can send a datagram here, and the game's code behind this never saw a longer one: its two ways in stop at 0x80
    // (one by Retro WFC's payload, the other by the hook in DirectSecurity.cpp).
    if (sizeAppended > Security::maxMatchCommandData) {
        OS::Report("DJ: dropped match cmd 0x%02x from %08x:%d (%d bytes of data)\n", type, srcIp, srcPort, sizeAppended);
        return true;
    }
    const u32 pid = static_cast<u32>(msg[16]) | static_cast<u32>(msg[17]) << 8 | static_cast<u32>(msg[18]) << 16 |
                    static_cast<u32>(msg[19]) << 24;
    // Same gate as the stock receive callbacks.
    const DWC::FriendsMatchControl* fmc = DWC::FriendsMatchControl::sInstance;
    const DWC::MatchControl* mc = DWC::MatchControl::sInstance;
    if (fmc == nullptr || mc == nullptr) return true;
    const bool accept = fmc->state == DWC::DWC_STATE_MATCHING ||
                        (fmc->state == DWC::DWC_STATE_CONNECTED &&
                         (mc->qr2MatchType == DWC::MATCH_TYPE_SC_SV || mc->qr2MatchType == DWC::MATCH_TYPE_SV_CL));
    if (!accept) {
        OS::Report("DJ: dropped match cmd 0x%02x (state %d)\n", type, fmc->state);
        return true;
    }
    u32 payload[64];  // sizeAppended is a u8, so at most 255 bytes
    memcpy(payload, msg + 0x14, sizeAppended);
    OS::Report("DJ: match cmd 0x%02x <- %08x:%d pid=%u\n", type, srcIp, srcPort, pid);
    DWC::DWCi_ProcessRecvMatchCommand(type, pid, srcIp, srcPort, payload, sizeAppended >> 2);
    return true;
}

// Chained in front of the GT2 unrecognized-message callback (the same mechanism QR2 uses
// to share the socket); steals our two packet kinds, passes everything else through.
static int UnrecognizedTap(GT2::Socket* socket, u32 ip, u16 port, u8* message, int len) {
    Mgr& self = Mgr::sInstance;

    if (len >= 4 && memcmp(message, &MATCH_FRAME_MAGIC, 4) == 0) {
        if (HandleMatchFrame(ip, port, message, len)) return 1;
    }
    if (len == static_cast<int>(sizeof(TraversalPacket))) {
        const TraversalPacket* packet = reinterpret_cast<const TraversalPacket*>(message);
        if (packet->magic == TRAVERSAL_MAGIC) {
            self.OnTraversalPacket(ip, port, *packet);
            return 1;
        }
    }
    if (len == static_cast<int>(sizeof(ControlPacket))) {
        const ControlPacket* packet = reinterpret_cast<const ControlPacket*>(message);
        if (packet->magic == CONTROL_MAGIC) {
            self.OnControlPacket(ip, port, *packet);
            return 1;
        }
    }
    if (len == static_cast<int>(sizeof(WorldwidePacket))) {
        const WorldwidePacket* packet = reinterpret_cast<const WorldwidePacket*>(message);
        if (packet->magic == WORLDWIDE_MAGIC) {
            self.OnWorldwidePacket(ip, port, *packet);  // the room server's, about worldwide rooms (DirectWorldwide.cpp)
            return 1;
        }
    }
    // Snapshot before calling so a concurrent Reset() nulling it can't cause a null call.
    Mgr::RawUnrecognizedCb cb = self.originalUnrecognizedCb;
    if (cb != nullptr) return cb(socket, ip, port, message, len);
    return 0;
}

void Mgr::InstallSocketTap() {
    if (tapInstalled) return;
    GT2::Socket* s = GetGameSocket();
    if (s == nullptr) return;
    originalUnrecognizedCb = reinterpret_cast<RawUnrecognizedCb>(s->unrecognizedMessagecb);
    s->unrecognizedMessagecb = reinterpret_cast<GT2::UnrecognizedMessageCallback>(&UnrecognizedTap);
    tapInstalled = true;
}

static bool ParseDottedIp(const char* text, u32& outIp) {
    u32 ip = 0;
    u32 octet = 0;
    u32 digits = 0;
    u32 dots = 0;
    for (const char* p = text;; ++p) {
        const char c = *p;
        if (c >= '0' && c <= '9') {
            octet = octet * 10 + (c - '0');
            if (octet > 255 || ++digits > 3) return false;
        } else if (c == '.' || c == '\0' || c == ':') {
            if (digits == 0) return false;
            ip = ip << 8 | octet;
            octet = 0;
            digits = 0;
            if (c != '.') break;
            if (++dots > 3) return false;
        } else {
            return false;
        }
    }
    outIp = ip;
    return true;
}

// --- The room server (not in the pack this comes from) ------------------------------------
// See DirectJoin.hpp's notes and DirectJoinServer/djserver.py. Every datagram goes out of the
// game socket, so the server sees, and the punches open, the public endpoint the game uses.

static bool IsDottedQuad(const char* text) {
    u32 dots = 0;
    for (const char* p = text; *p != '\0'; ++p) {
        if (*p == '.') ++dots;
        else if (*p < '0' || *p > '9') return false;
    }
    return dots == 3;
}

void Mgr::ResolveTraversalServer() {
    traversalIp = 0;
    const char* host = nullptr;
    u16 port = 0;
    if (!GetTraversalServer(host, port)) return;
    u32 ip = 0;
    if (!IsDottedQuad(host) || !ParseDottedIp(host, ip)) ip = Net::Resolve(host);
    if (ip == 0) {
        OS::Report("DJ: room server %s not found\n", host);
        return;
    }
    traversalPort = port;
    traversalIp = ip;  // last: the other threads start using the server from here
    OS::Report("DJ: room server %s = %08x:%d\n", host, ip, port);
}

TraversalStatus GetTraversalStatus() {
    const char* host = nullptr;
    u16 port = 0;
    if (!GetTraversalServer(host, port)) return TRAVERSAL_OFF;
    const Mgr& mgr = Mgr::sInstance;
    const bool isHost = mgr.mode == MODE_HOST;
    if (isHost && mgr.traversalTaken) return TRAVERSAL_CODE_IN_USE;
    if (mgr.traversalIp == 0) return TRAVERSAL_NOT_FOUND;
    const u32 lastAnswer = mgr.traversalAnswerMs;
    if (lastAnswer == 0) return TRAVERSAL_NO_ANSWER;
    const u32 nowMs = static_cast<u32>(OS::TicksToMilliseconds(OS::GetTime()));
    if (isHost && nowMs - lastAnswer > TRAVERSAL_SILENT_MS) return TRAVERSAL_NO_ANSWER;
    return TRAVERSAL_CONNECTED;
}

void Mgr::SendTraversal(u8 type) {
    const s32 fd = GetRawSocketFd();
    const u32 serverIp = traversalIp;
    if (fd < 0 || serverIp == 0) return;
    TraversalPacket packet;
    memset(&packet, 0, sizeof(packet));
    packet.magic = TRAVERSAL_MAGIC;
    packet.version = TRAVERSAL_VERSION;
    packet.type = type;
    packet.roomKey = Network::HARD_CODED_ROOM_KEY;
    packet.pid = GetSavedProfileId();
    packet.codeHi = static_cast<u32>(joinCode >> 32);
    packet.codeLo = static_cast<u32>(joinCode);
    // Not in the pack's first room server: what the server knows our room by. Our profile id was all it asked for, which every player
    // we meet can read from our packets: with it, anybody could have the server send our guests to them instead. A server from before
    // the token ignores the two fields
    if (type == TraversalPacket::REGISTER || type == TraversalPacket::UNREGISTER) {
        const u32 token = ServerToken();
        packet.tokenHi = static_cast<u16>(token >> 16);
        packet.tokenLo = static_cast<u16>(token);
    }
    // For a server on our own network (see TraversalPacket::ip). The discovery's address, and the game port as
    // the public one: UPnP mapped it so, and most routers keep the port when they don't have to change it.
    packet.ip = discoveredIp;
    packet.port = localPort;
    traversalLastSend = OS::GetTime();
    Net::SendToRaw(fd, serverIp, traversalPort, &packet, sizeof(packet));
}

static bool IsDue(u64 last, u32 intervalMs) {
    return last == 0 || OS::TicksToMilliseconds(OS::GetTime() - last) >= intervalMs;
}

// While the server says the code's room is somebody else's, we keep asking, at the keep-alive's pace: it is ours as soon as the other
// one is gone. That can be our own room of a moment ago: a game started again has a new token, and the server keeps the old one's room
// for 25 s after its last sign. (Before the token the first such answer ended it for the session; then the profile id was all the server
// asked for, so a game started again was never refused.)
void Mgr::TraversalHostTick() {
    if (mode != MODE_HOST || traversalIp == 0 || joinCode == 0) return;
    if (stage != STAGE_HOST_READY && stage != STAGE_IN_ROOM) return;
    const bool answered = traversalRegistered || traversalTaken;
    if (!IsDue(traversalLastSend, answered ? TRAVERSAL_KEEPALIVE_MS : TRAVERSAL_RETRY_MS)) return;
    SendTraversal(TraversalPacket::REGISTER);
}

// Until the host answers: each LOOKUP also has the server ask the host to punch toward us again,
// in case that request or the host's punch was lost
void Mgr::TraversalGuestTick() {
    if (mode != MODE_GUEST || stage != STAGE_HELLO || hostSeen || traversalIp == 0 || joinCode == 0) return;
    if (!IsDue(traversalLastSend, TRAVERSAL_RETRY_MS)) return;
    SendTraversal(TraversalPacket::LOOKUP);
}

void Mgr::PunchTo(u32 ip, u16 port) {
    if (ip == 0 || port == 0) return;
    SendControl(ip, port, ControlPacket::PUNCH);
    SendControl(ip, port, ControlPacket::PUNCH);  // one more against a lost datagram
}

void Mgr::OnTraversalPacket(u32 srcIp, u16 srcPort, const TraversalPacket& packet) {
    if (traversalIp == 0 || srcIp != traversalIp || srcPort != traversalPort) return;  // only our server
    if (packet.version != TRAVERSAL_VERSION || packet.roomKey != Network::HARD_CODED_ROOM_KEY) return;
    const u64 code = static_cast<u64>(packet.codeHi) << 32 | packet.codeLo;
    if (code != joinCode) return;  // about an earlier session's code
    const u32 nowMs = static_cast<u32>(OS::TicksToMilliseconds(OS::GetTime()));
    traversalAnswerMs = nowMs != 0 ? nowMs : 1;  // for GetTraversalStatus: any answer means it's there
    switch (packet.type) {
        case TraversalPacket::REGISTER_ACK:
            if (mode != MODE_HOST) return;
            if (!traversalRegistered) {
                OS::Report("DJ: room server has the room (guests are told %08x:%d)\n", packet.ip, packet.port);
            }
            traversalRegistered = true;
            traversalTaken = false;
            break;
        case TraversalPacket::REGISTER_TAKEN:
            if (mode != MODE_HOST) return;
            if (!traversalTaken) OS::Report("DJ: room server: the code's room is somebody else's right now, asking again every 10 s\n");
            traversalTaken = true;
            traversalRegistered = false;
            break;
        case TraversalPacket::PUNCH_REQUEST:
            if (mode != MODE_HOST || (stage != STAGE_HOST_READY && stage != STAGE_IN_ROOM)) return;
            OS::Report("DJ: room server: %08x:%d wants in, punching\n", packet.ip, packet.port);
            PunchTo(packet.ip, packet.port);
            break;
        case TraversalPacket::LOOKUP_ACK:
            if (mode != MODE_GUEST || stage != STAGE_HELLO) return;
            if (traversalHostIp == 0) OS::Report("DJ: room server: host at %08x:%d\n", packet.ip, packet.port);
            traversalHostPort = packet.port;
            traversalHostIp = packet.ip;  // last: Update reads the pair from the menu thread
            break;
        case TraversalPacket::LOOKUP_FAIL:
            if (mode != MODE_GUEST) return;
            OS::Report("DJ: room server doesn't have the room (yet)\n");
            break;
        default:
            break;
    }
}

// --- Hook 1: the ServerBrowser relay leg inside DWCi_SendMatchCommand -------------------
// (sb, "a.b.c.d", port, frame, frameLen). The frame is complete; just deliver it directly.
static int SendMatchFrameDirect(void* sb, const char* addressString, int port, const void* data, int len) {
    if (Mgr::IsActive()) {
        u32 ip = 0;
        const s32 fd = GetRawSocketFd();
        if (fd >= 0 && ParseDottedIp(addressString, ip)) {
            if (Mgr::IsWorldwide()) {  // a console of our own home is reached at its home-network address (DirectWorldwide.cpp)
                u16 homePort = static_cast<u16>(port);
                Mgr::sInstance.WorldwideHomeAddress(ip, homePort);
                port = homePort;
            }
            OS::Report("DJ: match cmd -> %08x:%d (%d bytes)\n", ip, port, len);
            Net::SendToRaw(fd, ip, static_cast<u16>(port), data, static_cast<u32>(len));
            // Not in the pack this comes from: a joining player's commands go out twice, against a lost datagram. Nobody sends the
            // host's RESV_OK again, for one: the join then stalled for 20 seconds. The second copy is ignored. Between two guests
            // (inMeshMaking) it would be answered with "busy", and they try again by themselves.
            const u8 type = static_cast<const u8*>(data)[8];
            const DWC::MatchControl* mc = DWC::MatchControl::sInstance;
            if (type <= DWC::MATCH_COMMAND_TELL_ADDR && mc != nullptr && mc->inMeshMaking == 0) {
                Net::SendToRaw(fd, ip, static_cast<u16>(port), data, static_cast<u32>(len));
            }
        } else {
            OS::Report("DJ: match cmd send failed (%s)\n", addressString);
        }
        return 0;
    }
    return DWC::ServerBrowserSendMessageToServerA(sb, addressString, port, data, len);
}
kmCall(0x800dc19c, SendMatchFrameDirect);

// The ServerBrowser master-server query inside DWCi_SBUpdateAsync (callsite 0x800db908) is
// suppressed for Direct-Join in UI/PlayerCount.cpp's hook_ServerBrowserLimitUpdateA, which
// already owns that callsite.

// --- Hook 2: ServerBrowserClear inside DWCi_SBUpdateAsync -------------------------------
// With no login there was no GameSpy availability check, so ServerBrowserNewA returns null
// and MatchControl.serverBrowser stays null; DWCi_SBUpdateAsync's unguarded
// ServerBrowserClear(serverBrowser) then crashes (confirmed on Dolphin: DSI at DAR 0xC8
// from LR 0x800db8e8). Every other callsite of it is null-guarded by stock code.
extern "C" void ServerBrowserClear(void* sb);  // 8011e3fc

static void GateServerBrowserClear(void* sb) {
    if (Mgr::IsActive()) return;  // serverless: sb is null and the update itself is suppressed
    if (sb != nullptr) ServerBrowserClear(sb);
}
kmCall(0x800db8e4, GateServerBrowserClear);

// --- Hook 2b: the GT2 error handler inside DWCi_GT2Startup ------------------------------
// A failed bind (the fixed host port already in use, e.g. a second Dolphin instance) makes
// gt2CreateSocket return GT2_RESULT_NETWORKERROR, and the stock handler answers that with
// DWCi_StopLogin -> DWCi_SetError(6, -67010). That error latches, and DWCi_MatchProcess
// starts with `if (DWCi_IsError()) return;` - so the port-variant retry in
// DirectLogin.cpp::BringUpDwcOffline would be retrying into a permanently dead DWC.
// Serverless we just report the failure code so DWCi_GT2Startup returns it, leaving
// FriendsMatchControl.gt2Socket null for the retry to notice, with no error latched.
static int GateGT2StartupError(int gt2Result) {
    if (Mgr::IsActive()) {
        if (gt2Result != 0) OS::Report("DJ: GT2 socket bring-up failed (%d)\n", gt2Result);
        return gt2Result;
    }
    return DWC::DWCi_HandleGT2Error(gt2Result);
}
kmCall(0x800d28a8, GateGT2StartupError);

// --- Hook 3: the port pick inside DWCi_GT2Startup ---------------------------------------
// Stock binds 0xC000 + rand(0x4000). A hosting Direct-Join player gets the fixed
// HOST_PORT_BASE + variant instead, so the join code can predict the port.
static u32 FixedHostPortRand(u32 range) {
    const Mgr& mgr = Mgr::sInstance;
    if (Mgr::IsHost()) return static_cast<u32>(HOST_PORT_BASE + mgr.portVariant) - 0xC000;
    return DWC::DWCi_GetMathRand32(range);
}
kmCall(0x800d284c, FixedHostPortRand);

}  // namespace DirectJoin
}  // namespace Pulsar