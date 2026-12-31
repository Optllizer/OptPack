#ifndef _PUL_RACE_LINK_
#define _PUL_RACE_LINK_

#include <kamek.hpp>
#include <Network/RacePacer.hpp>
#include <MarioKartWii/RKNet/RKNetController.hpp>

// By patchzyy for Retro Rewind (github.com/Retro-Rewind-Team/rr-pulsar, branch p2p-lag, GPL-3.0); changed in Luminous Redux

namespace Pulsar {
namespace Network {
namespace RaceLink {

// All of these are for the network thread only.
bool HasNewFrame();  // false: this pass has nothing to send
bool TakeUrgent();  // true once after something about the local player that those who are near should see soon
bool TakeEvent();  // the same for a thrown item or a hit, which everybody should have soon
bool Send(RKNet::Controller &controller, u32 aid, RaceTrailer &trailer);

}  // namespace RaceLink

// RacePacing.cpp
void OnRaceTrailer(u32 aid, const RaceTrailer &trailer);
void OnPlainRacePacket(u32 aid, u32 slowness);  // one without a trailer: an older version of the pack, or a console that watches the race
float GetLiveLatency(u32 aid);  // one way in ms, 0 if unknown
float GetOwnPace();  // how many frames of a race this console makes in a 60th of a second: less than 1 when it can't keep up
bool IsOlderVersion(u32 aid);  // its packets have no trailer
u32 GetOwnSlowness();  // how often this console wants such a one to halve the number of its packets, as it can't keep up with them: 0 to 2
// The host's Smooth Netcode setting (SETTINGHOST_RADIO_NETCODE), which the room's start gives everyone (PULSAR_GAMENETCODE). On: this netcode. Off: the
// game's own sending and its own way of showing the others' karts; RaceSocket.cpp stays on. On in a worldwide, which has no host, unless a friend
// room went there together
bool IsSmoothNetcode();

}  // namespace Network
}  // namespace Pulsar

#endif
