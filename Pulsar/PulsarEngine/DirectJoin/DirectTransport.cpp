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
#include <DirectJoin/Net/TableReporter.hpp>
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

void Mgr::SendControl(u32 ip, u16 port, u8 type, u32 groupId, u32 ipA, u16 portA) {
    const s32 fd = GetRawSocketFd();
    if (fd < 0) return;
    ControlPacket packet;
    memset(&packet, 0, sizeof(packet));
    packet.magic = CONTROL_MAGIC;
    packet.version = CONTROL_VERSION;
    packet.type = type;
    packet.roomKey = Network::HARD_CODED_ROOM_KEY;
    packet.pid = GetSavedProfileId();
    packet.groupId = groupId;
    packet.ipA = ipA;
    packet.portA = portA;
    Net::SendToRaw(fd, ip, port, &packet, sizeof(packet));
}

void Mgr::OnControlPacket(u32 srcIp, u16 srcPort, const ControlPacket& packet) {
    if (packet.magic != CONTROL_MAGIC || packet.version != CONTROL_VERSION) return;
    if (packet.roomKey != Network::HARD_CODED_ROOM_KEY) return;  // wrong build, ignore

    switch (packet.type) {
        case ControlPacket::HELLO: {
            if (mode != MODE_HOST || (stage != STAGE_HOST_READY && stage != STAGE_IN_ROOM)) return;
            const DWC::MatchControl* mc = DWC::MatchControl::sInstance;
            const u32 groupId = (mc != nullptr) ? mc->groupId : 0;
            OS::Report("DJ: HELLO from %08x:%d pid=%08x\n", srcIp, srcPort, packet.pid);
            SendControl(srcIp, srcPort, ControlPacket::HELLO_ACK, groupId, srcIp, srcPort);
            if (stage == STAGE_IN_ROOM) TellRoomAboutNewcomer(srcIp, srcPort);
            break;
        }
        case ControlPacket::HELLO_ACK: {
            if (mode != MODE_GUEST || stage != STAGE_HELLO) return;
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
        case ControlPacket::KEEP_ALIVE: {
            // Harmless packet received. Its arrival alone refreshes the local router's 
            // inbound NAT tracking state. We can optionally log or just silently absorb it.
            // Ensure we only accept them once room session is active:
            if (stage != STAGE_IN_ROOM) return;
            break;
        }
        case ControlPacket::PUNCH:
            break;  // only there to open the sender's router; arriving means it worked
        case ControlPacket::PEER_PUNCH: {
            // From our host only: a newcomer is about to connect to everybody in the room, so open our router
            // for it (its own packets open its router for us)
            if (mode != MODE_GUEST || srcIp != hostIp || srcPort != hostPort) return;
            if (stage != STAGE_GUEST_READY && stage != STAGE_IN_ROOM) return;
            OS::Report("DJ: punching toward newcomer %08x:%d\n", packet.ipA, packet.portA);
            PunchTo(packet.ipA, packet.portA);
            break;
        }
        default:
            break;
    }
}

// A received serverless match-command frame; parse like DWCi_QR2ClientMsgCallback
// (magic + version 0x5a, LE-swapped port/pid) and hand it to the stock processor.
static bool HandleMatchFrame(u32 srcIp, u16 srcPort, const u8* msg, int len) {
    if (len < 0x14) return false;
    if (msg[4] != MATCH_CMD_VERSION || msg[5] != 0 || msg[6] != 0 || msg[7] != 0) return true;  // ours, but wrong version
    const u8 type = msg[8];
    const u8 sizeAppended = msg[9];
    if (len != 0x14 + sizeAppended) return true;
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

    if (Net::HandleTableBotPacket(static_cast<s32>(socket->socket), message, len, ip, port, Network::HARD_CODED_ROOM_KEY)) {
        return 1;
    }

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

void Mgr::TraversalHostTick() {
    if (mode != MODE_HOST || traversalIp == 0 || traversalTaken || joinCode == 0) return;
    if (stage != STAGE_HOST_READY && stage != STAGE_IN_ROOM) return;
    if (!IsDue(traversalLastSend, traversalRegistered ? TRAVERSAL_KEEPALIVE_MS : TRAVERSAL_RETRY_MS)) return;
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

// A newcomer's HELLO (network thread). Stock DWC has every member connect to every other one: the
// newcomer connects to the guests already in the room, whose routers would drop that without the
// GameSpy NAT negotiation Direct Join has no server for. So they punch toward it first.
void Mgr::TellRoomAboutNewcomer(u32 ip, u16 port) {
    const u64 now = OS::GetTime();
    if (ip == lastNewcomerIp && port == lastNewcomerPort && OS::TicksToMilliseconds(now - lastNewcomerTime) < 1000) {
        return;  // its HELLOs come 3 times a second
    }
    lastNewcomerIp = ip;
    lastNewcomerPort = port;
    lastNewcomerTime = now;
    const DWC::MatchControl* mc = DWC::MatchControl::sInstance;
    if (mc == nullptr) return;
    const u32 self = static_cast<u32>(mc->profileID);
    const s32 count = mc->nodeCount < 32 ? mc->nodeCount : 32;
    for (s32 i = 0; i < count; ++i) {
        const DWC::NodeInfo& node = mc->nodes[i];
        if (node.pid == self || node.publicIP == 0 || node.publicPort == 0) continue;
        if (node.publicIP == ip && node.publicPort == port) continue;  // the newcomer itself
        SendControl(node.publicIP, node.publicPort, ControlPacket::PEER_PUNCH, 0, ip, port);
    }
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
            break;
        case TraversalPacket::REGISTER_TAKEN:
            if (mode != MODE_HOST) return;
            OS::Report("DJ: room server: the code is another host's (pid %08x), going without it\n", packet.pid);
            traversalTaken = true;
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
            OS::Report("DJ: match cmd -> %s:%d (%d bytes)\n", addressString, port, len);
            Net::SendToRaw(fd, ip, static_cast<u16>(port), data, static_cast<u32>(len));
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