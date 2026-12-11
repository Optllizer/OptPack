#ifndef _PUL_ONLINEMODE_
#define _PUL_ONLINEMODE_
#include <kamek.hpp>

/*Which network the game goes online on: Retro WFC, or Direct Join (DirectJoin/DirectJoin.hpp): friend rooms without any server, made
or joined with a room code.
-the main menu's question picks the mode (UI/OnlineModePopup), every time the player goes online from there
-Direct Join's login gate reads it (DirectJoin::IsDirectJoinSelected): with Retro WFC picked, none of Direct Join runs
-every pick clears Pulsar's own network state, and a pick of Direct Join takes Retro WFC's payload back out of the game's code
 (UnloadRWFCPayload), so that nothing of Retro WFC is left in a Direct Join session; Retro WFC downloads it again at its next login
*/
namespace Pulsar {
namespace Network {

enum OnlineMode {
    ONLINEMODE_RWFC,
    ONLINEMODE_DIRECTJOIN
};

bool IsDirectJoinSupported(); //PAL, NTSC-U and NTSC-J discs: the ones Direct Join's addresses were checked on
bool IsDirectJoinPicked(); //Direct Join was picked for this time online
//The pick: waits for the network to be down, clears the network state, takes the payload out for Direct Join. False if the game isn't
//in the mode asked for afterwards (the network is still up): the caller must not go online then
bool SetOnlineMode(OnlineMode mode);

void FlushCode(u32 address, u32 size); //after writing to code: the processor's caches see the new instructions

//WiiLink.cpp: takes Retro WFC's payload back out of the game's code, as it was before it ran. The next Retro WFC login downloads it again
void UnloadRWFCPayload();

}//namespace Network
}//namespace Pulsar

#endif
