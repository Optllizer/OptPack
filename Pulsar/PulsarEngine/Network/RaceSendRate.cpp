#include <kamek.hpp>
#include <MarioKartWii/RKNet/RKNetController.hpp>
#include <PulsarSystem.hpp>
#include <Network/RaceSendRate.hpp>
#include <Network/RemoteKarts.hpp>

/*
How often the opponents get this console's packets (positions, item throws and hits).
The network loop calls RKNet::Controller::TrySendNextRACEPacket once per screen refresh (on Retro WFC, WiiLink's patcher calls it from its
own hook in the same place). The game's sent one packet to one opponent, the next one around the room, and only 17 ms after the last one:
a refresh takes 16.7 ms at 60 Hz, so it often was every second refresh. In a room of 12, each opponent got a packet about every 11 to 22
refreshes, 3 to 5 times a second; in between, the game moves the other karts on with their last inputs, and throws and hits wait for the
next packet: karts that jump, items that hit late.
Here every opponent gets one every few refreshes, always at the same distance. Every refresh already builds each opponent's packet with the
latest data (CombineSplitSendPackets); this only sends more of them. The packets are the same, so older versions and the game's own code play
together with it.
How many are possible is up to the network loop, which waits for the Wii's network chip with every packet it sends or gets: in Dolphin 1.5 ms
for one sent and 3 ms for one received, some 400 a second together. The distances below use less than two thirds of that, and more packets
didn't bring the karts any closer (RemoteKarts.cpp makes up for the time between them). A console that still can't keep up (its loop misses half
of the refreshes) sends half as often and asks the others for half as many, and if that isn't enough (it misses four of five), a quarter: in a
full room as many as the game had.
Outside a race and until it starts, half as many do: nobody uses positions there, and a slow console would have them all to go through at the start.
Whoever joins is first connected to the host only. Until it has a connection to this console too (some seconds in a big room), the game's
DWCi_SendUnreliable sends its packets to the host, which sends them on: one more packet for the host to get and one more to send, from everyone
for every newcomer. With six joining a race of six, its loop got up to 440 packets in a second and stood still for as long. So a quarter for those,
as many as the game sent.
The host can turn all this off (Smooth Netcode, IsSmoothNetcode): the game's own function sends then
*/

extern "C" u32 VIGetRetraceCount(void);
extern "C" const void* DWCi_GetGT2Connection(u8 aid); //800d2900 this console's own connection to that one
extern "C" void TrySendNextRACEPacket2nd(); //80657e34 the game's function from its second instruction on

namespace Pulsar {
namespace Network {

static u32 GetRefreshesPerPacket(u32 opponents) {
    if(opponents <= 3) return 2; //30 a second for each
    if(opponents <= 6) return 3; //20
    if(opponents <= 8) return 4; //15
    return 5; //12: 130 packets a second in a full room
}

static volatile u32 loopSlowness = 0; //until this console leaves the room: its next race starts with it
static volatile u8 consoleSlowness[12]; //by aid, until that console leaves

bool IsSmoothNetcode() {
    const System* system = System::sInstance;
    return system == nullptr || (system->netMgr.hostContext & (1 << PULSAR_GAMENETCODE)) == 0;
}

u32 GetLoopSlowness() { return loopSlowness; }
void SetConsoleSlowness(u8 aid, u32 slowness) { if(aid < 12) consoleSlowness[aid] = static_cast<u8>(slowness); }

//The network thread, once per pass: every 2 s, how many refreshes the loop had no pass for. Only while the race itself goes on (slowly, too):
//while something loads, the network thread has to wait anyway. And only while nobody joins or leaves: connecting a newcomer keeps any loop busy
static void CheckLoop(u32 retraces, u32 targets) {
    static u32 passes = 0, startRetraces = 0, startFrames = 0, startTargets = 0, askedAt = 0;
    ++passes;
    const u32 refreshes = retraces - startRetraces;
    if(refreshes < 120 && targets == startTargets) return;
    const u32 raceFrames = GetRaceFrames();
    const bool isRacing = targets == startTargets && (raceFrames - startFrames) * 2 > refreshes;
    //a second time only once the first has had its effect: the others hear of it from the race's start on (they don't use packets before), and what
    //had piled up until then has to be gone through
    if(isRacing && loopSlowness == 0 && passes * 2 < refreshes) {
        loopSlowness = 1;
        askedAt = raceFrames;
    }
    else if(isRacing && loopSlowness == 1 && passes * 5 < refreshes && GetFramesSinceStart() > 480 && raceFrames - askedAt > 480) loopSlowness = 2;
    startRetraces = retraces;
    startFrames = raceFrames;
    startTargets = targets;
    passes = 0;
}

//The game's TrySendNextRACEPacket, whose first instruction the branch to SendRACEPackets took
asmFunc SendRACEPacketsOfGame(RKNet::Controller* self) {
    ASM(
        nofralloc;
    stwu r1, -0x30 (r1);
    b TrySendNextRACEPacket2nd;
        )
}

//By the refreshes, not by the passes: a loop that has fallen behind still gives each opponent its packet in the next pass, and with it what it asks for
static void SendRACEPackets(RKNet::Controller* self) {
    static u32 lastTurns[12];
    const u32 retraces = VIGetRetraceCount();
    const RKNet::ControllerSub& sub = self->subs[self->currentSub];
    const u32 targets = sub.availableAids & ~(1 << sub.localAid);
    CheckLoop(retraces, targets);
    u32 opponents = 0;
    for(u32 aids = targets; aids != 0; aids >>= 1) opponents += aids & 1;
    if(opponents == 0) loopSlowness = 0;
    if(!IsSmoothNetcode()) {
        for(u32 aid = 0; aid < 12; ++aid) if((targets & (1 << aid)) == 0) consoleSlowness[aid] = 0;
        SendRACEPacketsOfGame(self);
        return;
    }
    const u32 distance = GetRefreshesPerPacket(opponents);
    u32 least = loopSlowness; //halvings of the rate, for everyone
    if(least == 0 && GetFramesSinceStart() == 0) least = 1;
    u32 slot = 0;
    for(u32 aid = 0; aid < 12; ++aid) {
        if((targets & (1 << aid)) == 0) {
            consoleSlowness[aid] = 0;
            continue;
        }
        u32 halvings = consoleSlowness[aid];
        if(halvings < least) halvings = least;
        if(halvings < 2 && DWCi_GetGT2Connection(aid) == nullptr) halvings = 2; //it goes by way of the host
        const u32 turn = (retraces + slot) / (distance << halvings); //a new one every "distance" refreshes, not for everyone at once
        ++slot;
        if(turn == lastTurns[aid]) continue;
        lastTurns[aid] = turn;
        self->SendAidNextRACEPacket(aid);
    }
}
kmBranch(0x80657e30, SendRACEPackets); //all of TrySendNextRACEPacket

}//namespace Network
}//namespace Pulsar
