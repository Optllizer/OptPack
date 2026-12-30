#include <kamek.hpp>
#include <runtimeWrite.hpp>
#include <MarioKartWii/Kart/KartLink.hpp>
#include <MarioKartWii/Kart/KartPointers.hpp>
#include <MarioKartWii/Race/RaceData.hpp>
#include <MarioKartWii/Race/RaceInfo/RaceInfo.hpp>
#include <MarioKartWii/RKNet/RKNetController.hpp>
#include <Network/RaceLink.hpp>
#include <Network/RemoteKarts.hpp>

/*
How the other consoles' karts are moved here. Between two packets the game drives such a kart by itself, with the last inputs it got. When a packet
comes, it works out where the kart should be and moves the shown one there by 10% of what is missing per frame, 10 units at most, an eighth of a
kart's speed: in a turn the shown kart drifted off faster than that and was two karts' lengths beside its real place until long after it.
Here it is patchzyy's way of doing this for Retro Rewind (github.com/Retro-Rewind-Team/rr-pulsar, branch p2p-lag, GPL-3.0): a kart is led
to where its owner is by now, not to where the packet left it. How long the packet was on its way is measured in the race (RacePacer.hpp), the owner's
speed and turn say how far it has got since, and the shown kart takes over the speed and direction at once and the distance bit by bit.
Luminous Redux's own part, from its earlier netcode and from measuring both in rooms of 2 to 12 with pings from 10 to 680 ms:
- a way of up to 370 ms is made up for, not 230: with high pings karts were shown late;
- the place is moved on by the game's own function, which follows the road and stays out of walls; and the longer ago a turn was seen, the less it
  counts, as a kart that was led on in full circle swung out behind turns;
- a kart that was hit goes on being led to its place, and one that is let go of on a boost ramp is so gently: both were jumps to the eye;
- a console that can't keep up makes fewer frames than the others: its karts drive slower here, and the others' karts faster there;
- battles, and for consoles that only watch a race.
With the host's Smooth Netcode off (RaceLink.hpp's IsSmoothNetcode) every place here does what the game did
*/

kmRuntimeUse(0x8058b494);
kmRuntimeUse(0x8058b9f8);

namespace Pulsar {
namespace Network {

#pragma pack(push, 4)  // RKNet/RACEDATA.hpp leaves 1-byte packing on: floats at odd addresses stop a real console
class KartNetReceiver : public Kart::Link {
public:
    u8 unknown_0xc[0x10 - 0xc];
    u32 packetTimer;  // 0x10 raceFrames of the sender
    u32 prevPacketTimer;  // 0x14
    s32 packetGap;  // 0x18
    s32 framesSincePacket;  // 0x1c
    Vec positionDelta;  // 0x20 what is left to blend in
    Quaternion rotationDelta;  // 0x2c from the kart's rotation to the packet's, the game blends it in
    Vec targetPosition;  // 0x3c
    float rotationProgress;  // 0x48
    float speedDelta;  // 0x4c
    float lastDistance;  // 0x50
    u8 unknown_0x54[0x68 - 0x54];
    Vec position;  // 0x68
    Vec direction;  // 0x74
    float speed;  // 0x80
    float softSpeedLimit;  // 0x84
    float driftAngle;  // 0x88
    Quaternion rotation;  // 0x8c
    u8 unknown_0x9c[0xa6 - 0x9c];
    u16 state;  // 0xa6 0x400 respawning
};
size_assert(KartNetReceiver, 0xa8);

struct RemoteTrack {
    // Clock
    bool hasClock;
    u32 firstFrame;
    u32 lastFrame;
    u32 windowFrame;
    u32 windowTimer;
    float rate;  // frames of the sender in one of this console: not 1 when one of them can't keep up
    float delay;  // average, follows a slow or hitching console
    float startDelay;  // smallest of the first frames
    float liveLatency;  // frames, 0 while using the start estimate
    float lastOff;  // the last packet's delay against the average
    u8 farOff;  // packets in a row that were far from it
    bool isTold;
    float told;  // frames there and back, by the earlier netcode's number and ours (ReadPacketAge)
    float jump;  // from the one before them to the first of them

