#ifndef _PUL_RACE_SOCKET_
#define _PUL_RACE_SOCKET_

#include <kamek.hpp>

// By patchzyy for Retro Rewind (github.com/Retro-Rewind-Team/rr-pulsar, branch p2p-lag, GPL-3.0); changed in Luminous Redux

namespace Pulsar {
namespace Network {
namespace RaceSocket {

// Datagrams the console refused to send since the last call. For the network thread only.
u32 TakeRefusedSends();

// During a race an unreachable console only loses packets, the game's own timeout (7 s) decides when it's gone.
void SetRacing(bool isRacing);

}  // namespace RaceSocket
}  // namespace Network
}  // namespace Pulsar

#endif
