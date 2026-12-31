#include <PulsarSystem.hpp>
#include <Dolphin/DolphinIOS.hpp>
#include <core/System/SystemManager.hpp>
#include <MarioKartWii/Race/RaceInfo/RaceInfo.hpp>
#include <MarioKartWii/RKNet/RKNetController.hpp>
#include <MarioKartWii/System/ElineManager.hpp>

namespace Dolphin {

extern "C" u32 current_time();

void getRTCTimeInMs(u32& out) {
    u32 currentTimeStamp;
    bool isDolphin = Dolphin::IsEmulator();
    if (isDolphin) {
        Dolphin::GetElapsedTime(currentTimeStamp);
    }

    if (!isDolphin || currentTimeStamp == 0) {
        currentTimeStamp = current_time();
    }

    out = currentTimeStamp;
}

static u32 raceStartTime = 0;
static bool hasClock = false;  // NoteOwnClock has begun in this race

static vu32 s_behind = 0;  // written here, read by the network thread as well
u32 GetMillisecondsBehind() {
    return s_behind;
}

static void NoteOwnClock(u32 currentTime, bool isStart) {
    static u32 startDistance = 0;
    if (!Dolphin::IsEmulator())
        return;
    const u32 distance = currentTime - static_cast<u32>(OS::TicksToMilliseconds(OS::GetTime()));
    if (isStart)
        startDistance = distance - s_behind;  // goes on from where the last race left it
    s_behind = distance - startDistance;
}

void EveryFrame(ElineMgr* _this) {
    _this->Update();

    RKNet::Controller* controller = RKNet::Controller::sInstance;
    if (!controller || controller->roomType == RKNet::ROOMTYPE_NONE) {
        return;
    }

    // From the race's first frame on: the consoles measure the ways between them in the countdown already
    u32 currentTime;
    getRTCTimeInMs(currentTime);
    NoteOwnClock(currentTime, !hasClock);
    hasClock = true;

    if (Raceinfo::sInstance->timerMgr->raceFrameCounter == 0) {
        return;
    }

    if (raceStartTime == 0)
        raceStartTime = currentTime;

    u32 expectedNumberOfRaceFrames = (u32)((currentTime - raceStartTime) / SystemManager::sInstance->frameDuration);
    if (Raceinfo::sInstance->timerMgr->raceFrameCounter < expectedNumberOfRaceFrames) {
        OS::Report("Detected frame lag, applied a %d frame correction\n", expectedNumberOfRaceFrames - Raceinfo::sInstance->timerMgr->raceFrameCounter);
        Raceinfo::sInstance->timerMgr->raceFrameCounter = expectedNumberOfRaceFrames;
    }
}

void InitNewRace(RacedataScenario* scenario) {
    scenario->UpdateFromPrevRace();
    raceStartTime = 0;
    hasClock = false;
    OS::Report("New race started\n");
}

kmCall(0x8052fbd8, InitNewRace);
kmCall(0x80533240, EveryFrame);

} // namespace Pulsar