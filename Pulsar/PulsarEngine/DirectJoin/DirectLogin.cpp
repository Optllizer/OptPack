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
#include <MarioKartWii/RKSYS/RKSYSMgr.hpp>
#include <core/rvl/DWC/DWCCore.hpp>
#include <core/rvl/DWC/DWCMatch.hpp>
#include <core/rvl/OS/OS.hpp>

// Server-free DWC startup (the socket half of DWCi_GPConnectCallback's post-login tail).
// Internally guarded (no-op if the socket already exists). QR2 is deliberately NOT
// started: its master heartbeat can't complete serverless, and the resulting "no
// challenge" error force-closes live matchmaking after ~40s (all DWC-internal QR2Startup
// callsites are gated in UI/PlayerCount.cpp's hook_QR2Startup for the same reason).
extern "C" int DWCi_GT2Startup(void);  // creates + binds the GT2 UDP socket, no server

namespace Pulsar {
namespace DirectJoin {

// The gate for the whole feature: a license that has logged in at least once holds a
// real GameSpy profile id in its saved DWC user data. We reuse it as our identity so
// direct rooms keep real PIDs (kick lists and name display keep working) and we never
// synthesize an identity for someone who was never online.
static const RKSYS::LicenseMgr* GetCurrentLicense() {
    RKSYS::Mgr* rksys = RKSYS::Mgr::sInstance;
    if (rksys == nullptr) return nullptr;
    const s32 id = rksys->curLicenseId;
    if (id < 0 || id >= 4) return nullptr;
    return &rksys->licenses[id];
}
/*
bool Mgr::HasEstablishedProfile() {
    const RKSYS::LicenseMgr* license = GetCurrentLicense();
    if (license == nullptr) return false;
    return license->dwcAccUserData.gsProfileId != 0;
}*/

u32 Mgr::GetSavedProfileId() {
    const RKSYS::LicenseMgr* license = GetCurrentLicense();
    if (license == nullptr) return 0;
    return static_cast<u32>(license->dwcAccUserData.gsProfileId);
}

// Not in the pack this comes from. The number the room server knows this game by (DirectJoinServer/djserver.py, "Whose room is it"). Our
// profile id can't be that: everybody we play with reads it from our packets, and the server took any packet that carried it for ours.
// The token goes to the room server and nowhere else. It is made once and kept until the game is closed, so that a room opened again
// after leaving one is still ours there. It is made of what nobody else knows: the clock's ticks now and at earlier moments the player
// chose (StirServerToken), DWC's random numbers (which start from this console's network card's number and the clock), and the
// license's saved account numbers.
static u32 s_serverToken = 0;
static u32 s_tokenSalt = 0;

static u32 Mix(u32 h) {  // MurmurHash3's last step: every bit that goes in changes every bit that comes out
    h ^= h >> 16;
    h *= 0x85EBCA6B;
    h ^= h >> 13;
    h *= 0xC2B2AE35;
    h ^= h >> 16;
    return h;
}

void Mgr::StirServerToken() {
    s_tokenSalt = Mix(s_tokenSalt ^ static_cast<u32>(OS::GetTime()));
}

u32 Mgr::ServerToken() {
    if (s_serverToken == 0) {
        const u64 time = OS::GetTime();
        u32 h = Mix(s_tokenSalt ^ static_cast<u32>(time));
        h = Mix(h ^ static_cast<u32>(time >> 32));
        h = Mix(h ^ DWC::DWCi_GetMathRand32(0xFFFFFFFF));
        const RKSYS::LicenseMgr* license = GetCurrentLicense();
        if (license != nullptr) {
            const u32* words = reinterpret_cast<const u32*>(&license->dwcAccUserData);
            for (u32 i = 0; i < sizeof(DWC::AccUserData) / sizeof(u32); ++i) h = Mix(h ^ words[i]);
        }
        s_serverToken = h != 0 ? h : 1;
    }
    return s_serverToken;
}

/*
Brings DWC online with NO server. By the time this runs, ConnectToWFC has already done its
local init (SOStartup, InitFriendsMatch, recv buffers, callbacks) on the net thread, so
FriendsMatchControl exists. Idempotent: called every frame until the socket is up.

The host binds a fixed port (HOST_PORT_BASE + portVariant, via the DWCi_GetMathRand32 hook
in DirectTransport.cpp) so the join code can predict it. A failed bind (port already in
use, e.g. two Dolphin instances) leaves the socket null; we advance the variant and retry.
*/
bool Mgr::BringUpDwcOffline() {
    DWC::FriendsMatchControl* fmc = DWC::FriendsMatchControl::sInstance;
    if (fmc == nullptr) return false;

    const u32 pid = GetSavedProfileId();

    if (fmc->gt2Socket == nullptr) {
        DWCi_GT2Startup();
        if (fmc->gt2Socket == nullptr) {
            if (mode == MODE_HOST) {
                if (portVariant + 1 < HOST_PORT_VARIANTS) {
                    ++portVariant;
                    OS::Report("DJ: port in use, trying variant %d\n", portVariant);
                    return false;
                }
                OS::Report("DJ: all fixed ports in use\n");
            }
            return false;
        }
    }
    localPort = fmc->gt2Socket->port;
    lanIp = Net::GetLanIp();

    fmc->state = DWC::DWC_STATE_ONLINE;
    fmc->profileID = pid;
    
    DWC::MatchControl* mc = DWC::MatchControl::sInstance;
    if (mc != nullptr) mc->profileID = static_cast<int>(pid);

    InstallSocketTap();
    return tapInstalled;
}

}  // namespace DirectJoin
}  // namespace Pulsar
