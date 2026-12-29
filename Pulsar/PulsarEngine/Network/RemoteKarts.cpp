#include <kamek.hpp>
#include <MarioKartWii/Kart/KartLink.hpp>
#include <MarioKartWii/Race/Raceinfo/Raceinfo.hpp>
#include <MarioKartWii/RKNet/RKNetController.hpp>
#include <Network/RemoteKarts.hpp>
#include <Network/RaceSendRate.hpp>

/*
How the other consoles' karts are moved here. Between two packets the game drives such a kart by itself, with the last inputs
it got. When a packet comes, it works out where the kart should be now (the packet's place, moved on by some frames at the packet's speed)
and then moves the shown kart there by 10% of what is missing per frame. Two things in that kept it away from its real place:
-it moved it by 10 units per frame at most, an eighth of a kart's speed. In a turn the shown kart drifts off faster than that, as it turns
 only when the packets say so: it ended up two karts' lengths beside its real place until long after the turn. Now up to 50 units, the limit
 the game has for its stronger way of doing this.
-it moved the packet's place on by the frames since the packet before, whatever the packet's age: with packets every few frames the kart was
 pushed ahead and back with each of them, with one every 20 frames (the game's sending in a full room) not at all. Now by the packet's age:
 the frames a packet usually needs from that console to this one, and those this one came later than usual (or fewer, if it came earlier).
 With high pings that is far: in a turn, straight on would end beside the track, so the kart goes on turning meanwhile (TurnOn).

A packet's age can't be told from its timer alone, as no two consoles' race timers start at the same moment. But each console can say how far the
other's timer is behind its own when its packets come in: in the sum of both, what the timers differ by cancels out, and what stays is the way
there and back. That number goes into the race header's spare bytes (AddPacketAge), which older versions, the game and Retro WFC don't read; from
a console that doesn't send it, the way counts as unknownAge frames.
The step the kart is moved by per frame changes by mostChange units from one frame to the next at most: the game's started and turned around at
full size with a packet, a jump to the eye.
What is usual follows the timers, as a console that can't keep up 60 frames per second falls behind more and more.
With the host's Smooth Netcode off (RaceSendRate.hpp's IsSmoothNetcode) every place here does what the game did: its 10 units, its frames, no packet's age
*/

extern "C" void SetRemoteKartTarget(void* remoteKart, s32 frames); //8058b494 where it should be now, "frames" after its last packet

