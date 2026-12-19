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
 
#ifndef _PUL_DIRECTJOIN_BROADCAST_
#define _PUL_DIRECTJOIN_BROADCAST_

#include <types.hpp>

namespace Pulsar {
namespace DirectJoin {
namespace Net {

// LAN broadcast discovery: lets two consoles on the same subnet find each other
// without typing a join code. The host binds a fixed discovery port and periodically
// broadcasts a small beacon to 255.255.255.255; the guest binds the same port and
// listens for a beacon carrying a matching roomKey.
//
// All multi-byte fields are stored PPC-native (big-endian), which is also network
// order, so the beacon is memcpy'd on the wire with no swapping. Wii-to-Wii only.
// ips/ports are host byte order (a.b.c.d = a<<24 | b<<16 | c<<8 | d), matching Net::*.

enum {
    DISCOVERY_PORT = 21100,
    BEACON_MAGIC = 0x50554C42,  // 'PULB' - distinct from the 'PULJ' control magic
    BEACON_VERSION = 1
};

struct HostBeacon {
    u32 magic;      // BEACON_MAGIC
    u8 version;     // BEACON_VERSION
    u8 pad[3];
    u32 roomKey;    // build/room gate; guests only accept a matching key
    u32 pid;        // host profile id
    u32 lanIp;      // host lan ip (host byte order); 0 => use packet source ip
    u16 gamePort;   // host GT2 game port to connect to
    u16 pad2;
};

// Host: open the beacon socket, then call BroadcastBeaconTick() periodically (e.g. once
// per frame - it self-rate-limits and only sends about once a second). Returns false and
// no-ops if the network stack is unavailable.
bool BroadcastBeaconOpen(u16 gamePort, u32 pid, u32 roomKey);
void BroadcastBeaconTick();
void BroadcastBeaconClose();

// Guest: bind the discovery port to receive beacons, then poll (non-blocking).
// BroadcastListenPoll returns true when a beacon with a matching roomKey arrives and
// fills the out params (any of which may be null).
bool BroadcastListenOpen();
bool BroadcastListenPoll(u32 expectedRoomKey, u32* outLanIp, u16* outGamePort, u32* outHostPid);
void BroadcastListenClose();

}  // namespace Net
}  // namespace DirectJoin
}  // namespace Pulsar

#endif