    // Motion
    bool isMoving;
    Vec packetDirection;
    Vec positionError;  // what is left to blend in
    Vec velocityError;
    Vec correction;  // what the kart was moved by last
    float packetHeight;
    float heightError;
    float lift;
    float turn;  // per frame, average
    float gain;
    Vec moved;  // by all corrections so far
    u32 bulletFrames;
    u32 pathFrame;
};
#pragma pack(pop)
static RemoteTrack tracks[12];

// The race's netcode, which can't change while it runs (SetNetcode), and the game's number that goes with it
static bool isSmooth = true;
static s32 fullFrames = 20;  // the game had 3: from the 4th on they count less
static void SetNetcode() {
    isSmooth = IsSmoothNetcode();
    fullFrames = isSmooth ? 20 : 3;
}
static RaceLoadHook setNetcode(SetNetcode);
static const u32 PATH_FRAMES = 32;  // MAX_AGE and 2 more
static Vec paths[12][PATH_FRAMES];  // where each kart would have been without the corrections, by frame

typedef void (*SetTargetFn)(KartNetReceiver *receiver, s32 frames);
typedef void (*AdjustFn)(KartNetReceiver *receiver);

static const u32 START_FRAMES = 90;
static const u32 WINDOW_FRAMES = 60;
static const float DELAY_FRAMES = 60.0f;
static const float FAR_OFF = 6.0f;
static const float JUMP = 4.0f;
static const float STANDSTILL = 60.0f;
static const float MIN_RATE = 0.3f;
static const float MAX_RATE = 2.0f;
static const s32 MAX_TARGET_FRAMES = 20;  // the game's function goes no further
static const s32 MAX_TURN_GAP = 45;
static const float MIN_LATENCY = 1.0f;
static const float MAX_LATENCY = 22.0f;
static const float USUAL_LATENCY = 6.0f;
static const float WATCHING_LATENCY = 2.0f;  // no kart of its own to compare with: a little late, but as they really drove
static const float TOLD_FRAMES = 0.7f;  // too many in what the earlier netcode tells (ReadPacketAge). Measured: with 0 its karts are 10 to 13 ms early at any ping, with 0.5 to 0.9 in place
static const float WAITING_FRAMES = 0.4f;  // for the next frame, at both ends together. Measured: with 0.4 the karts are neither early nor late, with 1 a sixth further off
static const float MAX_AGE = 30.0f;
static const float MAX_TURN = 0.06f;  // per frame, in radians: what changes its way faster than that was hit
static const float MAX_ANGLE = 1.0f;
static const float TURN_MEMORY = 6.0f;  // frames the turn is averaged over
static const float TURN_FADE = 1.0f / 60.0f;  // how much less it counts for each frame it is ago
static const float GAIN = 0.12f;  // of the distance per frame, for a packet up to NEAR_AGE old
static const float GAIN_FAR = 0.11f;  // for one that is FAR_AGE old: less is known of where the kart is by now
static const float NEAR_AGE = 6.0f;
static const float FAR_AGE = 20.0f;
static const float VELOCITY_DECAY = 0.93f;
static const float MAX_CORRECTION = 50.0f;
static const float MAX_CORRECTION_CHANGE = 4.0f;
static const float HEIGHT_GAIN = 0.1f;
static const float MAX_HEIGHT_CORRECTION = 15.0f;
static const float MAX_LIFT_CHANGE = 3.0f;
static const float MAX_CLIMB = 60.0f;

static inline float ClampFloat(float value, float min, float max) {
    return value < min ? min : (value > max ? max : value);
}

static inline float MinFloat(float a, float b) {
    return a < b ? a : b;
}

static inline float DotVec(const Vec &a, const Vec &b) {
    return a.x * b.x + a.y * b.y + a.z * b.z;
}

static inline void AddScaled(Vec &dest, const Vec &src, float scale) {
    dest.x += src.x * scale;
    dest.y += src.y * scale;
    dest.z += src.z * scale;
}

static void Cross(const Vec &a, const Vec &b, Vec &dest) {
    dest.x = a.y * b.z - a.z * b.y;
    dest.y = a.z * b.x - a.x * b.z;
    dest.z = a.x * b.y - a.y * b.x;
}

// Small angles only
static void Rotate(Vec &vec, const Vec &axis, float angle) {
    Vec side;
    Cross(axis, vec, side);
    AddScaled(vec, vec, -0.5f * angle * angle);
    AddScaled(vec, side, angle);
}

static void LimitLength(Vec &vec, float max) {
    const float length = MTX::PSVECMag(&vec);
    if (length > max) {
        const float scale = max / length;
        vec.x *= scale;
        vec.y *= scale;
        vec.z *= scale;
    }
}

static void ResetTracks() {
    memset(&tracks[0], 0, sizeof(tracks));
}
static RaceLoadHook resetRemoteKartTracks(ResetTracks);

static void OnRaceStep() {
    const RKNet::Controller *controller = RKNet::Controller::sInstance;
    if (controller == nullptr)
        return;
    for (u32 playerId = 0; playerId < 12; ++playerId) {
        if ((controller->disconnectedPlayerIds & (1 << playerId)) != 0)
            memset(&tracks[playerId], 0, sizeof(RemoteTrack));
    }
}
static RaceFrameHook onRemoteKartsStep(OnRaceStep);

static bool IsSmoothed(const KartNetReceiver &receiver, u32 playerId) {
    if (playerId >= 12 || (receiver.pointers->kartStatus->bitfield4 & 0x8) == 0)  // not a remote one
        return false;
    const RacedataSettings &settings = Racedata::sInstance->racesScenario.settings;
    return settings.gamemode >= MODE_PRIVATE_VS && settings.gamemode <= MODE_PRIVATE_BATTLE;
}

static bool IsWatching() {
    return Racedata::sInstance->racesScenario.settings.gametype == GAMETYPE_ONLINE_SPECTATOR;
}

// It is being put back on the course, or flies through a cannon: not where its movement says
static bool IsElsewhere(const KartNetReceiver &receiver) {
    const Kart::Status &status = *receiver.pointers->kartStatus;
    return (status.bitfield0 & 0x10) != 0  // oob
      || (status.bitfield1 & 0x1A) != 0  // respawn, cannon
      || (status.bitfield2 & 0x86000) != 0  // post respawn, vanished
      || (receiver.state & 0x400) != 0;
}

static bool IsBullet(const KartNetReceiver &receiver) {
    return (receiver.pointers->kartStatus->bitfield2 & 0x8000000) != 0;
}

// The kart isn't driving normally, leave it to the game
static bool IsScripted(const KartNetReceiver &receiver) {
    const Kart::Status &status = *receiver.pointers->kartStatus;
    return IsElsewhere(receiver) || (status.bitfield1 & 0x8600) != 0;  // zipper
}

// Average one way time measured by the game while voting, 0 if unknown
static float GetMeasuredLatency(u32 playerId) {
    const RKNet::Controller *controller = RKNet::Controller::sInstance;
    if (controller == nullptr)
        return 0.0f;
    const u32 aid = controller->aidsBelongingToPlayerIds[playerId];
    if (aid >= 12)
        return 0.0f;
    const u64 time = controller->selectTime350DivTime3B0[aid];
    if (time < 5 || time > 600)
        return 0.0f;
    return ClampFloat(static_cast<float>(static_cast<u32>(time)) * 0.06f - 1.0f, MIN_LATENCY, MAX_LATENCY);
}

// The timers depend on both consoles starting together, so they never decide alone
static float GetStartLatency(const RemoteTrack &track, u32 playerId) {
    const float observed = ClampFloat(track.startDelay - 1.0f, MIN_LATENCY, MAX_LATENCY);
    const float measured = GetMeasuredLatency(playerId);
    if (measured == 0.0f)
        return (observed + USUAL_LATENCY) * 0.5f;
    const float low = MinFloat(observed, measured);
    const float high = observed < measured ? measured : observed;
    return ClampFloat(USUAL_LATENCY, low, high);  // median
}

static float GetPacketRate(const RemoteTrack &track) {
    return track.rate > 0.97f && track.rate < 1.03f ? 1.0f : track.rate;
}

// For a console with the earlier netcode, 0 if unknown. One way is in its frames, the other in ours
static float GetToldLatency(const RemoteTrack &track) {
    if (!track.isTold)
        return 0.0f;
    return ClampFloat(track.told / (GetOwnPace() * (1.0f + GetPacketRate(track))) - TOLD_FRAMES, MIN_LATENCY, MAX_LATENCY);
}

static float GetLatency(RemoteTrack &track, u32 playerId) {
    if (IsWatching())
        return WATCHING_LATENCY;
    const RKNet::Controller *controller = RKNet::Controller::sInstance;
    const float live = controller ? GetLiveLatency(controller->aidsBelongingToPlayerIds[playerId]) : 0.0f;
    const float measured = live > 0.0f ? ClampFloat(live * 0.06f + WAITING_FRAMES, MIN_LATENCY, MAX_LATENCY) : GetToldLatency(track);  // 0: unknown
    if (track.liveLatency == 0.0f) {
        const float start = GetStartLatency(track, playerId);
        if (measured == 0.0f)
            return start;
        track.liveLatency = start;
    }

    const float target = measured > 0.0f ? measured : GetStartLatency(track, playerId);
    const float latency = track.liveLatency + ClampFloat(target - track.liveLatency, -0.25f, 0.25f);
    track.liveLatency = measured == 0.0f && latency == target ? 0.0f : latency;
    return latency;
}

static void UpdateClock(RemoteTrack &track, const KartNetReceiver &receiver, u32 now) {
    const float delay = static_cast<float>(static_cast<s32>(now - receiver.packetTimer));
    if (!track.hasClock || now < track.lastFrame) {
        track.hasClock = true;
        track.isMoving = false;
        track.firstFrame = now;
        track.windowFrame = now;
        track.windowTimer = receiver.packetTimer;
        track.rate = 1.0f;
        track.delay = delay;
        track.startDelay = delay;
        track.liveLatency = 0.0f;
        track.lastOff = 0.0f;
        track.farOff = 0;
    } else {
        const float local = static_cast<float>(now - track.lastFrame);
        track.delay += (1.0f - track.rate) * local;  // keeps growing when the sender is slow
        const float off = delay - track.delay;
        if (off > FAR_OFF || off < -FAR_OFF) {
            const float change = off - track.lastOff;  // of the delay itself, since the last packet
            if (track.farOff++ == 0)
                track.jump = change;
            else if (change > JUMP + (track.rate - MIN_RATE) * local || change < -JUMP - (MAX_RATE - track.rate) * local)
                track.jump += change;  // no speed explains that: after a stop of this console, old packets come first and then the new ones
        } else {
            track.farOff = 0;
        }
        if (track.farOff >= 3 || off > STANDSTILL || off < -STANDSTILL) {
            // One of the two consoles stood still for a moment, or the packets take another way through the internet: start over from here
            track.delay = delay;
            track.lastOff = 0.0f;
            track.farOff = 0;
            if (track.jump > JUMP || track.jump < -JUMP)
                track.windowTimer -= static_cast<s32>(track.jump);  // the window goes on without it
        } else {
            track.delay += MinFloat(local / DELAY_FRAMES, 1.0f) * off;
            track.lastOff = delay - track.delay;
        }
        if (now - track.firstFrame < START_FRAMES)
            track.startDelay = MinFloat(track.startDelay, delay);

        const u32 elapsed = now - track.windowFrame;
        if (elapsed >= WINDOW_FRAMES && track.farOff == 0) {
            const float ratio = static_cast<float>(receiver.packetTimer - track.windowTimer) / static_cast<float>(elapsed);
            track.rate += 0.5f * (ClampFloat(ratio, MIN_RATE, MAX_RATE) - track.rate);
            track.windowFrame = now;
            track.windowTimer = receiver.packetTimer;
        }
    }
    track.lastFrame = now;
}

// The 3 spare bytes of the race header, for consoles with the earlier netcode and from them: the mark, the number mixed with AGE_CHECK, the number
static const u8 AGE_MARK = 0xD5;  // +1, +2: from a console that asks for fewer packets
static const u8 AGE_CHECK = 0x5A;
static const u8 NO_AGE_CHECK = 0xA5;  // instead of it: only what the console asks for

// The earlier netcode says in the header of its packets how far this console's timer is behind its own when our packets get there (its AddPacketAge). We know the
// same of its packets: in the sum of both the timers cancel out, and what stays is the way there and back. Both have to be of the same moment, as the
// timer of a console that can't keep up falls back more and more: so only when its number arrives, which isn't with every packet
static void ReadPacketAge(RemoteTrack &track, const KartNetReceiver &receiver, u32 aid) {
    const RKNet::Controller *controller = RKNet::Controller::sInstance;
    if (aid >= 12 || !IsOlderVersion(aid))
        return;
    const u32 buffer = controller->lastReceivedBufferUsed[aid][RKNet::PACKET_RACEHEADER1];
    if (buffer >= 2 || controller->splitReceivedRACEPackets[buffer][aid] == nullptr)
        return;
    const RKNet::PacketHolder<RKNet::RACEHEADER1Packet> *holder = controller->splitReceivedRACEPackets[buffer][aid]->GetPacketHolder<RKNet::RACEHEADER1Packet>();
    if (holder == nullptr || holder->packet == nullptr || holder->packetSize < sizeof(RKNet::RACEHEADER1Packet))
        return;
    const u8 *spare = holder->packet->unknown_0x25;
    if (holder->packet->timer != receiver.packetTimer || spare[0] < AGE_MARK || spare[0] > AGE_MARK + 2 || (spare[1] ^ spare[2]) != AGE_CHECK)
        return;
    const s32 whole = static_cast<s32>(track.delay);
    s32 both = static_cast<u8>(static_cast<u8>(whole) + spare[2]);  // the numbers go around at 256, their sum is small
    if (both >= 248)
        both -= 256;  // just below 0: two consoles next to each other
    track.isTold = both <= 120;
    track.told = static_cast<float>(both) + (track.delay - static_cast<float>(whole));
}

// Frames that this console made since the sender wrote the packet. The latency is in 60ths of a second, in which a slow console makes fewer
static float GetPacketAge(RemoteTrack &track, const KartNetReceiver &receiver, u32 playerId) {
    const float delay = static_cast<float>(static_cast<s32>(track.lastFrame - receiver.packetTimer));
    return ClampFloat(delay - track.delay + GetLatency(track, playerId) * GetOwnPace(), 0.0f, MAX_AGE);
}

// Turn rate between the directions of the last two packets
static float GetTurn(const RemoteTrack &track, const Vec &direction, const Vec &up, s32 frames) {
    if (!track.isMoving || frames < 1 || frames > MAX_TURN_GAP)
        return 0.0f;
    const float dot = DotVec(track.packetDirection, direction);
    if (dot < -0.5f)
        return 0.0f;
    Vec cross;
    Cross(track.packetDirection, direction, cross);
    const float halfTan = DotVec(cross, up) / (1.0f + dot);
    const float angle = 2.0f * halfTan / (1.0f + 0.28f * halfTan * halfTan);
    return ClampFloat(angle / static_cast<float>(frames), -MAX_TURN, MAX_TURN);
}

// Turns the packet's rotation around the kart's up
static void TurnRotationDelta(Quaternion &delta, float angle) {
    const float half = 0.5f * angle;
    const float s = half * (1.0f - half * half / 6.0f);
    const float c = 1.0f - 0.5f * half * half;
    const Quaternion old = delta;
    delta.x = c * old.x + s * old.z;
    delta.y = c * old.y + s * old.w;
    delta.z = c * old.z - s * old.x;
    delta.w = c * old.w - s * old.y;
}

static void WritePath(const RemoteTrack &track, u32 playerId, u32 frame, const Vec &position) {
    Vec &path = paths[playerId][frame % PATH_FRAMES];
    path = position;
    AddScaled(path, track.moved, -1.0f);
}

static void OnPacket(KartNetReceiver *receiver, s32 frames) {
    const SetTargetFn setTarget = reinterpret_cast<SetTargetFn>(kmRuntimeAddr(0x8058b494));
    const u32 playerId = receiver->GetPlayerIdx();
    if (!isSmooth || !IsSmoothed(*receiver, playerId)) {
        setTarget(receiver, frames);
        return;
    }

    RemoteTrack &track = tracks[playerId];
    UpdateClock(track, *receiver, Raceinfo::sInstance->raceFrames);
    ReadPacketAge(track, *receiver, RKNet::Controller::sInstance->aidsBelongingToPlayerIds[playerId]);
    if (IsScripted(*receiver)) {
        track.isMoving = false;
        setTarget(receiver, frames);
        return;
    }

    const Kart::Physics &physics = *receiver->GetPhysicsHolder().physics;
    Vec error = receiver->position;
    AddScaled(error, physics.position, -1.0f);
    if (DotVec(error, error) < 1.0f) {  // the game just teleported the kart onto the packet: nothing from before counts
        track.isMoving = false;
        track.bulletFrames = 0;
        memset(&track.correction, 0, sizeof(Vec));
    }

    // Where the owner is by now. A turn that goes on is an arc: its end lies straight ahead when the direction is turned by half of it
    const Vec up = receiver->pointers->kartMovement->smoothedUp;
    const float waited = GetPacketAge(track, *receiver, playerId);
    const float age = waited * GetPacketRate(track);  // in frames of the sender
    const bool isBullet = IsBullet(*receiver);
    const float turn = isBullet ? 0.0f : GetTurn(track, receiver->direction, up, frames);  // that steers itself
    track.turn = track.isMoving && frames > 0 && !isBullet ? track.turn + static_cast<float>(frames) / (static_cast<float>(frames) + TURN_MEMORY) * (turn - track.turn) : turn;
    const float angle = ClampFloat(track.turn * age * (1.0f - age * TURN_FADE), -MAX_ANGLE, MAX_ANGLE);
    Vec direction = receiver->direction;
    Rotate(direction, up, 0.5f * angle);

    // The game's function moves the packet's place on frame by frame, along the road and out of walls. Speed and rotation stay with the game too,
    // its own way of moving the kart there doesn't
    const Vec told = receiver->direction;
    const s32 wholeFrames = static_cast<s32>(age);
    receiver->direction = direction;
    setTarget(receiver, wholeFrames);
    receiver->direction = told;
    memset(&receiver->positionDelta, 0, sizeof(Vec));
    error = receiver->targetPosition;
    AddScaled(error, physics.position, -1.0f);
    // It goes no further than that, and at the shown kart's own speed. The rest isn't stopped by walls, so it is left out at one
    const float moved = static_cast<float>(wholeFrames < MAX_TARGET_FRAMES ? wholeFrames : MAX_TARGET_FRAMES);
    AddScaled(error, direction, receiver->speed * (age - moved));
    if ((receiver->pointers->kartStatus->bitfield0 & 0x60) == 0)
        AddScaled(error, direction, (receiver->speed - receiver->pointers->kartMovement->engineSpeed) * moved);
    AddScaled(error, physics.speed2, age);  // moving road or object
    AddScaled(error, physics.speed3, age);
    if (isBullet && static_cast<float>(track.bulletFrames) > waited + 2.0f) {  // it follows the course by itself, here as there: how far off was it when the packet was written?
        const u32 frame = track.pathFrame + 1;  // this one: OnFrame comes later
        WritePath(track, playerId, frame, physics.position);
        const s32 wholeWaited = static_cast<s32>(waited);
        const Vec &later = paths[playerId][(frame - wholeWaited) % PATH_FRAMES];
        const Vec &earlier = paths[playerId][(frame - wholeWaited - 1) % PATH_FRAMES];
        const float part = waited - static_cast<float>(wholeWaited);
        error = receiver->position;
        AddScaled(error, later, part - 1.0f);
        AddScaled(error, earlier, -part);
        AddScaled(error, track.moved, -1.0f);
    }
    Rotate(direction, up, 0.5f * angle);
    TurnRotationDelta(receiver->rotationDelta, angle);

    float climb = 0.0f;
    if (track.isMoving && frames > 0)
        climb = ClampFloat((receiver->position.y - track.packetHeight) / static_cast<float>(frames), -MAX_CLIMB, MAX_CLIMB);
    track.packetHeight = receiver->position.y;
    track.heightError = receiver->position.y + climb * age - physics.position.y;

    track.isMoving = true;
    track.packetDirection = told;
    track.positionError = error;
    track.gain = GAIN + (GAIN_FAR - GAIN) * ClampFloat((age - NEAR_AGE) * (1.0f / (FAR_AGE - NEAR_AGE)), 0.0f, 1.0f);
    memset(&track.velocityError, 0, sizeof(Vec));
    if (!isBullet) {
        AddScaled(track.velocityError, direction, receiver->speed);
        AddScaled(track.velocityError, physics.engineSpeed, -1.0f);
    }
}
kmCall(0x80589b9c, OnPacket);
asmFunc FullFramesCall() {  // in place of cmpwi r24, 3: the frames from which on they count less (20: they count fully)
    ASM(
        nofralloc;
        lis r12, fullFrames@ha;
        lwz r12, fullFrames@l(r12);
        cmpw r24, r12;
        blr;
    )
}
kmCall(0x8058b584, FullFramesCall);

static void Move(KartNetReceiver *receiver, const Vec &step) {
    AddScaled(receiver->GetPhysicsHolder().physics->position, step, 1.0f);
    // The game's own blend also adds its step to the movement kept by the collision
    Vec *collisionMovement = reinterpret_cast<Vec *>(reinterpret_cast<u8 *>(receiver->pointers->kartCollision) + 0x3c);
    AddScaled(*collisionMovement, step, 1.0f);
}

static void Correct(KartNetReceiver *receiver, RemoteTrack &track) {
    AddScaled(track.moved, track.correction, 1.0f);
    Move(receiver, track.correction);
}

// What the kart was moved by fades out, unless it is somewhere else already
static void LetGo(KartNetReceiver *receiver, RemoteTrack &track) {
    track.isMoving = false;
    track.lift = 0.0f;
    const float length = MTX::PSVECMag(&track.correction);
    if (IsElsewhere(*receiver) || length <= MAX_CORRECTION_CHANGE) {
        memset(&track.correction, 0, sizeof(Vec));
        return;
    }
    AddScaled(track.correction, track.correction, -MAX_CORRECTION_CHANGE / length);
    Correct(receiver, track);
}

static void OnFrame(KartNetReceiver *receiver) {
    reinterpret_cast<AdjustFn>(kmRuntimeAddr(0x8058b9f8))(receiver);
    if (!isSmooth)
        return;

    const u32 playerId = receiver->GetPlayerIdx();
    if (playerId >= 12)
        return;
    RemoteTrack &track = tracks[playerId];
    track.bulletFrames = IsBullet(*receiver) ? track.bulletFrames + 1 : 0;
    ++track.pathFrame;
    WritePath(track, playerId, track.pathFrame, receiver->GetPhysicsHolder().physics->position);
    if (!track.isMoving || IsScripted(*receiver)) {
        LetGo(receiver, track);
        return;
    }

    Kart::Physics &physics = *receiver->GetPhysicsHolder().physics;
    const Vec up = receiver->pointers->kartMovement->smoothedUp;

    // The owner's console makes more or fewer frames than this one: that much further the kart drives in each, whatever the limits below
    const float rate = GetPacketRate(track);
    if (rate != 1.0f) {
        Vec pace;
        memset(&pace, 0, sizeof(pace));
        AddScaled(pace, physics.engineSpeed, rate - 1.0f);
        AddScaled(pace, up, -DotVec(pace, up));
        Move(receiver, pace);
    }
    // How much the owner outruns the local physics this frame
    Vec step;
    memset(&step, 0, sizeof(step));
    AddScaled(step, track.velocityError, rate);
    AddScaled(track.velocityError, track.velocityError, VELOCITY_DECAY - 1.0f);

    // On the ground the height stays with the local physics, like in the game
    Vec change = step;
    AddScaled(change, track.positionError, track.gain);
    AddScaled(change, up, -DotVec(change, up));
    LimitLength(change, MAX_CORRECTION);
    AddScaled(change, track.correction, -1.0f);
    LimitLength(change, MAX_CORRECTION_CHANGE);
    AddScaled(track.correction, change, 1.0f);
    AddScaled(track.correction, up, -DotVec(track.correction, up));

    AddScaled(track.positionError, step, 1.0f);
    AddScaled(track.positionError, track.correction, -1.0f);
    Correct(receiver, track);
    if ((receiver->pointers->kartStatus->bitfield0 & 0x40000) == 0) {  // in the air
        const float lift = ClampFloat(HEIGHT_GAIN * track.heightError, -MAX_HEIGHT_CORRECTION, MAX_HEIGHT_CORRECTION);
        track.lift += ClampFloat(lift - track.lift, -MAX_LIFT_CHANGE, MAX_LIFT_CHANGE);
        physics.position.y += track.lift;
        track.heightError -= track.lift;
    } else {
        track.lift = 0.0f;
    }
}
kmCall(0x80589eb8, OnFrame);

// ---- for consoles with the earlier netcode ----

void AddPacketAge(PulRH1 &packet, u8 destAid) {
    const RKNet::Controller *controller = RKNet::Controller::sInstance;
    if (!isSmooth || !IsOlderVersion(destAid))
        return;
    for (u32 playerId = 0; playerId < 12; ++playerId) {
        if (controller->aidsBelongingToPlayerIds[playerId] != destAid)
            continue;
        const RemoteTrack &track = tracks[playerId];
        if (!track.hasClock)
            return;
        // Our timer minus theirs when their packets get here
        const s32 delay = static_cast<s32>(track.delay + (track.delay < 0.0f ? -0.5f : 0.5f));
        const u8 age = static_cast<u8>(delay - static_cast<s32>(Raceinfo::sInstance->raceFrames - packet.timer));
        packet.unknown_0x25[0] = static_cast<u8>(AGE_MARK + GetOwnSlowness());
        packet.unknown_0x25[1] = age ^ AGE_CHECK;
        packet.unknown_0x25[2] = age;
        return;
    }
}

u32 GetAskedSlowness(const RKNet::RACEHEADER1Packet &header) {
    const u8 *spare = header.unknown_0x25;
    const u8 check = spare[1] ^ spare[2];
    return spare[0] > AGE_MARK && spare[0] <= AGE_MARK + 2 && (check == AGE_CHECK || check == NO_AGE_CHECK) ? spare[0] - AGE_MARK : 0;
}

}  // namespace Network
}  // namespace Pulsar
