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
 
#include <DirectJoin/JoinCode.hpp>
#include <include/c_wchar.h>

namespace Pulsar {
namespace DirectJoin {

static const u64 MOD = 1000000000000ULL;  // 10^12
static const u64 SCRAMBLE_A = 674918283ULL;  // coprime to 10 (odd, not a multiple of 5)
static const u64 SCRAMBLE_AINV = 226421542947ULL;  // A^-1 mod 10^12 (precomputed)
static const u64 SCRAMBLE_B = 271828182845ULL;
static const u64 MAX_PAYLOAD = (4294967295ULL * 8ULL + 7ULL) * 29ULL + 28ULL;

// (a * b) mod m without overflowing u64 (a plain multiply would: payload ~1e12 * A ~7e8).
static u64 MulMod(u64 a, u64 b, u64 m) {
    u64 r = 0;
    a %= m;
    while (b != 0) {
        if (b & 1) {
            r += a;
            if (r >= m) r -= m;
        }
        a <<= 1;
        if (a >= m) a -= m;
        b >>= 1;
    }
    return r;
}

static u32 Checksum(u32 ip, u32 variant) {
    const u32 a = ip >> 24, b = (ip >> 16) & 0xFF, c = (ip >> 8) & 0xFF, d = ip & 0xFF;
    return (a + b * 3 + c * 7 + d * 13 + variant * 17) % 29;
}

static bool IsUsableIp(u32 ip) {
    const u32 a = ip >> 24;
    if (ip == 0 || ip == 0xFFFFFFFF) return false;
    if (a == 0 || a == 127) return false;
    if (a >= 224) return false;  // multicast/reserved
    return true;
}

u64 EncodeJoinCode(u32 ip, u32 portVariant) {
    portVariant &= 7;
    const u64 payload = (static_cast<u64>(ip) * 8ULL + portVariant) * 29ULL + Checksum(ip, portVariant);
    return (MulMod(payload, SCRAMBLE_A, MOD) + SCRAMBLE_B) % MOD;
}

CodeError DecodeJoinCode(u64 sum, u32& outIp, u32& outPortVariant) {
    if (sum >= MOD) return CODE_ERROR_RANGE;  // more than 12 digits (numpad can't produce this)
    const u64 payload = MulMod((sum + MOD - (SCRAMBLE_B % MOD)) % MOD, SCRAMBLE_AINV, MOD);
    if (payload > MAX_PAYLOAD) return CODE_ERROR_BAD_IP;  // not a real code
    const u32 check = static_cast<u32>(payload % 29ULL);
    const u64 value = payload / 29ULL;
    const u32 variant = static_cast<u32>(value & 7ULL);
    const u32 ip = static_cast<u32>(value >> 3);
    if (check != Checksum(ip, variant)) return CODE_ERROR_CHECKSUM;  // mistyped
    if (!IsUsableIp(ip)) return CODE_ERROR_BAD_IP;
    outIp = ip;
    outPortVariant = variant;
    return CODE_OK;
}

void FormatJoinCode(u64 code, wchar_t* dest, u32 destWchars) {
    const u32 p1 = static_cast<u32>(code / 100000000ULL);
    const u32 p2 = static_cast<u32>((code / 10000ULL) % 10000ULL);
    const u32 p3 = static_cast<u32>(code % 10000ULL);
    swprintf(dest, destWchars, L"%04d-%04d-%04d", p1, p2, p3);
}

}  // namespace DirectJoin
}  // namespace Pulsar
