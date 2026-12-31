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
 
#ifndef _PUL_DIRECTJOIN_REACHABILITY_
#define _PUL_DIRECTJOIN_REACHABILITY_

#include <types.hpp>

namespace Pulsar {
namespace DirectJoin {
namespace Net {

struct ReachabilityResult {
    bool internetOk;  // outbound UDP works and a reply came back
    bool upnpFound;  // an IGD answered SSDP discovery
    bool portMapped;  // a NAT-PMP or UPnP mapping for gamePort succeeded
    bool externalIpKnown;
    u32 externalIp;  // host byte order; from NAT-PMP or UPnP GetExternalIPAddress
    bool cgnatSuspected;  // externalIp in 100.64.0.0/10, 10/8, 172.16/12, 192.168/16, 0.0.0.0
    bool lanOk;  // GetLanIp() returned something plausible
};

void RunReachabilityTest(u16 gamePort, ReachabilityResult& out);  // blocking; hard cap ~8 seconds total
bool TryMapPort(u16 port, u32* outExternalIp);  // NAT-PMP then UPnP; maps UDP port->same port; may set *outExternalIp (0 if unknown)
u32 StunGetPublicIp();  // RFC 5389 Binding Request against public STUN servers; public IPv4 host byte order, 0 on failure; ~3s cap

}  // namespace Net
}  // namespace DirectJoin
}  // namespace Pulsar

#endif
