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
#include <core/rvl/OS/OS.hpp>
#include <DirectJoin/Net/IOSSocket.hpp>
#include <DirectJoin/Net/Reachability.hpp>

namespace Pulsar {
namespace DirectJoin {
namespace Net {

enum {
    DNS_BUDGET_MS = 1500,
    NATPMP_BUDGET_MS = 700,
    NATPMP_RECV_MS = 250,
    SSDP_BUDGET_MS = 2400,
    UPNP_BUDGET_MS = 5000,
    TOTAL_BUDGET_MS = 8000,
    TCP_CONNECT_MS = 2000,
    STUN_RECV_MS = 800,
    TOTAL_STUN_MS = 3000
};

static char s_httpBuf[8192];  // shared: device description, SOAP request+response

struct MapOutcome {
    bool responded;  // a NAT-PMP gateway spoke the protocol
    bool mapped;
    bool externalKnown;
    u32 externalIp;
};

static u32 MinU32(u32 a, u32 b) {
    return a < b ? a : b;
}

static u32 RemainingMs(u64 startTicks, u32 budgetMs) {
    const u32 elapsed = OS::TicksToMilliseconds(OS::GetTime() - startTicks);
    return elapsed >= budgetMs ? 0 : budgetMs - elapsed;
}

static char ToLowerChar(char c) {
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c + ('a' - 'A')) : c;
}

static const char* FindCaseInsensitive(const char* haystack, const char* needle) {
    const u32 needleLen = strlen(needle);
    if (needleLen == 0) return haystack;
    for (const char* p = haystack; *p != '\0'; ++p) {
        u32 i = 0;
        while (i < needleLen && p[i] != '\0' && ToLowerChar(p[i]) == ToLowerChar(needle[i])) ++i;
        if (i == needleLen) return p;
    }
    return nullptr;
}

static bool ParseDottedIp(const char* text, u32* outIp, const char** outEnd) {
    u32 ip = 0;
    const char* p = text;
    for (u32 octet = 0; octet < 4; ++octet) {
        if (*p < '0' || *p > '9') return false;
        u32 value = 0;
        while (*p >= '0' && *p <= '9') {
            value = value * 10 + (*p - '0');
            if (value > 255) return false;
            ++p;
        }
        ip = (ip << 8) | value;
        if (octet < 3) {
            if (*p != '.') return false;
            ++p;
        }
    }
    *outIp = ip;
    if (outEnd != nullptr) *outEnd = p;
    return true;
}

// Only literal "http://a.b.c.d[:port]/path" urls; hostnames are rejected
static bool ParseHttpUrl(const char* url, u32* outIp, u16* outPort, char* path, u32 pathCap) {
    static const char prefix[] = "http://";
    for (u32 i = 0; i < 7; ++i) {
        if (ToLowerChar(url[i]) != prefix[i]) return false;
    }
    const char* p = url + 7;
    if (!ParseDottedIp(p, outIp, &p)) return false;

    u32 port = 80;
    if (*p == ':') {
        ++p;
        if (*p < '0' || *p > '9') return false;
        port = 0;
        while (*p >= '0' && *p <= '9') {
            port = port * 10 + (*p - '0');
            if (port > 0xFFFF) return false;
            ++p;
        }
    }
    *outPort = static_cast<u16>(port);

    u32 n = 0;
    if (*p == '/') {
        while (p[n] != '\0' && p[n] != '\r' && p[n] != '\n' && n < pathCap - 1) {
            path[n] = p[n];
            ++n;
        }
    } else {
        path[n++] = '/';
    }
    path[n] = '\0';
    return true;
}

static bool IsHttp200(const char* response) {
    const char* space = strchr(response, ' ');
    if (space == nullptr) return false;
    return strncmp(space + 1, "200", 3) == 0;
}

// Minimal recursive-desired A query; any reply with our transaction id proves
// outbound UDP plus the return path
static bool ProbeInternetDns(u32 budgetMs) {
    const s32 sock = OpenUDP();
    if (sock < 0) return false;

    const u64 start = OS::GetTime();
    const u16 id = static_cast<u16>(OS::GetTick() | 0x8000);

    u8 query[32];
    u32 n = 0;
    query[n++] = id >> 8;
    query[n++] = id & 0xFF;
    query[n++] = 0x01;  // RD
    query[n++] = 0x00;
    query[n++] = 0x00;  // 1 question
    query[n++] = 0x01;
    for (u32 i = 0; i < 6; ++i) query[n++] = 0x00;  // an/ns/ar counts
    static const char* const labels[] = {"wiimmfi", "de"};
    for (u32 i = 0; i < 2; ++i) {
        const u32 len = strlen(labels[i]);
        query[n++] = static_cast<u8>(len);
        memcpy(&query[n], labels[i], len);
        n += len;
    }
    query[n++] = 0x00;
    query[n++] = 0x00;  // type A
    query[n++] = 0x01;
    query[n++] = 0x00;  // class IN
    query[n++] = 0x01;

    SendTo(sock, (8u << 24) | (8 << 16) | (8 << 8) | 8, 53, query, n);
    SendTo(sock, (1u << 24) | (1 << 16) | (1 << 8) | 1, 53, query, n);

    bool ok = false;
    while (!ok) {
        const u32 remaining = RemainingMs(start, budgetMs);
        if (remaining == 0) break;
        u8 reply[128];
        u32 srcIp;
        u16 srcPort;
        const s32 got = RecvFrom(sock, reply, sizeof(reply), remaining, &srcIp, &srcPort);
        if (got < 12) continue;
        if (reply[0] == (id >> 8) && reply[1] == (id & 0xFF) && (reply[2] & 0x80) != 0) ok = true;
    }
    CloseSock(sock);
    return ok;
}

static void TryNatPmpGateway(u32 gateway, u16 gamePort, MapOutcome& outcome, u64 start, u32 budgetMs) {
    const s32 sock = OpenUDP();
    if (sock < 0) return;

    u8 req[12];
    u8 resp[16];
    u32 srcIp;
    u16 srcPort;

    // opcode 0: external address (12-byte reply: ver, op|0x80, result u16, epoch u32, ip u32)
    req[0] = 0;
    req[1] = 0;
    SendTo(sock, gateway, 5351, req, 2);
    u32 remaining = MinU32(RemainingMs(start, budgetMs), NATPMP_RECV_MS);
    s32 got = RecvFrom(sock, resp, sizeof(resp), remaining, &srcIp, &srcPort);
    if (got >= 8 && resp[0] == 0 && resp[1] == 0x80) {
        outcome.responded = true;
        if (got >= 12 && resp[2] == 0 && resp[3] == 0) {
            outcome.externalKnown = true;
            outcome.externalIp = (resp[8] << 24) | (resp[9] << 16) | (resp[10] << 8) | resp[11];
        }
    }

    // opcode 1: map UDP, private = public = gamePort, lifetime 7200s
    memset(req, 0, sizeof(req));
    req[1] = 1;
    req[4] = gamePort >> 8;
    req[5] = gamePort & 0xFF;
    req[6] = gamePort >> 8;
    req[7] = gamePort & 0xFF;
    req[10] = 0x1C;  // 7200 = 0x1C20
    req[11] = 0x20;
    SendTo(sock, gateway, 5351, req, 12);
    remaining = MinU32(RemainingMs(start, budgetMs), NATPMP_RECV_MS);
    got = RecvFrom(sock, resp, sizeof(resp), remaining, &srcIp, &srcPort);
    if (got >= 16 && resp[0] == 0 && resp[1] == 0x81) {
        outcome.responded = true;
        if (resp[2] == 0 && resp[3] == 0) outcome.mapped = true;
    }

    CloseSock(sock);
}

static void AttemptNatPmp(u16 gamePort, u32 lanIp, MapOutcome& outcome, u32 budgetMs) {
    const u64 start = OS::GetTime();

    // no route API: guess x.y.z.1 from the lan ip, then the two most common defaults
    u32 gateways[3];
    u32 count = 0;
    if (lanIp != 0) gateways[count++] = (lanIp & 0xFFFFFF00) | 1;
    const u32 common1 = (192u << 24) | (168 << 16) | (1 << 8) | 1;
    const u32 common2 = (192u << 24) | (168 << 16) | (0 << 8) | 1;
    if (count == 0 || gateways[0] != common1) gateways[count++] = common1;
    if (gateways[0] != common2) gateways[count++] = common2;

    for (u32 i = 0; i < count; ++i) {
        if (RemainingMs(start, budgetMs) == 0) break;
        TryNatPmpGateway(gateways[i], gamePort, outcome, start, budgetMs);
        if (outcome.responded) break;  // a live gateway answered; its verdict is final
    }
}

static bool SsdpDiscover(u32* descIp, u16* descPort, char* descPath, u32 descPathCap, u32 budgetMs) {
    const s32 sock = OpenUDP();
    if (sock < 0) return false;

    const u64 start = OS::GetTime();
    static const char msearch[] =
        "M-SEARCH * HTTP/1.1\r\n"
        "HOST: 239.255.255.250:1900\r\n"
        "MAN: \"ssdp:discover\"\r\n"
        "MX: 2\r\n"
        "ST: urn:schemas-upnp-org:device:InternetGatewayDevice:1\r\n"
        "\r\n";
    const u32 msearchLen = sizeof(msearch) - 1;
    const u32 ssdpIp = (239u << 24) | (255 << 16) | (255 << 8) | 250;
    // replies come back unicast to our ephemeral source port; no multicast join needed
    SendTo(sock, ssdpIp, 1900, msearch, msearchLen);
    SendTo(sock, ssdpIp, 1900, msearch, msearchLen);

    bool found = false;
    while (!found) {
        const u32 remaining = RemainingMs(start, budgetMs);
        if (remaining == 0) break;
        char resp[1024];
        u32 srcIp;
        u16 srcPort;
        const s32 got = RecvFrom(sock, resp, sizeof(resp) - 1, remaining, &srcIp, &srcPort);
        if (got <= 0) continue;
        resp[got] = '\0';

        const char* loc = FindCaseInsensitive(resp, "location:");
        if (loc == nullptr) continue;
        loc += 9;
        while (*loc == ' ' || *loc == '\t') ++loc;
        if (ParseHttpUrl(loc, descIp, descPort, descPath, descPathCap)) found = true;
    }
    CloseSock(sock);
    return found;
}

// Connect + send + drain into response (nul-terminated); returns bytes received.
// request and response may alias: the request is fully sent before the first read.
static s32 HttpExchange(u32 ip, u16 port, const char* request, u32 requestLen, char* response, u32 responseCap,
                        u64 start, u32 budgetMs) {
    const s32 sock = OpenTCP();
    if (sock < 0) return sock;

    s32 ret = Connect(sock, ip, port, MinU32(RemainingMs(start, budgetMs), TCP_CONNECT_MS));
    if (ret < 0) {
        CloseSock(sock);
        return ret;
    }

    ret = Send(sock, request, requestLen);
    if (ret < static_cast<s32>(requestLen)) {
        CloseSock(sock);
        return ret < 0 ? ret : -1;
    }

    u32 total = 0;
    for (;;) {
        const u32 remaining = RemainingMs(start, budgetMs);
        if (remaining == 0) break;
        if (total >= responseCap - 1) break;  // capped; overflow is discarded on close
        const s32 got = Recv(sock, response + total, responseCap - 1 - total, remaining);
        if (got <= 0) break;
        total += got;
    }
    CloseSock(sock);
    response[total] = '\0';
    return static_cast<s32>(total);
}

static bool FetchControlUrl(u32 descIp, u16 descPort, const char* descPath, u32* ctlIp, u16* ctlPort, char* ctlPath,
                            u32 ctlPathCap, const char** serviceType, u64 start, u32 budgetMs) {
    char request[320];
    const int requestLen = snprintf(request, sizeof(request),
                                    "GET %s HTTP/1.0\r\n"
                                    "Host: %u.%u.%u.%u:%u\r\n"
                                    "Connection: close\r\n"
                                    "\r\n",
                                    descPath, descIp >> 24, (descIp >> 16) & 0xFF, (descIp >> 8) & 0xFF, descIp & 0xFF,
                                    descPort);
    if (requestLen <= 0 || requestLen >= static_cast<int>(sizeof(request))) return false;

    const s32 total = HttpExchange(descIp, descPort, request, requestLen, s_httpBuf, sizeof(s_httpBuf), start, budgetMs);
    if (total <= 0) return false;

    static const char wanIp[] = "urn:schemas-upnp-org:service:WANIPConnection:1";
    static const char wanPpp[] = "urn:schemas-upnp-org:service:WANPPPConnection:1";
    const char* service = strstr(s_httpBuf, wanIp);
    if (service != nullptr)
        *serviceType = wanIp;
    else {
        service = strstr(s_httpBuf, wanPpp);
        if (service == nullptr) return false;
        *serviceType = wanPpp;
    }

    const char* ctl = strstr(service, "<controlURL>");
    if (ctl == nullptr) ctl = strstr(s_httpBuf, "<controlURL>");  // some descs order tags differently
    if (ctl == nullptr) return false;
    ctl += sizeof("<controlURL>") - 1;
    while (*ctl == ' ' || *ctl == '\t' || *ctl == '\r' || *ctl == '\n') ++ctl;

    char url[256];
    u32 n = 0;
    while (ctl[n] != '\0' && ctl[n] != '<' && n < sizeof(url) - 1) {
        url[n] = ctl[n];
        ++n;
    }
    url[n] = '\0';
    if (n == 0) return false;

    if (ToLowerChar(url[0]) == 'h') return ParseHttpUrl(url, ctlIp, ctlPort, ctlPath, ctlPathCap);

    *ctlIp = descIp;
    *ctlPort = descPort;
    u32 offset = 0;
    if (url[0] != '/') {
        ctlPath[0] = '/';
        offset = 1;
    }
    u32 i = 0;
    while (url[i] != '\0' && offset + i < ctlPathCap - 1) {
        ctlPath[offset + i] = url[i];
        ++i;
    }
    ctlPath[offset + i] = '\0';
    return true;
}

// Builds the request in s_httpBuf, then receives the reply into it as well
static s32 SoapRequest(u32 ip, u16 port, const char* path, const char* service, const char* action, const char* args,
                       u64 start, u32 budgetMs) {
    char body[704];
    const int bodyLen = snprintf(body, sizeof(body),
                                 "<?xml version=\"1.0\"?>"
                                 "<s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\" "
                                 "s:encodingStyle=\"http://schemas.xmlsoap.org/soap/encoding/\">"
                                 "<s:Body><u:%s xmlns:u=\"%s\">%s</u:%s></s:Body></s:Envelope>",
                                 action, service, args, action);
    if (bodyLen <= 0 || bodyLen >= static_cast<int>(sizeof(body))) return -1;

    const int headLen = snprintf(s_httpBuf, 1024,
                                 "POST %s HTTP/1.0\r\n"
                                 "Host: %u.%u.%u.%u:%u\r\n"
                                 "Content-Type: text/xml; charset=\"utf-8\"\r\n"
                                 "SOAPAction: \"%s#%s\"\r\n"
                                 "Content-Length: %d\r\n"
                                 "Connection: close\r\n"
                                 "\r\n",
                                 path, ip >> 24, (ip >> 16) & 0xFF, (ip >> 8) & 0xFF, ip & 0xFF, port, service, action,
                                 bodyLen);
    if (headLen <= 0 || headLen >= 1024) return -1;
    memcpy(s_httpBuf + headLen, body, bodyLen);

    return HttpExchange(ip, port, s_httpBuf, headLen + bodyLen, s_httpBuf, sizeof(s_httpBuf), start, budgetMs);
}

static void AttemptUpnp(u16 gamePort, u32 lanIp, MapOutcome& outcome, bool& upnpFound, u32 budgetMs) {
    const u64 start = OS::GetTime();

    u32 descIp;
    u16 descPort;
    char descPath[192];
    if (!SsdpDiscover(&descIp, &descPort, descPath, sizeof(descPath), MinU32(budgetMs, SSDP_BUDGET_MS))) return;
    upnpFound = true;

    u32 ctlIp;
    u16 ctlPort;
    char ctlPath[192];
    const char* serviceType;
    if (!FetchControlUrl(descIp, descPort, descPath, &ctlIp, &ctlPort, ctlPath, sizeof(ctlPath), &serviceType, start,
                         budgetMs))
        return;

    if (lanIp != 0 && RemainingMs(start, budgetMs) != 0) {
        char args[448];
        const int argsLen = snprintf(args, sizeof(args),
                                     "<NewRemoteHost></NewRemoteHost>"
                                     "<NewExternalPort>%u</NewExternalPort>"
                                     "<NewProtocol>UDP</NewProtocol>"
                                     "<NewInternalPort>%u</NewInternalPort>"
                                     "<NewInternalClient>%u.%u.%u.%u</NewInternalClient>"
                                     "<NewEnabled>1</NewEnabled>"
                                     "<NewPortMappingDescription>RR-DirectJoin</NewPortMappingDescription>"
                                     "<NewLeaseDuration>0</NewLeaseDuration>",
                                     gamePort, gamePort, lanIp >> 24, (lanIp >> 16) & 0xFF, (lanIp >> 8) & 0xFF,
                                     lanIp & 0xFF);
        if (argsLen > 0 && argsLen < static_cast<int>(sizeof(args))) {
            const s32 got = SoapRequest(ctlIp, ctlPort, ctlPath, serviceType, "AddPortMapping", args, start, budgetMs);
            if (got > 0 && IsHttp200(s_httpBuf)) outcome.mapped = true;
        }
    }

    if (RemainingMs(start, budgetMs) != 0) {
        const s32 got = SoapRequest(ctlIp, ctlPort, ctlPath, serviceType, "GetExternalIPAddress", "", start, budgetMs);
        if (got > 0 && IsHttp200(s_httpBuf)) {
            const char* tag = strstr(s_httpBuf, "<NewExternalIPAddress>");
            if (tag != nullptr) {
                u32 external;
                if (ParseDottedIp(tag + sizeof("<NewExternalIPAddress>") - 1, &external, nullptr)) {
                    outcome.externalKnown = true;
                    outcome.externalIp = external;
                }
            }
        }
    }
}

static bool IsPrivateOrCgnat(u32 ip) {
    if (ip == 0) return true;
    if ((ip >> 24) == 10) return true;  // 10/8
    if ((ip & 0xFFF00000) == 0xAC100000) return true;  // 172.16/12
    if ((ip & 0xFFFF0000) == 0xC0A80000) return true;  // 192.168/16
    if ((ip & 0xFFC00000) == 0x64400000) return true;  // 100.64/10
    return false;
}

static void AttemptMapping(u16 port, u32 lanIp, MapOutcome& outcome, bool& upnpFound, u64 start, u32 totalBudgetMs) {
    AttemptNatPmp(port, lanIp, outcome, MinU32(RemainingMs(start, totalBudgetMs), NATPMP_BUDGET_MS));
    if (outcome.mapped) return;

    MapOutcome upnp = {};
    AttemptUpnp(port, lanIp, upnp, upnpFound, MinU32(RemainingMs(start, totalBudgetMs), UPNP_BUDGET_MS));
    if (upnp.mapped) outcome.mapped = true;
    if (upnp.externalKnown && !outcome.externalKnown) {
        outcome.externalKnown = true;
        outcome.externalIp = upnp.externalIp;
    }
}

void RunReachabilityTest(u16 gamePort, ReachabilityResult& out) {
    memset(&out, 0, sizeof(ReachabilityResult));
    if (!IsAvailable()) return;

    const u64 start = OS::GetTime();

    const u32 lanIp = GetLanIp();
    out.lanOk = lanIp != 0 && (lanIp >> 24) != 127;

    out.internetOk = ProbeInternetDns(DNS_BUDGET_MS);

    MapOutcome outcome = {};
    AttemptMapping(gamePort, lanIp, outcome, out.upnpFound, start, TOTAL_BUDGET_MS);

    out.portMapped = outcome.mapped;
    out.externalIpKnown = outcome.externalKnown;
    out.externalIp = outcome.externalIp;
    out.cgnatSuspected = IsPrivateOrCgnat(out.externalIp);
}

bool TryMapPort(u16 port, u32* outExternalIp) {
    if (outExternalIp != nullptr) *outExternalIp = 0;
    if (!IsAvailable()) return false;

    const u64 start = OS::GetTime();
    MapOutcome outcome = {};
    bool upnpFound = false;
    AttemptMapping(port, GetLanIp(), outcome, upnpFound, start, NATPMP_BUDGET_MS + UPNP_BUDGET_MS);

    if (outExternalIp != nullptr && outcome.externalKnown) *outExternalIp = outcome.externalIp;
    return outcome.mapped;
}

static u16 ReadU16BE(const u8* p) {
    return static_cast<u16>((p[0] << 8) | p[1]);
}

static u32 ReadU32BE(const u8* p) {
    return (static_cast<u32>(p[0]) << 24) | (static_cast<u32>(p[1]) << 16) | (static_cast<u32>(p[2]) << 8) | p[3];
}

// Scans a STUN Binding Response's attributes for a mapped address. Returns the
// public IPv4 (host byte order) or 0. XOR-MAPPED-ADDRESS bytes are stored as
// ip^magic in network order, so a big-endian load XOR'd with the magic cookie
// recovers the host-order ip directly; plain MAPPED-ADDRESS is loaded as-is.
static const u32 STUN_MAGIC = 0x2112A442;

static u32 ParseStunAddress(const u8* resp, u32 len) {
    u32 offset = 20;  // attributes follow the 20-byte header
    while (offset + 4 <= len) {
        const u16 type = ReadU16BE(resp + offset);
        const u16 attrLen = ReadU16BE(resp + offset + 2);
        const u32 valueOff = offset + 4;
        if (valueOff + attrLen > len) break;

        if ((type == 0x0020 || type == 0x0001) && attrLen >= 8) {
            const u8 family = resp[valueOff + 1];  // value[0] reserved, value[1] family
            if (family == 0x01) {  // IPv4; address at value[4]
                const u32 raw = ReadU32BE(resp + valueOff + 4);
                return type == 0x0020 ? (raw ^ STUN_MAGIC) : raw;
            }
        }

        u32 advance = 4 + attrLen;
        advance = (advance + 3) & ~3u;  // attributes are 4-byte aligned
        offset += advance;
    }
    return 0;
}

// NOTE: DNS resolution and these socket ioctls are unverified on real Wii hardware.
u32 StunGetPublicIp() {
    const bool avail = IsAvailable();
    OS::Report("DJ-STUN: start avail=%d\n", avail);
    if (!avail) return 0;

    const u64 start = OS::GetTime();

    // Hardcoded anycast fallback IPs used only if DNS resolution fails (isolates DNS bugs
    // from the socket path). These can go stale over time.
    static const struct {
        const char* host;
        u32 fallbackIp;  // 0 = none
        u16 port;
    } servers[] = {
        {"stun.l.google.com", 0x4A7DFA81, 19302},   // 74.125.250.129
        {"stun1.l.google.com", 0, 19302},
        {"stun.cloudflare.com", 0xA29FC701, 3478},  // 162.159.199.1
    };

    const s32 sock = OpenUDP();
    OS::Report("DJ-STUN: OpenUDP=%d\n", sock);
    if (sock < 0) return 0;
    const s32 bindRet = Bind(sock, 0);
    OS::Report("DJ-STUN: Bind=%d\n", bindRet);

    // 20-byte Binding Request; transaction id derived from the tick counter so it
    // varies between calls without pulling in a RNG
    u8 req[20];
    req[0] = 0x00;
    req[1] = 0x01;  // Binding Request
    req[2] = 0x00;
    req[3] = 0x00;  // message length 0
    req[4] = 0x21;
    req[5] = 0x12;
    req[6] = 0xA4;
    req[7] = 0x42;  // magic cookie
    const u32 tick = OS::GetTick();
    const u32 tid[3] = {tick * 2654435761u + 1, tick ^ 0x9E3779B9u, tick * 40503u + 0x1234567u};
    for (u32 w = 0; w < 3; ++w) {
        req[8 + w * 4 + 0] = tid[w] >> 24;
        req[8 + w * 4 + 1] = (tid[w] >> 16) & 0xFF;
        req[8 + w * 4 + 2] = (tid[w] >> 8) & 0xFF;
        req[8 + w * 4 + 3] = tid[w] & 0xFF;
    }

    u32 publicIp = 0;
    for (u32 i = 0; i < 3 && publicIp == 0; ++i) {
        if (RemainingMs(start, TOTAL_STUN_MS) == 0) break;

        u32 ip = Resolve(servers[i].host);
        OS::Report("DJ-STUN: resolve %s -> %08x\n", servers[i].host, ip);
        if (ip == 0) {
            ip = servers[i].fallbackIp;
            OS::Report("DJ-STUN: fallback ip %08x\n", ip);
        }
        if (ip == 0) continue;

        const s32 sent = SendTo(sock, ip, servers[i].port, req, sizeof(req));
        OS::Report("DJ-STUN: sendto %08x:%d = %d\n", ip, servers[i].port, sent);

        const u32 budget = MinU32(RemainingMs(start, TOTAL_STUN_MS), STUN_RECV_MS);
        u8 resp[512];
        u32 srcIp;
        u16 srcPort;
        const s32 got = RecvFrom(sock, resp, sizeof(resp), budget, &srcIp, &srcPort);
        OS::Report("DJ-STUN: recv = %d\n", got);
        if (got < 20) continue;

        // Binding Success Response, matching magic cookie and transaction id
        if (ReadU16BE(resp) != 0x0101) { OS::Report("DJ-STUN: bad type %04x\n", ReadU16BE(resp)); continue; }
        if (ReadU32BE(resp + 4) != STUN_MAGIC) continue;
        if (memcmp(resp + 8, req + 8, 12) != 0) { OS::Report("DJ-STUN: txid mismatch\n"); continue; }

        publicIp = ParseStunAddress(resp, got);
        OS::Report("DJ-STUN: parsed %08x\n", publicIp);
    }

    OS::Report("DJ-STUN: final %08x\n", publicIp);
    CloseSock(sock);
    return publicIp;
}

}  // namespace Net
}  // namespace DirectJoin
}  // namespace Pulsar
