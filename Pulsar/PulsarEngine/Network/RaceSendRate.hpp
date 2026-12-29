#ifndef _PUL_RACE_SEND_RATE_
#define _PUL_RACE_SEND_RATE_

#include <kamek.hpp>

namespace Pulsar {
namespace Network {

//The host's Smooth Netcode setting (SETTINGHOST_RADIO_NETCODE), which the room's start gives everyone (PULSAR_GAMENETCODE). On: this file's
//packets and RemoteKarts.cpp's way of showing the others' karts. Off: the game's own of both. On in a worldwide, which has no host, unless a
//friend room went there together
bool IsSmoothNetcode();

//How far this console's network loop is from keeping up with the packets of this race: 0 it does, 1 half as many packets, 2 a quarter
u32 GetLoopSlowness();
//The same of another console, as it says (both by way of the spare bytes RemoteKarts.cpp uses)
void SetConsoleSlowness(u8 aid, u32 slowness);

}//namespace Network
}//namespace Pulsar

#endif