namespace Pulsar {
namespace Network {

static const s32 unknownAge = 4; //frames: the two consoles' own and some 45 ms of internet between them (the game: 3 at best)
static const s32 mostAge = 18; //300 ms: a kart is not moved on further than that (with 8, a ping of 500 ms had everybody shown 150 ms late)
static const s32 mostFrames = 20; //with what a late packet adds; the game's own limit
static const float mostTurn = 0.06f; //per frame, in radians (200 degrees a second): what changes its way faster than that was hit
static const float straightFrames = 7.0f, turnFrames = 12.0f; //it counts from the first on, fully from the second (TurnOn)
static const float memoryFrames = 45.0f; //how long what is usual remembers
static const float mostChange = 5.0f; //units

//the 3 spare bytes: the mark, the number mixed with ageCheck, the number
static const u8 ageMark = 0xD5; //+1, +2: from a console that asks for fewer packets (GetLoopSlowness, RaceSendRate.cpp)
static const u8 ageCheck = 0x5A;
static const u8 noAgeCheck = 0xA5; //instead of it: there is no number yet, only what the console asks for

//RKNet/RACEDATA.hpp leaves packing on 1 byte switched on (its pack(pop) is inside a comment). Packed, direction and most players' other floats
//are at odd addresses: a console stops with an alignment exception there, Dolphin doesn't (at the start of every online race)
#pragma pack(push, 4)
struct Arrival { //of one player's packets: our frame counter minus the packet's timer, when the game takes it
    s32 usual; //on average, in whole frames: changed only when the average has really moved
    float beyond; //the average minus that
    float growth; //of the average, per frame: above 0 for a console slower than ours
    u8 farOff; //packets in a row that are far from the average
    u8 told; //the same number for our packets there, as that console said last
    bool isKnown;
    bool isTold;
    bool hasDirection;
    Vec3 direction; //of its movement, as its last packet said
};
size_assert(Arrival, 0x20);
static Arrival arrivals[12]; //by player id
struct Step { //what a player's kart was last moved by towards where it should be
    Vec3 step;
    u32 frame;
};
#pragma pack(pop)
static Step lastSteps[12];
static volatile u32 frames = 0;
static s32 timerOffset = 0; //our frame counter minus our own packets' timer
static bool hasTimer = false; //this console races (one that watches has no timer)

//The race's netcode, which can't change while it runs (SetNetcode), and the two numbers of the game's that go with it
static bool isSmooth = true;
static s32 fullFrames = 20; //the game had 3: from the 4th on they count less
static float mostStep = 50.0f; //units per frame a kart is moved by at most, what the game's stronger way has; the game had 10

static volatile u32 framesSinceStart = 0; //volatile: the network thread reads it
u32 GetRaceFrames() { return frames; }
u32 GetFramesSinceStart() { return framesSinceStart; }
static void CountFrame() {
    ++frames;
    const Raceinfo* raceinfo = Raceinfo::sInstance;
    const bool hasStarted = raceinfo != nullptr && raceinfo->timerMgr != nullptr && raceinfo->stage >= RACESTAGE_RACE;
    framesSinceStart = hasStarted ? raceinfo->timerMgr->raceFrameCounter : 0;
}
static RaceFrameHook countFrame(CountFrame);

static void LeaveRace() { framesSinceStart = 0; } //every change of the game's section: the vote after a race, too
static SectionLoadHook leaveRace(LeaveRace);

static void ForgetArrivals() {
    memset(arrivals, 0, sizeof(arrivals));
    memset(lastSteps, 0, sizeof(lastSteps));
    hasTimer = false;
    framesSinceStart = 0;
}
static RaceLoadHook forgetArrivals(ForgetArrivals);

static void SetNetcode() { //the scene's start (System::UpdateContext) came before: the host's choice is known
    isSmooth = IsSmoothNetcode();
    fullFrames = isSmooth ? 20 : 3;
    mostStep = isSmooth ? 50.0f : 10.0f;
}
static RaceLoadHook setNetcode(SetNetcode);

void AddPacketAge(PulRH1& packet, u8 destAid) {
    if(!isSmooth) return; //no ages are worked out, and no console asks for fewer packets than the game sends
    timerOffset = static_cast<s32>(frames - packet.timer);
    hasTimer = true;
    const RKNet::Controller* controller = RKNet::Controller::sInstance;
    for(u32 playerId = 0; playerId < 12; ++playerId) {
        if(controller->aidsBelongingToPlayerIds[playerId] != destAid) continue;
        const bool isKnown = arrivals[playerId].isKnown; //a slow console may have old packets to go through first: it asks for fewer before that
        if(!isKnown && GetLoopSlowness() == 0) return;
        const u8 age = static_cast<u8>(arrivals[playerId].usual - timerOffset);
        packet.unknown_0x25[0] = static_cast<u8>(ageMark + GetLoopSlowness());
        packet.unknown_0x25[1] = age ^ (isKnown ? ageCheck : noAgeCheck);
        packet.unknown_0x25[2] = age;
        return;
    }
}

//The age that console last told of our packets, from the header it came with
static void ReadPacketAge(Arrival& arrival, u8 aid) {
    const RKNet::Controller* controller = RKNet::Controller::sInstance;
    if(aid >= 12) return;
    const u32 buffer = controller->lastReceivedBufferUsed[aid][RKNet::PACKET_RACEHEADER1];
    if(buffer >= 2 || controller->splitReceivedRACEPackets[buffer][aid] == nullptr) return;
    const RKNet::PacketHolder<RKNet::RACEHEADER1Packet>* holder = controller->splitReceivedRACEPackets[buffer][aid]->GetPacketHolder<RKNet::RACEHEADER1Packet>();
    if(holder == nullptr || holder->packet == nullptr || holder->packetSize < sizeof(RKNet::RACEHEADER1Packet)) return;
    const u8* spare = holder->packet->unknown_0x25;
    const u8 check = spare[1] ^ spare[2];
    if(spare[0] < ageMark || spare[0] > ageMark + 2 || (check != ageCheck && check != noAgeCheck)) return;
    SetConsoleSlowness(aid, spare[0] - ageMark);
    if(check == noAgeCheck) return;
    arrival.told = spare[2];
    arrival.isTold = true;
}

//How many frames this packet came later than usual; interval: frames between its timer and the one of the packet before
static s32 GetLateness(Arrival& arrival, s32 arrived, s32 interval) {
    const float passed = static_cast<float>(interval);
    const float expected = arrival.beyond + arrival.growth * passed; //as beyond: from usual on
    const float off = static_cast<float>(arrived - arrival.usual) - expected;
    const bool isFarOff = off > 6.0f || off < -6.0f;
    arrival.farOff = isFarOff ? arrival.farOff + 1 : 0;
    if(!arrival.isKnown || off > 60.0f || off < -60.0f || arrival.farOff >= 3) { //the first one; its console stood still; another way through the internet
        arrival.isKnown = true;
        arrival.farOff = 0;
        arrival.usual = arrived;
        arrival.beyond = 0.0f;
    }
    else {
        const float keep = memoryFrames / (memoryFrames + passed);
        arrival.beyond = expected + (1.0f - keep * keep) * off;
        arrival.growth += (1.0f - keep) * (1.0f - keep) * off / passed;
        if(arrival.growth > 1.0f) arrival.growth = 1.0f;
        if(arrival.growth < -1.0f) arrival.growth = -1.0f;
    }
    s32 moved = 0;
    if(arrival.beyond > 0.75f) moved = static_cast<s32>(arrival.beyond + 0.25f);
    else if(arrival.beyond < -0.75f) moved = -static_cast<s32>(0.25f - arrival.beyond);
    arrival.usual += moved;
    arrival.beyond -= static_cast<float>(moved);
    return arrived - arrival.usual;
}

//Half the way there and back, in frames
static s32 GetUsualAge(const Arrival& arrival) {
    if(!arrival.isTold || !hasTimer) return unknownAge;
    s32 both = static_cast<u8>(static_cast<u8>(arrival.usual - timerOffset) + arrival.told); //the numbers go around at 256, their sum is small
    if(both >= 248) both = 0; //just below 0: two consoles next to each other
    if(both > 120) return unknownAge;
    const s32 age = (both + 1) / 2;
    return age < mostAge ? age : mostAge;
}

//A kart that turns goes on turning while it is moved on: its way is an arc. Where that ends lies straight ahead along the movement when that is turned by
//half of what the kart still turns. How fast it turns comes from the directions of this packet's movement and of the one's before. Only for long ways:
//measured in rooms of 12, with a ping of 400 ms it brings karts a sixth closer, with 160 ms straight on is a little better (the game's own driving
//between the packets turns the kart as well)
static void TurnOn(Vec3& direction, const Vec3& before, s32 interval, s32 age) {
    const float ahead = static_cast<float>(age);
    if(interval > 12 || ahead <= straightFrames) return; //an older beta's few packets: too long ago
    const float along = before.x * direction.x + before.z * direction.z;
    const float across = before.x * direction.z - before.z * direction.x;
    if(along <= 0.0f || across > along || across < -along) return;
    const float tangent = across / along;
    const float turn = (tangent - tangent * tangent * tangent * (1.0f / 3.0f)) / static_cast<float>(interval); //per frame
    if(turn > mostTurn || turn < -mostTurn) return;
    float angle = turn * ahead * (0.5f - ahead * (1.0f / 120.0f)); //the longer ago, the less it can be counted on
    if(ahead < turnFrames) angle *= (ahead - straightFrames) / (turnFrames - straightFrames);
    const float square = angle * angle;
    const float sine = angle * (1.0f - square * (1.0f / 6.0f)), cosine = 1.0f - square * (0.5f - square * (1.0f / 24.0f));
    const float x = direction.x * cosine - direction.z * sine;
    direction.z = direction.x * sine + direction.z * cosine;
    direction.x = x;
}

static void OnPacketTaken(void* remoteKart, s32 interval) {
    if(!isSmooth) {
        SetRemoteKartTarget(remoteKart, interval); //as the game does
        return;
    }
    Vec3& direction = *reinterpret_cast<Vec3*>(static_cast<u8*>(remoteKart) + 0x74); //which way the packet says the kart moves, 1 long
    const Vec3 told = direction;
    s32 age = unknownAge;
    const u8 playerId = reinterpret_cast<const Kart::Link*>(remoteKart)->GetPlayerIdx();
    if(playerId < 12 && interval > 0) {
        Arrival& arrival = arrivals[playerId];
        const u32 timer = *reinterpret_cast<const u32*>(static_cast<const u8*>(remoteKart) + 0x10); //the packet's
        ReadPacketAge(arrival, RKNet::Controller::sInstance->aidsBelongingToPlayerIds[playerId]);
        const s32 lateness = GetLateness(arrival, static_cast<s32>(frames - timer), interval);
        age = GetUsualAge(arrival) + lateness;
        if(age < 0) age = 0;
        if(age > mostFrames) age = mostFrames;
        if(arrival.hasDirection) TurnOn(direction, arrival.direction, interval, age);
        arrival.direction = told;
        arrival.hasDirection = true;
    }
    SetRemoteKartTarget(remoteKart, age);
    direction = told;
}
kmCall(0x80589b9c, OnPacketTaken);

//In the game's function that moves a remote kart towards its place, every frame (8058b9f8): step is this frame's, already taken off what is missing
//(the kart's +0x20). The call this replaces, VEC3_rejUnit, took the part along up out of it: the kart is only moved along the ground
static void SmoothStep(Vec3* dest, const Vec3* step, const Vec3* up, u8* remoteKart) {
    Vec3 now = *step;
    const u8 playerId = reinterpret_cast<const Kart::Link*>(remoteKart)->GetPlayerIdx();
    if(isSmooth && playerId < 12) { //or only what VEC3_rejUnit did, below
        Step& last = lastSteps[playerId];
        if(frames - last.frame > 1) memset(&last.step, 0, sizeof(Vec3)); //it wasn't moved in the frame before
        Vec3 change;
        change.x = now.x - last.step.x;
        change.y = now.y - last.step.y;
        change.z = now.z - last.step.z;
        const float square = change.x * change.x + change.y * change.y + change.z * change.z;
        if(square > mostChange * mostChange) {
            float root = static_cast<float>(__frsqrte(square)); //1 / its length, an estimate made exact enough
            root *= 1.5f - 0.5f * square * root * root;
            root *= 1.5f - 0.5f * square * root * root;
            const float left = 1.0f - mostChange * root; //of the change: stays missing
            change.x *= left;
            change.y *= left;
            change.z *= left;
            now.x -= change.x;
            now.y -= change.y;
            now.z -= change.z;
            Vec3& missing = *reinterpret_cast<Vec3*>(remoteKart + 0x20);
            missing.x += change.x;
            missing.y += change.y;
            missing.z += change.z;
        }
        last.step = now;
        last.frame = frames;
    }
    const float along = now.x * up->x + now.y * up->y + now.z * up->z;
    dest->x = now.x - along * up->x;
    dest->y = now.y - along * up->y;
    dest->z = now.z - along * up->z;
}
asmFunc SmoothStepCall() { //the kart is in r30 there
    ASM(
        nofralloc;
    mr r6, r30;
    b SmoothStep;
        )
}
kmCall(0x8058bb9c, SmoothStepCall);
asmFunc FullFramesCall() { //in place of cmpwi r24, 3: the frames from which on they count less
    ASM(
        nofralloc;
    lis r12, fullFrames@ha;
    lwz r12, fullFrames@l(r12);
    cmpw r24, r12;
    blr;
        )
}
kmCall(0x8058b584, FullFramesCall);
asmFunc MostStepCall() { //in place of lfs f31, 0x18 (r31): the 10.0 of the game's weaker way
    ASM(
        nofralloc;
    lis r12, mostStep@ha;
    lfs f31, mostStep@l(r12);
    blr;
        )
}
kmCall(0x8058bab8, MostStepCall);

}//namespace Network
}//namespace Pulsar
