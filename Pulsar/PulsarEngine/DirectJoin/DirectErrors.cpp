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
#include <core/rvl/DWC/DWCError.hpp>
#include <core/rvl/OS/OS.hpp>

namespace Pulsar {
namespace DirectJoin {

// DWC's last error and that error's code. The pack this comes from writes them at their PAL
// addresses (803862a8 and 803862ac), which are other things on the NTSC discs. The game itself
// reaches them from its small data base, r13, at the same two offsets on every disc (checked in
// the PAL, NTSC-U and NTSC-J main.dol: the function this replaces is byte for byte the same),
// so this does too. Pulsar's own code never uses r13 (it is built without small data).
static const s32 DWC_LAST_ERROR_OFFSET = -0x6958;
static const s32 DWC_ERROR_CODE_OFFSET = -0x6954;
static const u32 DWC_ERROR_FATAL = 9;

static void DirectSetError(DWC::Error error, s32 errorCode) {
    register u32 smallData;
    asm(mr smallData, r13;);
    volatile u32* const DWC_LAST_ERROR = reinterpret_cast<volatile u32*>(smallData + DWC_LAST_ERROR_OFFSET);
    volatile s32* const DWC_ERROR_CODE = reinterpret_cast<volatile s32*>(smallData + DWC_ERROR_CODE_OFFSET);

    OS::Report("DJ-DBG: [DirectSetError] Error: %d, Code: %d, IsActive: %d\n", error, errorCode, Mgr::IsActive());
    
    if (Mgr::IsActive()) {
        // Let's log if we are filtering an error
        if (error != DWC::DWC_ERROR_DISCONNECTED && error != DWC::DWC_ERROR_FATAL) {
            OS::Report("DJ-DBG: [DirectSetError] Suppressed benign error.\n");
            return; 
        }
    }
    
    if (*DWC_LAST_ERROR == DWC_ERROR_FATAL) return;
    *DWC_LAST_ERROR = static_cast<u32>(error);
    *DWC_ERROR_CODE = errorCode;
}
kmBranch(0x800ccc68, DirectSetError);

// Not in the pack this comes from. A "fatal" DWC error outlives its session: DWC_ClearError (PAL
// 800ccc38), which DWC_InitFriendsMatch calls at the start of every session, leaves it in place,
// so every later login fails with it until the game is restarted. A Direct Join session can end
// with one: CleanupOnExit closes the game socket under GT2 and leaves fd 0 in its place, and
// GT2's socket error callback (PAL 800d3f84) sets DWC_ERROR_FATAL, -97003, when DWC's own
// shutdown (800d0fec) then uses the socket. Network::SetOnlineMode clears it, with the network
// down, before the next session after a Direct Join one.
void ClearDWCError() {
    register u32 smallData;
    asm(mr smallData, r13;);
    volatile u32* const DWC_LAST_ERROR = reinterpret_cast<volatile u32*>(smallData + DWC_LAST_ERROR_OFFSET);
    volatile s32* const DWC_ERROR_CODE = reinterpret_cast<volatile s32*>(smallData + DWC_ERROR_CODE_OFFSET);
    if (*DWC_LAST_ERROR != 0) OS::Report("DJ: clearing DWC error %d (%d) left by the last session\n", *DWC_LAST_ERROR, *DWC_ERROR_CODE);
    *DWC_LAST_ERROR = 0;
    *DWC_ERROR_CODE = 0;
}

}  // namespace DirectJoin
}  // namespace Pulsar