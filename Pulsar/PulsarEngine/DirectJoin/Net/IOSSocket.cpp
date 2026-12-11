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
#include <core/rvl/OS/OSMutex.hpp>
#include <DirectJoin/Net/IOSSocket.hpp>

namespace Pulsar {
namespace DirectJoin {
namespace Net {

// /dev/net/ip/top ioctl numbers
enum SOIoctl {
    SO_IOCTL_BIND = 0x2,
    SO_IOCTL_CLOSE = 0x3,
    SO_IOCTL_CONNECT = 0x4,
    SO_IOCTL_FCNTL = 0x5,
    SO_IOCTL_POLL = 0xB,
    SO_IOCTLV_RECVFROM = 0xC,
    SO_IOCTLV_SENDTO = 0xD,
    SO_IOCTL_SOCKET = 0xF,
    SO_IOCTL_GETHOSTID = 0x10,
    SO_IOCTL_GETHOSTBYNAME = 0x11
};

enum {
    SO_AF_INET = 2,
    SO_SOCK_STREAM = 1,
    SO_SOCK_DGRAM = 2,

    SO_F_GETFL = 3,
    SO_F_SETFL = 4,
    SO_O_NONBLOCK = 0x4,

    // IOS-native poll events (not the BSD values)
    SO_POLLRDNORM = 0x0001,
    SO_POLLWRNORM = 0x0008,
    SO_POLLERR = 0x0020,
    SO_POLLHUP = 0x0040,
    SO_POLLNVAL = 0x0080
};

// IOS-native errno values
enum {
    SO_EAGAIN = -6,
    SO_EALREADY = -7,
    SO_ECONNREFUSED = -14,
    SO_EINPROGRESS = -26,
    SO_EINVAL = -28,
    SO_ETIMEDOUT = -76
};

// Wii sockaddr_in: 8 bytes, no sin_zero; port/addr are stored big-endian which is
// PPC-native, so host-order values are written directly
struct SockAddrIn {
    u8 len;
    u8 family;
    u16 port;
    u32 addr;
};

struct BindParams {
    u32 socket;
    u32 hasName;
    u8 name[28];
};

struct ConnectParams {
    u32 socket;
    u32 hasAddr;
    u8 addr[28];
};

struct SendToParams {
    u32 socket;
    u32 flags;
    u32 hasDestAddr;
    u8 destAddr[28];
};

struct PollSD {
    u32 socket;
    u32 events;
    u32 revents;
};

// IPC buffers must be 32-byte aligned; output buffers additionally get their own
// full cache lines because IOS completion invalidates the whole range
static s32 s_topFd = -1;
static u32 s_inParams[8] __attribute__((aligned(32)));
static BindParams s_bindParams __attribute__((aligned(32)));
static ConnectParams s_connectParams __attribute__((aligned(32)));
static SendToParams s_sendToParams __attribute__((aligned(32)));
static u64 s_pollTimeout __attribute__((aligned(32)));
static union {
    PollSD sd;
    u8 pad[32];
} s_poll __attribute__((aligned(32)));
static union {
    SockAddrIn addr;
    u8 pad[32];
} s_from __attribute__((aligned(32)));
static u8 s_sendScratch[1536] __attribute__((aligned(32)));
static u8 s_recvScratch[1536] __attribute__((aligned(32)));
static char s_dnsName[256] __attribute__((aligned(32)));
static u8 s_dnsBuffer[0x460] __attribute__((aligned(32)));

static s32 TopFd() {
    if (s_topFd < 0) s_topFd = IOS::Open("/dev/net/ip/top", IOS::MODE_NONE);
    return s_topFd;
}

bool IsAvailable() {
    return TopFd() >= 0;
}

static s32 SockIOCtl(s32 ioctl, void* in, s32 inLen, void* io, s32 ioLen) {
    const s32 fd = TopFd();
    if (fd < 0) return fd;
    return IOS::IOCtl(fd, static_cast<IOS::IOCtlType>(ioctl), in, inLen, io, ioLen);
}

static void FillAddr(u8* dest, u32 ip, u16 port) {
    SockAddrIn addr;
    addr.len = sizeof(SockAddrIn);
    addr.family = SO_AF_INET;
    addr.port = port;
    addr.addr = ip;
    memcpy(dest, &addr, sizeof(SockAddrIn));
}

static s32 OpenSocket(u32 type) {
    s_inParams[0] = SO_AF_INET;
    s_inParams[1] = type;
    s_inParams[2] = 0;
    return SockIOCtl(SO_IOCTL_SOCKET, s_inParams, 12, nullptr, 0);
}

s32 OpenUDP() {
    return OpenSocket(SO_SOCK_DGRAM);
}

s32 OpenTCP() {
    return OpenSocket(SO_SOCK_STREAM);
}

s32 Bind(s32 sock, u16 port) {
    memset(&s_bindParams, 0, sizeof(s_bindParams));
    s_bindParams.socket = sock;
    s_bindParams.hasName = 1;
    FillAddr(s_bindParams.name, 0, port);
    return SockIOCtl(SO_IOCTL_BIND, &s_bindParams, sizeof(BindParams), nullptr, 0);
}

static s32 Fcntl(s32 sock, u32 cmd, u32 flags) {
    s_inParams[0] = sock;
    s_inParams[1] = cmd;
    s_inParams[2] = flags;
    return SockIOCtl(SO_IOCTL_FCNTL, s_inParams, 12, nullptr, 0);
}

static s32 SetNonBlocking(s32 sock, bool enabled) {
    const s32 flags = Fcntl(sock, SO_F_GETFL, 0);
    if (flags < 0) return flags;
    u32 next = flags;
    if (enabled)
        next |= SO_O_NONBLOCK;
    else
        next &= ~SO_O_NONBLOCK;
    return Fcntl(sock, SO_F_SETFL, next);
}

// Sleeps IPC-side until an event or the timeout; timeout is a big-endian u64 in ms
static s32 PollOne(s32 sock, u32 events, u32 timeoutMs, u32& revents) {
    revents = 0;
    s_pollTimeout = timeoutMs;
    s_poll.sd.socket = sock;
    s_poll.sd.events = events;
    s_poll.sd.revents = 0;
    const s32 ret = SockIOCtl(SO_IOCTL_POLL, &s_pollTimeout, sizeof(u64), &s_poll, sizeof(PollSD));
    revents = s_poll.sd.revents;
    return ret;
}

s32 Connect(s32 sock, u32 ip, u16 port, u32 timeoutMs) {
    s32 ret = SetNonBlocking(sock, true);
    if (ret < 0) return ret;

    memset(&s_connectParams, 0, sizeof(s_connectParams));
    s_connectParams.socket = sock;
    s_connectParams.hasAddr = 1;
    FillAddr(s_connectParams.addr, ip, port);
    ret = SockIOCtl(SO_IOCTL_CONNECT, &s_connectParams, sizeof(ConnectParams), nullptr, 0);

    if (ret == SO_EINPROGRESS || ret == SO_EALREADY || ret == SO_EAGAIN) {
        u32 revents;
        const s32 pollRet = PollOne(sock, SO_POLLWRNORM, timeoutMs, revents);
        if (pollRet < 0)
            ret = pollRet;
        else if ((revents & (SO_POLLERR | SO_POLLHUP | SO_POLLNVAL)) != 0)
            ret = SO_ECONNREFUSED;
        else if ((revents & SO_POLLWRNORM) != 0)
            ret = 0;
        else
            ret = SO_ETIMEDOUT;
    }

    SetNonBlocking(sock, false);
    return ret;
}

static s32 SendToInternal(s32 sock, const void* data, u32 len, bool hasDest, u32 ip, u16 port) {
    const s32 fd = TopFd();
    if (fd < 0) return fd;
    if (len > sizeof(s_sendScratch)) return SO_EINVAL;

    memcpy(s_sendScratch, data, len);
    memset(&s_sendToParams, 0, sizeof(s_sendToParams));
    s_sendToParams.socket = sock;
    s_sendToParams.flags = 0;
    if (hasDest) {
        s_sendToParams.hasDestAddr = 1;
        FillAddr(s_sendToParams.destAddr, ip, port);
    }

    IOS::IOCtlvRequest requests[2];
    requests[0].address = s_sendScratch;
    requests[0].size = len;
    requests[1].address = &s_sendToParams;
    requests[1].size = sizeof(SendToParams);
    return IOS::IOCtlv(fd, static_cast<IOS::IOCtlType>(SO_IOCTLV_SENDTO), 2, 0, requests);
}

s32 SendTo(s32 sock, u32 ip, u16 port, const void* data, u32 len) {
    return SendToInternal(sock, data, len, true, ip, port);
}

// Not in the pack this comes from. Sends on the game's socket come from two threads: the menu/race frame
// (HELLOs, the room server's keep-alives) and the network thread (HELLO_ACKs, match commands, punches).
// They get buffers of their own and a lock, so that they never write over each other's datagram or over
// a send of this shim's own sockets (the discovery's, on the task thread).
static SendToParams s_rawSendToParams __attribute__((aligned(32)));
static u8 s_rawSendScratch[1536] __attribute__((aligned(32)));  // room for any datagram sent on the game's socket
static OS::Mutex s_rawSendMutex;

static void InitRawSendLock() {
    OS::InitMutex(&s_rawSendMutex);
}
static BootHook initRawSendLock(InitRawSendLock, 6);

s32 SendToRaw(s32 fd, u32 ip, u16 port, const void* data, u32 len) {
    // Socket descriptors index a global table in the IOS net module, so a fd the
    // game opened through its own device handle works through ours too
    const s32 top = TopFd();
    if (top < 0) return top;
    if (len > sizeof(s_rawSendScratch)) return SO_EINVAL;
    OS::LockMutex(&s_rawSendMutex);
    memcpy(s_rawSendScratch, data, len);
    memset(&s_rawSendToParams, 0, sizeof(s_rawSendToParams));
    s_rawSendToParams.socket = fd;
    s_rawSendToParams.flags = 0;
    s_rawSendToParams.hasDestAddr = 1;
    FillAddr(s_rawSendToParams.destAddr, ip, port);
    IOS::IOCtlvRequest requests[2];
    requests[0].address = s_rawSendScratch;
    requests[0].size = len;
    requests[1].address = &s_rawSendToParams;
    requests[1].size = sizeof(SendToParams);
    const s32 ret = IOS::IOCtlv(top, static_cast<IOS::IOCtlType>(SO_IOCTLV_SENDTO), 2, 0, requests);
    OS::UnlockMutex(&s_rawSendMutex);
    return ret;
}

s32 Send(s32 sock, const void* data, u32 len) {
    const u8* src = static_cast<const u8*>(data);
    u32 total = 0;
    while (total < len) {
        u32 chunk = len - total;
        if (chunk > sizeof(s_sendScratch)) chunk = sizeof(s_sendScratch);
        const s32 sent = SendToInternal(sock, src + total, chunk, false, 0, 0);
        if (sent < 0) return total == 0 ? sent : static_cast<s32>(total);
        if (sent == 0) break;
        total += sent;
        if (static_cast<u32>(sent) != chunk) break;
    }
    return total;
}

static s32 RecvInternal(s32 sock, void* buffer, u32 len, u32 timeoutMs, bool wantFrom, u32* srcIp, u16* srcPort) {
    const s32 fd = TopFd();
    if (fd < 0) return fd;
    if (len == 0) return SO_EINVAL;

    u32 revents;
    const s32 pollRet = PollOne(sock, SO_POLLRDNORM, timeoutMs, revents);
    if (pollRet < 0) return pollRet;
    // HUP/ERR still fall through so a closed TCP peer yields the final 0/error
    if (pollRet == 0 || (revents & (SO_POLLRDNORM | SO_POLLERR | SO_POLLHUP)) == 0) return SO_EAGAIN;

    u32 chunk = len;
    if (chunk > sizeof(s_recvScratch)) chunk = sizeof(s_recvScratch);

    s_inParams[0] = sock;
    s_inParams[1] = 0;  // flags
    s_from.addr.len = sizeof(SockAddrIn);
    s_from.addr.family = SO_AF_INET;
    s_from.addr.port = 0;
    s_from.addr.addr = 0;

    // 1 in (fd/flags), 2 out (data, source addr)
    IOS::IOCtlvRequest requests[3];
    requests[0].address = s_inParams;
    requests[0].size = 8;
    requests[1].address = s_recvScratch;
    requests[1].size = chunk;
    if (wantFrom) {
        requests[2].address = &s_from;
        requests[2].size = sizeof(SockAddrIn);
    } else {
        requests[2].address = nullptr;
        requests[2].size = 0;
    }

    const s32 received = IOS::IOCtlv(fd, static_cast<IOS::IOCtlType>(SO_IOCTLV_RECVFROM), 1, 2, requests);
    if (received > 0) {
        u32 copy = received;
        if (copy > chunk) copy = chunk;
        memcpy(buffer, s_recvScratch, copy);
    }
    if (wantFrom) {
        if (srcIp != nullptr) *srcIp = s_from.addr.addr;
        if (srcPort != nullptr) *srcPort = s_from.addr.port;
    }
    return received;
}

s32 RecvFrom(s32 sock, void* buffer, u32 len, u32 timeoutMs, u32* srcIp, u16* srcPort) {
    return RecvInternal(sock, buffer, len, timeoutMs, true, srcIp, srcPort);
}

s32 Recv(s32 sock, void* buffer, u32 len, u32 timeoutMs) {
    return RecvInternal(sock, buffer, len, timeoutMs, false, nullptr, nullptr);
}

void CloseSock(s32 sock) {
    if (sock < 0) return;
    s_inParams[0] = sock;
    SockIOCtl(SO_IOCTL_CLOSE, s_inParams, 4, nullptr, 0);
}

u32 GetLanIp() {
    const s32 ret = SockIOCtl(SO_IOCTL_GETHOSTID, nullptr, 0, nullptr, 0);
    // the ip rides the return value; high addresses look negative, only small
    // negatives are errno
    if (ret >= -128 && ret < 0) return 0;
    return static_cast<u32>(ret);
}

// SOGetHostByName returns a serialized hostent whose internal pointers are the
// physical addresses IOS wrote them at; libogc relocates them into the caller's
// buffer via a single offset derived from h_name. Layout (libogc's struct hostent):
//   +0x00 h_name (u32)  +0x04 h_aliases (u32)  +0x08 h_addrtype (u16)  +0x0A h_length (u16)
//   +0x0C h_addr_list (u32), then the name at +0x10, the addresses at +0x110, their pointers at +0x340
// (Dolphin's IOS/Network/IP/Top.cpp writes exactly this). This pack's version read h_addrtype and
// h_length as u32s, so it took h_addr_list for the length and every lookup failed (the
// room server "not found"; STUN only worked through its fallback addresses).
// All fields and the address bytes are big-endian (PPC native), so plain loads work.
// Timeout is bounded by IOS's own resolver: the ioctl is synchronous, so the ~2s
// target relies on IOS's internal timeout rather than a PPC-side deadline.
// NOTE: this ioctl and its buffer relocation are unverified on real Wii hardware.
u32 Resolve(const char* hostname) {
    const s32 fd = TopFd();
    if (fd < 0 || hostname == nullptr) return 0;

    const u32 len = strlen(hostname) + 1;
    if (len > sizeof(s_dnsName)) return 0;
    memcpy(s_dnsName, hostname, len);
    memset(s_dnsBuffer, 0, sizeof(s_dnsBuffer));

    const s32 ret = IOS::IOCtl(fd, static_cast<IOS::IOCtlType>(SO_IOCTL_GETHOSTBYNAME), s_dnsName, len, s_dnsBuffer,
                               sizeof(s_dnsBuffer));
    if (ret < 0) return 0;

    const u32 base = reinterpret_cast<u32>(s_dnsBuffer);
    const u32 top = base + sizeof(s_dnsBuffer);
    const u32* header = reinterpret_cast<const u32*>(s_dnsBuffer);
    const u16* halves = reinterpret_cast<const u16*>(s_dnsBuffer);
    const u32 rawName = header[0];
    const u16 addrLen = halves[5];  // h_length, +0x0A
    const u32 rawAddrList = header[3];  // h_addr_list, +0x0C
    if (rawName == 0 || rawAddrList == 0 || addrLen != 4) return 0;

    // relocation offset: physical->K0 of h_name, referenced to its real slot
    const u32 addrOffset = (rawName | 0x80000000) - (base + 0x10);

    const u32 addrListPtr = (rawAddrList | 0x80000000) - addrOffset;
    if (addrListPtr < base || addrListPtr + 4 > top) return 0;
    const u32 rawFirstAddr = *reinterpret_cast<const u32*>(addrListPtr);
    if (rawFirstAddr == 0) return 0;

    const u32 addrPtr = (rawFirstAddr | 0x80000000) - addrOffset;
    if (addrPtr < base || addrPtr + 4 > top) return 0;
    return *reinterpret_cast<const u32*>(addrPtr);
}

}  // namespace Net
}  // namespace DirectJoin
}  // namespace Pulsar
