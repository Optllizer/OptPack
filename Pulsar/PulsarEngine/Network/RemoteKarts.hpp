#ifndef _PUL_REMOTE_KARTS_
#define _PUL_REMOTE_KARTS_

#include <Network/PacketExpansion.hpp>

namespace Pulsar {
namespace Network {

// A racer's race header on its way to one console of the room (PulRH1.cpp's BeforeRH1SendRacer). A console with the earlier netcode (without RacePacer.hpp's
// RaceTrailer) works out how long the way between the two is from what each tells the other there, in the header's spare bytes. Newer ones measure it (RacePacer.hpp's RaceTrailer)
void AddPacketAge(PulRH1 &packet, u8 destAid);

// How often such a console wants the number of its packets halved, as it can't keep up with them: 0 to 2, from the same bytes
u32 GetAskedSlowness(const RKNet::RACEHEADER1Packet &header);

}  // namespace Network
}  // namespace Pulsar

#endif
