#include <kamek.hpp>
#include <Dolphin/DolphinIOS.hpp>
#include <Network/RaceLink.hpp>
#include <Network/RaceSocket.hpp>
#include <MarioKartWii/Kart/KartManager.hpp>
#include <MarioKartWii/RKNet/RKNetController.hpp>
#include <MarioKartWii/Race/RaceData.hpp>
#include <MarioKartWii/Race/RaceInfo/RaceInfo.hpp>
#include <core/rvl/mtx/mtx.hpp>
#include <core/rvl/OS/OS.hpp>
#include <PulsarSystem.hpp>

/*
Who gets this console's race packets, and when: patchzyy's for Retro Rewind (github.com/Retro-Rewind-Team/rr-pulsar, branch p2p-lag, GPL-3.0); from
Luminous Redux as changed there, in the place of its own earlier Network/RaceSendRate.cpp.
The game sends one packet to one opponent in a pass of its network loop, the next one around the room: in a room of 12, each got 3 to 5 a second.
Here RacePacer.hpp shares out as many as the console and the connections can take. Added in Luminous Redux: battles, where the distance between two karts
tells who is near; consoles that watch the race (a worldwide's newcomer) or have finished it; and thrown items and hits, which everybody
gets early.
Outside of a race every opponent gets a packet at even distances, twice as many as the game sends: votes and the room's messages go by them.
All times are real ones: on a Dolphin that can't keep up, the console's clock runs slow as well (Dolphin/DolphinLag.cpp).
Whoever joins is first connected to the host only. Until it has a connection to this console too (some seconds in a big room), the game's
DWCi_SendUnreliable sends its packets to the host, which sends them on: one more packet for the host to get and one more to send, from everyone
for every newcomer. With six joining a race of six, its loop once got up to 440 packets in a second and stood still for as long. So only few for those.
The host can turn all this off (Smooth Netcode, IsSmoothNetcode): the game's own function sends then
*/

extern "C" u32 VIGetRetraceCount(void);
extern "C" const void *DWCi_GetGT2Connection(u8 aid);  // 800d2900 this console's own connection to that one
extern "C" void TrySendNextRACEPacket2nd();  // 80657e34 the game's function from its second instruction on

