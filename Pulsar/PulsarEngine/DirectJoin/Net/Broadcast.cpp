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
 
#include <kamek.hpp>
#include <core/rvl/ipc/ipc.hpp>
#include <core/rvl/OS/OS.hpp>
#include <DirectJoin/Net/IOSSocket.hpp>
#include <DirectJoin/Net/Broadcast.hpp>

namespace Pulsar {
namespace DirectJoin {
namespace Net {

enum {
    BEACON_INTERVAL_MS = 1000,  // one broadcast per second is plenty for discovery
    INADDR_BROADCAST = 0xFFFFFFFF
};

// setsockopt path (libogc network_wii.c layout). We reuse the existing IOSSocket
// helpers for everything else and only reach IOS directly for SO_BROADCAST, which
// IOSSocket does not expose. The socket fd is a global index in the IOS net module
// (same assumption Net::SendToRaw documents), so a setsockopt issued through our own
// /dev/net/ip/top handle applies to a socket that IOSSocket opened.
enum {
    SO_IOCTL_SETSOCKOPT = 0x9,
    SO_SOL_SOCKET = 0xFFFF,
    SO_SO_BROADCAST = 0x0020
};

struct SetSockOptParams {
    u32 socket;
    u32 level;
    u32 optname;
    u32 optlen;
    u8 optval[20];
};

static s32 s_beaconSock = -1;
static s32 s_listenSock = -1;
static s32 s_optFd = -1;
static u64 s_lastSendTime = 0;
static HostBeacon s_beacon __attribute__((aligned(32)));
static SetSockOptParams s_optParams __attribute__((aligned(32)));

// Enables broadcast sends. Sending to 255.255.255.255 requires SO_BROADCAST on real
// IOS; Dolphin auto-enables it on UDP sockets, so broadcasting works there even if this
// ioctl is a no-op or unsupported. We therefore never hard-fail on a bad return - the
// caller sends the beacon regardless.
static bool SetBroadcast(s32 sock) {
    if (s_optFd < 0) s_optFd = IOS::Open("/dev/net/ip/top", IOS::MODE_NONE);
    if (s_optFd < 0) return false;

    memset(&s_optParams, 0, sizeof(s_optParams));
    s_optParams.socket = sock;
    s_optParams.level = SO_SOL_SOCKET;
    s_optParams.optname = SO_SO_BROADCAST;
    s_optParams.optlen = 4;
    s_optParams.optval[3] = 1;  // big-endian int 1

    const s32 ret = IOS::IOCtl(s_optFd, static_cast<IOS::IOCtlType>(SO_IOCTL_SETSOCKOPT), &s_optParams,
                               sizeof(SetSockOptParams), nullptr, 0);
    return ret >= 0;
}

bool BroadcastBeaconOpen(u16 gamePort, u32 pid, u32 roomKey) {
    BroadcastBeaconClose();  // idempotent re-open
    if (!IsAvailable()) {
        OS::Report("DJ-BCAST: net unavailable, beacon not opened\n");
        return false;
    }

    const s32 sock = OpenUDP();
    if (sock < 0) {
        OS::Report("DJ-BCAST: beacon OpenUDP failed %d\n", sock);
        return false;
    }

    // Bind the fixed discovery port for a stable source. Binding can fail if another
    // instance on this box already holds the port; broadcasting still works from an
    // ephemeral port, so a bind failure is tolerated.
    const s32 bindRet = Bind(sock, DISCOVERY_PORT);
    const bool bcast = SetBroadcast(sock);
    OS::Report("DJ-BCAST: beacon open sock=%d bind=%d bcast=%d\n", sock, bindRet, bcast);

    const u32 lanIp = GetLanIp();
    s_beacon.magic = BEACON_MAGIC;
    s_beacon.version = BEACON_VERSION;
    s_beacon.pad[0] = 0;
    s_beacon.pad[1] = 0;
    s_beacon.pad[2] = 0;
    s_beacon.roomKey = roomKey;
    s_beacon.pid = pid;
    s_beacon.lanIp = lanIp;
    s_beacon.gamePort = gamePort;
    s_beacon.pad2 = 0;

    s_beaconSock = sock;
    s_lastSendTime = 0;  // makes the first Tick send immediately
    return true;
}

void BroadcastBeaconTick() {
    if (s_beaconSock < 0) return;

    const u64 now = OS::GetTime();
    if (s_lastSendTime != 0 && OS::TicksToMilliseconds(now - s_lastSendTime) < BEACON_INTERVAL_MS) return;
    s_lastSendTime = now;

    const s32 sent = SendTo(s_beaconSock, INADDR_BROADCAST, DISCOVERY_PORT, &s_beacon, sizeof(HostBeacon));
    static s32 s_lastReported = 1;
    if (sent != s_lastReported) {  // log only changes, not once a second
        OS::Report("DJ-BCAST: beacon send=%d\n", sent);
        s_lastReported = sent;
    }
}

void BroadcastBeaconClose() {
    if (s_beaconSock >= 0) {
        CloseSock(s_beaconSock);
        s_beaconSock = -1;
        OS::Report("DJ-BCAST: beacon closed\n");
    }
    s_lastSendTime = 0;
}

bool BroadcastListenOpen() {
    BroadcastListenClose();  // idempotent re-open
    if (!IsAvailable()) {
        OS::Report("DJ-BCAST: net unavailable, listener not opened\n");
        return false;
    }

    const s32 sock = OpenUDP();
    if (sock < 0) {
        OS::Report("DJ-BCAST: listen OpenUDP failed %d\n", sock);
        return false;
    }

    const s32 bindRet = Bind(sock, DISCOVERY_PORT);
    OS::Report("DJ-BCAST: listen open sock=%d bind=%d\n", sock, bindRet);
    if (bindRet < 0) {
        // No SO_REUSEADDR is exposed, so only one process per machine can hold 21100.
        // On a single PC that means only one instance can listen for beacons - which is
        // fine, since the host broadcasts and the guest listens (different consoles).
        CloseSock(sock);
        return false;
    }

    s_listenSock = sock;
    return true;
}

bool BroadcastListenPoll(u32 expectedRoomKey, u32* outLanIp, u16* outGamePort, u32* outHostPid) {
    if (s_listenSock < 0) return false;

    // Drain the queue non-blocking (timeout 0). Return on the first matching beacon.
    for (u32 i = 0; i < 8; ++i) {
        u8 buf[64];
        u32 srcIp = 0;
        u16 srcPort = 0;
        const s32 got = RecvFrom(s_listenSock, buf, sizeof(buf), 0, &srcIp, &srcPort);
        if (got < static_cast<s32>(sizeof(HostBeacon))) {
            if (got <= 0) break;  // EAGAIN / no more datagrams queued
            continue;             // runt packet; skip it
        }

        HostBeacon beacon;
        memcpy(&beacon, buf, sizeof(HostBeacon));
        if (beacon.magic != BEACON_MAGIC) continue;
        if (beacon.version != BEACON_VERSION) continue;
        if (beacon.roomKey != expectedRoomKey) continue;

        // Trust the advertised lan ip; fall back to the packet source if it was 0.
        const u32 lanIp = beacon.lanIp != 0 ? beacon.lanIp : srcIp;
        if (outLanIp != nullptr) *outLanIp = lanIp;
        if (outGamePort != nullptr) *outGamePort = beacon.gamePort;
        if (outHostPid != nullptr) *outHostPid = beacon.pid;
        OS::Report("DJ-BCAST: beacon match ip=%08x port=%d pid=%d\n", lanIp, beacon.gamePort, beacon.pid);
        return true;
    }
    return false;
}

void BroadcastListenClose() {
    if (s_listenSock >= 0) {
        CloseSock(s_listenSock);
        s_listenSock = -1;
        OS::Report("DJ-BCAST: listener closed\n");
    }
}

}  // namespace Net
}  // namespace DirectJoin
}  // namespace Pulsar
