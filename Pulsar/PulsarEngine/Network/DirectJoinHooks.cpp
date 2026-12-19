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
#include <DirectJoin/DirectJoinUI.hpp>
#include <DirectJoin/DirectJoin.hpp>
#include <core/rvl/DWC/DWCMatch.hpp>
#include <runtimeWrite.hpp>
#include <MarioKartWii/RKNet/RKNetController.hpp>

namespace Pulsar {
namespace Network {


kmRuntimeUse(0x800d1984);
extern "C" void DWC_LoginAsync(wchar_t *miiName, int unk, void *callback, RKNet::Controller *self);

void DirectJoinLoginHook(wchar_t *miiName, int unk, void *callback, RKNet::Controller *self) {
    // Serverless Direct-Join: bring DWC up offline instead of logging in to a server.
    if (Pulsar::DirectJoin::HandleLoginGate()) return;

    // Call original DWC_LoginAsync if DirectJoin is turned off in the settings
    DWC_LoginAsync(miiName, unk, callback, self);
}
kmCall(0x80658cdc, DirectJoinLoginHook);

typedef int (*DWCSetupGameServer_t)(int maxPlayers, void *callback, void *callbackParam,
                                    void *option0, void *option1, void *playerValidCallback,
                                    void *playerUserData, void *userData);
static const DWCSetupGameServer_t DWCSetupGameServer =
    (DWCSetupGameServer_t)kmRuntimeAddr(0x800d1984);

static int DirectJoinHostRoomSetup(int maxPlayers, void *callback, void *callbackParam,
                                   void *option0, void *option1, void *playerValidCallback,
                                   void *playerUserData, void *userData) {
    
    // 1. Execute the native server setup
    const int result = DWCSetupGameServer(maxPlayers, callback, callbackParam, option0, option1,
                                          playerValidCallback, playerUserData, userData);
    
    // 2. Trigger the DirectJoin serverless completion hook
    DirectJoin::OnHostRoomSetup(result != 0);
    
    return result;
}

// Hook the original game's DWC_SetupGameServer calls
kmCall(0x806577a4, DirectJoinHostRoomSetup); // Friend Room
kmCall(0x80659100, DirectJoinHostRoomSetup); // Worldwide
kmCall(0x80659608, DirectJoinHostRoomSetup); // Regional

extern "C" int DWCi_QR2Startup(u32 profileID);

typedef void* ServerBrowser;
extern "C" int ServerBrowserLimitUpdateA(ServerBrowser sb, bool async,
                                   bool disconnectOnComplete,
                                   const unsigned char *basicFields,
                                   int numBasicFields,
                                   const char *serverFilter, int maxServers);

// Bypass QR2 Startup for Hosts
int DirectJoin_QR2Startup(u32 id) {
    if (Pulsar::DirectJoin::Mgr::IsActive()) {
        DWC::MatchControl* mc = DWC::MatchControl::sInstance;
        if (mc != nullptr) mc->profileID = static_cast<int>(id);
        return 0; 
    }
    return DWCi_QR2Startup(id);
}

// Bypass Server Browser for Guests
int DirectJoin_ServerBrowserLimitUpdateA(ServerBrowser sb, bool async,
                                   bool disconnectOnComplete,
                                   const unsigned char *basicFields,
                                   int numBasicFields,
                                   const char *serverFilter, int maxServers) {
    if (Pulsar::DirectJoin::Mgr::IsActive()) return 0;

    return ServerBrowserLimitUpdateA(sb, async, disconnectOnComplete, 
                                     basicFields, numBasicFields, 
                                     serverFilter, maxServers);
}

// Hook the original game's DWCi_QR2Startup calls
kmCall(0x800d0584, DirectJoin_QR2Startup);
kmCall(0x800d413c, DirectJoin_QR2Startup);
kmCall(0x800d5484, DirectJoin_QR2Startup);
kmCall(0x800d56bc, DirectJoin_QR2Startup);
kmCall(0x800d605c, DirectJoin_QR2Startup);
kmCall(0x800d62c0, DirectJoin_QR2Startup);

// Hook the original game's ServerBrowserLimitUpdateA call
kmCall(0x800db908, DirectJoin_ServerBrowserLimitUpdateA);

}  // namespace Network
}  // namespace Pulsar