namespace Pulsar {
namespace Network {

static const float MAX_RATE = 150.0f;  // packets per second to all peers together
static const float START_RATE_WII = 32.0f;  // like the game, grows while the console keeps up
static const float START_RATE_PC = 60.0f;
static const float DEFAULT_LAP_SECONDS = 40.0f;
static const float UNITS_PER_SECOND = 4800.0f;  // a kart at full speed
static const float ONLOOKER_WEIGHT = 0.3f;  // for who has finished or only watches: they see everybody, but nobody has to race them
static const u32 COUNTDOWN_FRAMES = 240;
static const float STALL_FRAMES = 1.7f;  // a frame that took so many times as long as usual
static const u32 STATE_NOT_RACING = 0x12;  // of a RaceinfoPlayer: finished, disconnected

// Written on the game thread, read on the net thread.
static volatile bool s_isRacing = false;
static vu32 s_raceTick = 0;
static float s_weights[12];

static RacePacer s_pacer;
static bool s_isPacing = false;
static vu32 s_liveLatency[12];  // one word per aid, read by the game thread
static vu32 s_olderVersions = 0;  // the same, a bit per aid
static vu32 s_ownSlowness = 0;
static float s_ownPace = 1.0f;  // game thread only
static vu32 s_stalls = 0;  // how often this console stood still for a moment

bool IsSmoothNetcode() {
    const System *system = System::sInstance;
    return system == nullptr || (system->netMgr.hostContext & (1 << PULSAR_GAMENETCODE)) == 0;
}

static float GetLapSeconds(const Raceinfo &raceinfo, u32 playerCount) {
    float lead = 0.0f;
    for (u32 playerId = 0; playerId < playerCount; ++playerId) {
        if (raceinfo.players[playerId]->raceCompletion > lead)
            lead = raceinfo.players[playerId]->raceCompletion;
    }
    const float seconds = static_cast<float>(raceinfo.raceFrames - COUNTDOWN_FRAMES) / 60.0f;
    if (raceinfo.raceFrames < COUNTDOWN_FRAMES || seconds < 15.0f || lead < 1.1f)
        return DEFAULT_LAP_SECONDS;
    const float lapSeconds = seconds / (lead - 1.0f);
    if (lapSeconds < 15.0f)
        return 15.0f;
    return lapSeconds > 120.0f ? 120.0f : lapSeconds;
}

// How far apart two players are, in seconds. On the way around the course, where lapped karts are on the same piece of road...
static float GetRaceGap(const RaceinfoPlayer &a, const RaceinfoPlayer &b, u32 lapCount, float lapSeconds) {
    float gap = a.raceCompletion - b.raceCompletion;
    if (gap < 0.0f)
        gap = -gap;
    if (lapCount > 1 && gap < 100.0f) {
        gap -= static_cast<float>(static_cast<s32>(gap));
        if (gap > 0.5f)
            gap = 1.0f - gap;
    }
    return gap * lapSeconds;
}

// ...and straight across the arena in a battle.
static float GetBattleGap(u32 a, u32 b) {
    const Kart::Manager *manager = Kart::Manager::sInstance;
    if (manager == nullptr || manager->players == nullptr || manager->players[a] == nullptr || manager->players[b] == nullptr)
        return 1.0f;
    const Vec3 &from = manager->players[a]->GetPosition();
    const Vec3 &to = manager->players[b]->GetPosition();
    Vec distance;
    distance.x = to.x - from.x;
    distance.y = to.y - from.y;
    distance.z = to.z - from.z;
    return MTX::PSVECMag(&distance) / UNITS_PER_SECOND;
}

static void UpdateWeights(const RKNet::Controller &controller, const Raceinfo &raceinfo, const RacedataScenario &scenario) {
    const u32 playerCount = scenario.playerCount < 12 ? scenario.playerCount : 12;
    const u32 localAid = controller.subs[controller.currentSub].localAid;
    const bool isBattle = scenario.settings.gamemode == MODE_PUBLIC_BATTLE || scenario.settings.gamemode == MODE_PRIVATE_BATTLE;
    const float lapSeconds = isBattle ? 0.0f : GetLapSeconds(raceinfo, playerCount);
    float weights[12];
    for (u32 aid = 0; aid < 12; ++aid) weights[aid] = 0.0f;

    bool isLocalRacing = false;
    for (u32 localId = 0; localId < playerCount; ++localId) {
        const RaceinfoPlayer &local = *raceinfo.players[localId];
        if (controller.aidsBelongingToPlayerIds[localId] != localAid || (local.stateFlags & STATE_NOT_RACING))
            continue;
        isLocalRacing = true;
        for (u32 playerId = 0; playerId < playerCount; ++playerId) {
            const RaceinfoPlayer &player = *raceinfo.players[playerId];
            const u32 aid = controller.aidsBelongingToPlayerIds[playerId];
            if (aid >= 12 || aid == localAid || (player.stateFlags & STATE_NOT_RACING))
                continue;
            const float gap = isBattle ? GetBattleGap(localId, playerId) : GetRaceGap(local, player, scenario.settings.lapCount, lapSeconds);
            float weight = 1.0f / (1.0f + gap * gap);
            if (weight < PACER_MIN_WEIGHT)
                weight = PACER_MIN_WEIGHT;
            if (weight > weights[aid])
                weights[aid] = weight;
        }
    }
    for (u32 aid = 0; aid < 12; ++aid) {
        if (!isLocalRacing)
            s_weights[aid] = 1.0f;
        else
            s_weights[aid] = weights[aid] > 0.0f ? weights[aid] : ONLOOKER_WEIGHT;
    }
}

static u32 ReadMilliseconds() {
    return static_cast<u32>(OS::TicksToMilliseconds(OS::GetTime())) + Dolphin::GetMillisecondsBehind();
}

// For the network thread only: never goes back
static u32 GetMilliseconds() {
    static u32 last = 0;
    const u32 now = ReadMilliseconds();
    if (static_cast<s32>(now - last) > 0 || last - now > 1000)
        last = now;
    return last;
}

// Over the last second. A single longer stop hardly counts: after it, all goes on as before
static void UpdateOwnPace(u32 raceFrames) {
    static u32 lastFrame = 0;
    static u32 lastTime = 0;
    static u32 lastBehind = 0;
    const u32 behind = Dolphin::GetMillisecondsBehind();
    const u32 now = ReadMilliseconds();
    const s32 passed = now - lastTime;
    if (raceFrames != lastFrame + 1) {
        s_ownPace = 1.0f;
    } else {
        const float frames = 0.06f * static_cast<float>(passed < 0 ? 0 : (passed < 50 ? passed : 50)) * s_ownPace;
        // Only a clock that had to be corrected was wrong meanwhile. A Wii that skips a drawing makes such long frames all the time, with the right clock
        if (frames > STALL_FRAMES && static_cast<s32>(behind - lastBehind) > 5)
            ++s_stalls;
        s_ownPace += (1.0f - frames) * (1.0f / 60.0f);
    }
    lastFrame = raceFrames;
    lastTime = now;
    lastBehind = behind;
}

static void UpdateRaceState() {
    const RKNet::Controller *controller = RKNet::Controller::sInstance;
    const Raceinfo *raceinfo = Raceinfo::sInstance;
    const RacedataScenario &scenario = Racedata::sInstance->racesScenario;
    if (controller == nullptr || raceinfo == nullptr || scenario.settings.gamemode < MODE_PRIVATE_VS || scenario.settings.gamemode > MODE_PRIVATE_BATTLE
      || scenario.settings.gametype == GAMETYPE_ONLINE_SPECTATOR || (raceinfo->stage != RACESTAGE_COUNTDOWN && raceinfo->stage != RACESTAGE_RACE)) {
        s_isRacing = false;
        return;
    }
    UpdateOwnPace(raceinfo->raceFrames);
    UpdateWeights(*controller, *raceinfo, scenario);
    s_raceTick = OS::GetTick();
    s_isRacing = true;
}
static RaceFrameHook updateRaceState(UpdateRaceState);

static bool IsRelayed(u32 aid) {
    return DWCi_GetGT2Connection(static_cast<u8>(aid)) == nullptr;
}

// Outside of a race, and for a console that watches one: to 3 opponents 15 packets a second each, to 11 of them 6
static void SendEvenly(RKNet::Controller *controller, u32 peers) {
    static u32 lastTurns[12];
    u32 count = 0;
    for (u32 aids = peers; aids != 0; aids >>= 1) count += aids & 1;
    const u32 distance = count <= 3 ? 4 : (count <= 6 ? 6 : (count <= 8 ? 8 : 10));  // refreshes
    const u32 retraces = VIGetRetraceCount();
    u32 slot = 0;
    for (u32 aid = 0; aid < 12; ++aid) {
        if (!(peers & (1 << aid)))
            continue;
        const u32 turn = (retraces + slot) / (IsRelayed(aid) ? distance * 2 : distance);  // not for everyone at once
        ++slot;
        if (turn == lastTurns[aid])
            continue;
        lastTurns[aid] = turn;
        controller->SendAidNextRACEPacket(aid);
    }
}

struct PacerLink {
    bool IsEmpty(u32 aid) const {
        return this->controller->fullSendPackets[aid]->packetSize == 0;
    }
    bool Send(u32 aid, RaceTrailer &trailer) {
        return RaceLink::Send(*this->controller, aid, trailer);
    }
    RKNet::Controller *controller;
};

float GetLiveLatency(u32 aid) {
    const u32 snapshot = aid < 12 ? s_liveLatency[aid] : 0;
    return snapshot ? RaceLatency::Read(snapshot, ReadMilliseconds()) : 0.0f;
}

float GetOwnPace() {
    return s_ownPace > 0.97f && s_ownPace < 1.03f ? 1.0f : s_ownPace;
}

bool IsOlderVersion(u32 aid) {
    return aid < 12 && (s_olderVersions & (1 << aid)) != 0;
}

u32 GetOwnSlowness() {
    return s_ownSlowness;
}

static void CheckStall(u32 now) {
    static u32 seen = 0;
    const u32 stalls = s_stalls;
    if (stalls != seen)
        s_pacer.OnStall(now);
    seen = stalls;
}

void OnRaceTrailer(u32 aid, const RaceTrailer &trailer) {
    s_olderVersions &= ~(1 << aid);
    if (!s_isPacing)
        return;
    const u32 now = GetMilliseconds();
    CheckStall(now);
    s_pacer.OnTrailer(aid, trailer, now);
}

void OnPlainRacePacket(u32 aid, u32 slowness) {
    s_olderVersions |= 1 << aid;
    if (s_isPacing)
        s_pacer.OnPlainPacket(aid, slowness, GetMilliseconds());
}

static bool CanPace(u32 peers) {
    const u32 raceTick = s_raceTick;  // before the clock, it may be written at any time
    // The timeout covers a race that is left without another race frame.
    return peers != 0 && s_isRacing && OS::GetTick() - raceTick <= OS::GetTimerClock() / 2;
}

// The game's TrySendNextRACEPacket, whose first instruction the branch to SendRACEPackets took
asmFunc SendRACEPacketsOfGame(RKNet::Controller *controller) {
    ASM(
        nofralloc;
        stwu r1, -0x30(r1);
        b TrySendNextRACEPacket2nd;
    )
}

static void SendRACEPackets(RKNet::Controller *controller) {
    if (!IsSmoothNetcode()) {  // the host turned it off: the game's own sending
        const RKNet::ControllerSub &sub = controller->subs[controller->currentSub];
        if (s_isPacing) {
            for (u32 aid = 0; aid < 12; ++aid) s_liveLatency[aid] = 0;
        }
        s_isPacing = false;
        RaceSocket::SetRacing(CanPace(sub.availableAids & 0xFFF & ~(1 << sub.localAid)));
        SendRACEPacketsOfGame(controller);
        return;
    }
    if (!RaceLink::HasNewFrame())
        return;
    const RKNet::ControllerSub &sub = controller->subs[controller->currentSub];
    const u32 peers = sub.availableAids & 0xFFF & ~(1 << sub.localAid);
    const bool wasPacing = s_isPacing;
    s_isPacing = CanPace(peers);
    RaceSocket::SetRacing(s_isPacing);
    if (!s_isPacing) {
        if (wasPacing) {
            for (u32 aid = 0; aid < 12; ++aid) s_liveLatency[aid] = 0;
        }
        SendEvenly(controller, peers);
        return;
    }

    const u32 now = GetMilliseconds();
    if (!wasPacing) {
        s_pacer.Reset(Dolphin::IsEmulator() ? START_RATE_PC : START_RATE_WII, MAX_RATE, now);
        RaceSocket::TakeRefusedSends();
    }
    CheckStall(now);  // before Advance keeps what this pass has seen, if nothing came in
    if (RaceSocket::TakeRefusedSends() > 1)
        s_pacer.SetOverloaded();
    if (RaceLink::TakeUrgent())
        s_pacer.SetUrgent(s_weights);
    if (RaceLink::TakeEvent())
        s_pacer.SetUrgentForAll();
    u32 relayed = 0;
    for (u32 aid = 0; aid < 12; ++aid) {
        if ((peers & (1 << aid)) && IsRelayed(aid))
            relayed |= 1 << aid;
    }
    s_pacer.SetRelayed(relayed);
    s_pacer.Advance(now, peers, sub.localAid == sub.hostAid ? peers : 1 << sub.hostAid, s_weights);
    for (u32 aid = 0; aid < 12; ++aid) s_liveLatency[aid] = (peers & (1 << aid)) ? s_pacer.GetLink(aid).latency.GetSnapshot(now) : 0;

    s_ownSlowness = s_pacer.GetSlowness();

    PacerLink link;
    link.controller = controller;
    s_pacer.Send(link, now);
}
kmBranch(0x80657e30, SendRACEPackets);  // all of TrySendNextRACEPacket

}  // namespace Network
}  // namespace Pulsar
