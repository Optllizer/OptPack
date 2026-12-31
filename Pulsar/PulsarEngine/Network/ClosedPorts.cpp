#include <kamek.hpp>

/*
A console that is gone from one moment to the next (a crash, Dolphin closed, the power) says no goodbye: the others go on without it once nothing
has come from it for 7 seconds. But some computers answer every packet that still goes there with "port closed", and Windows, so Dolphin, hands
such an answer to the game as an error of its next receive call (SO_ECONNRESET). GameSpy's library then closes the connection the answer is about:
the one to the address the call gave. The game's RecvFrom (801ed9a4) however only fills that address in when a packet came. After an error it was
still the last packet's, and the connection to whoever had sent that one was closed: somebody else with every packet to the console that was gone,
so a whole room could fall apart within seconds.
Here the address is cleared before each call. After an error it belongs to nobody, and the library goes on with the next packet
*/
struct SocketAddress {
    u8 size, family;
    u16 port;
    u32 ip;
};
extern "C" s32 recvfrom(s32 socket, void* buffer, s32 size, s32 flags, SocketAddress* from, s32* fromSize); //800f1340

namespace Pulsar {
namespace Network {

static s32 ReceiveFrom(s32 socket, void* buffer, s32 size, s32 flags, SocketAddress* from, s32* fromSize) {
    from->port = 0;
    from->ip = 0;
    return recvfrom(socket, buffer, size, flags, from, fromSize);
}
kmCall(0x8010cf24, ReceiveFrom); //gti2ReceiveMessages

}//namespace Network
}//namespace Pulsar
