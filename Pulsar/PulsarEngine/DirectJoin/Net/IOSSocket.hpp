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
 
#ifndef _PUL_DIRECTJOIN_IOSSOCKET_
#define _PUL_DIRECTJOIN_IOSSOCKET_

#include <types.hpp>

namespace Pulsar {
namespace DirectJoin {
namespace Net {

// Thin shim over the IOS network device (/dev/net/ip/top). The game has already
// brought the interface up by the time this runs; only per-socket ioctls are issued.
// All ips and ports are host byte order (a.b.c.d = a<<24 | b<<16 | c<<8 | d).
// Negative return values are IOS-native errno codes (-6 EAGAIN on timeout,
// -76 ETIMEDOUT on connect timeout).
// Not thread-safe: all calls must come from a single thread.

bool IsAvailable();  // lazily opens /dev/net/ip/top; true if fd valid
s32 OpenUDP();  // AF_INET/SOCK_DGRAM; returns wii socket fd or <0
s32 OpenTCP();
s32 Bind(s32 sock, u16 port);  // INADDR_ANY
s32 Connect(s32 sock, u32 ip, u16 port, u32 timeoutMs);  // TCP
s32 SendTo(s32 sock, u32 ip, u16 port, const void* data, u32 len);  // single datagram
s32 SendToRaw(s32 fd, u32 ip, u16 port, const void* data, u32 len);  // same, on a socket fd opened elsewhere (e.g. the game's GT2 socket)
s32 RecvFrom(s32 sock, void* buffer, u32 len, u32 timeoutMs, u32* srcIp, u16* srcPort);  // returns bytes or <0 on timeout/error
s32 Send(s32 sock, const void* data, u32 len);
s32 Recv(s32 sock, void* buffer, u32 len, u32 timeoutMs);
void CloseSock(s32 sock);
u32 GetLanIp();  // SOGetHostID; 0 if unknown
u32 Resolve(const char* hostname);  // SOGetHostByName; first IPv4 in host byte order, 0 on failure

}  // namespace Net
}  // namespace DirectJoin
}  // namespace Pulsar

#endif
