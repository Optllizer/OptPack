#ifndef _PUL_REMOTE_KARTS_
#define _PUL_REMOTE_KARTS_

#include <Network/PacketExpansion.hpp>

namespace Pulsar {
namespace Network {

//A racer's race header on its way to one console of the room (PulRH1.cpp's BeforeRH1SendRacer): how old that console's packets are when
//they get here goes into its spare bytes, so that both know how long the way between them is (RemoteKarts.cpp)
void AddPacketAge(PulRH1& packet, u8 destAid);

//For RaceSendRate.cpp's look at the network loop: frames of all races so far, counting on from one to the next, the time before the start
//included; and the frames since this race's start, 0 before it
u32 GetRaceFrames();
u32 GetFramesSinceStart();

}//namespace Network
}//namespace Pulsar

#endif
