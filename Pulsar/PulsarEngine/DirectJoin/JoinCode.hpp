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
 
#ifndef _PUL_DIRECTJOIN_JOINCODE_
#define _PUL_DIRECTJOIN_JOINCODE_
#include <kamek.hpp>

/*
Direct-Join room codes: 12 decimal digits, entered on the vanilla friend-code numpad, so
every possible entry is in range -- a wrong code reads as "invalid", never "too long".
Payload: ((ip * 8 + portVariant) * 29 + check) where portVariant selects the host's fixed
game port (HOST_PORT_BASE + variant) and check is a mod-29 checksum. Max payload
(4294967295*8+7)*29+28 = 996432412671 < 10^12, then bijectively scrambled across the whole
10^12 space so the host's IP isn't readable off a screenshot of the code (obfuscation only).
*/

namespace Pulsar {
namespace DirectJoin {

enum CodeError {
    CODE_OK,
    CODE_ERROR_RANGE,  // too many digits / value out of range
    CODE_ERROR_CHECKSUM,  // mistyped digit caught by the check value
    CODE_ERROR_BAD_IP,  // decodes to an unusable address (0.x, 127.x, multicast...)
};

// sum = the 12 concatenated digits as one number (NumericEditBox::ComputeSum output)
CodeError DecodeJoinCode(u64 sum, u32& outIp, u32& outPortVariant);

// Builds the 12-digit code for an IP + port variant (0..7)
u64 EncodeJoinCode(u32 ip, u32 portVariant);
void FormatJoinCode(u64 code, wchar_t* dest, u32 destWchars);  // needs >= 15 wchars

}  // namespace DirectJoin
}  // namespace Pulsar
#endif
