#include <kamek.hpp>
#include <core/rvl/OS/OS.hpp>
#include <core/egg/Thread.hpp>
#include <MarioKartWii/RKNet/RKNetController.hpp>
#include <PulsarSystem.hpp>
#include <DirectJoin/DirectJoin.hpp>
#include <DirectJoin/DirectJoinUI.hpp>
#include <Network/OnlineMode.hpp>

extern "C" void OSSleepTicks(s64 ticks); //801aaca8

namespace Pulsar {
namespace Network {

static bool isDirectJoinPicked = false;

bool IsDirectJoinSupported() {
    const char region = *reinterpret_cast<const char*>(0x80000003);
    return region == 'P' || region == 'E' || region == 'J';
}

bool IsDirectJoinPicked() { return isDirectJoinPicked; }

void FlushCode(u32 address, u32 size) {
    register u32 offset = 0;
    for(register u32 word = address & ~3; word < address + size; word += 4) {
        asm(dcbf offset, word; sync; icbi offset, word; isync;);
    }
}

static bool IsNetworkDown() {
    RKNet::Controller* controller = RKNet::Controller::sInstance;
    if(controller == nullptr || controller->taskThread == nullptr) return true;
    return !controller->taskThread->isTaskExist() && controller->connectionState == RKNet::CONNECTIONSTATE_SHUTDOWN;
}

//the game only leaves the online sections once it has disconnected, so this doesn't wait in practice: 3 seconds at most
static bool WaitForNetworkDown() {
    for(int i = 0; i < 180 && !IsNetworkDown(); ++i) OSSleepTicks(OS::GetTimerClock() / 60);
    return IsNetworkDown();
}

//Pulsar's own network state, so that nothing of a Retro WFC session is left in a Direct Join one, nor the other way round
static void ClearNetworkState() {
    System* system = System::sInstance;
    if(system == nullptr) return;
    Network::Mgr& netMgr = system->netMgr;
    netMgr.hostContext = 0;
    netMgr.denyType = Network::DENY_TYPE_NORMAL;
    netMgr.deniesCount = 0;
    netMgr.racesPerGP = 3;
    netMgr.region = 0x36B; //Network::Mgr's own start value (Network.hpp)
    netMgr.ownStatusData = 0;
    memset(netMgr.statusDatas, 0, sizeof(netMgr.statusDatas));
    const u32 blockingCount = system->GetInfo().GetTrackBlocking();
    if(netMgr.lastTracks != nullptr) {
        for(u32 i = 0; i < blockingCount; ++i) netMgr.lastTracks[i] = PULSARID_NONE;
    }
    netMgr.curBlockingArrayIdx = 0;
    system->context = 0; //the room's modes (Online TT, KO, worldwide starts...)
    system->UpdateContext();
    //Direct Join's own session and menus (its login gate does the same when the next one starts)
    DirectJoin::Mgr::sInstance.Reset();
    DirectJoin::ResetDirectJoinUIState();
}

bool SetOnlineMode(OnlineMode mode) {
    const bool wantsDirectJoin = mode == ONLINEMODE_DIRECTJOIN;
    if(wantsDirectJoin && !IsDirectJoinSupported()) return false;
    //The payload only comes out of the game's code while the network is down: nothing is running in the code it patched. If the
    //network somehow still isn't down after the wait, the mode stays what it is
    if(!WaitForNetworkDown()) return isDirectJoinPicked == wantsDirectJoin;
    //After a Direct Join session, DWC's error is cleared, fatal ones included: its end can leave a fatal error, which DWC keeps
    //until the game restarts, and the next login (Retro WFC's or Direct Join's) would fail with it (DirectJoin::ClearDWCError)
    if(isDirectJoinPicked) DirectJoin::ClearDWCError();
    ClearNetworkState();
    if(wantsDirectJoin) UnloadRWFCPayload();
    isDirectJoinPicked = wantsDirectJoin;
    return true;
}

}//namespace Network
}//namespace Pulsar
