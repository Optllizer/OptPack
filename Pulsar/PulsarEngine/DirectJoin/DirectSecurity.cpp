#include <kamek.hpp>
#include <runtimeWrite.hpp>
#include <core/rvl/OS/OS.hpp>
#include <core/rvl/DWC/DWCAccount.hpp>
#include <MarioKartWii/RKNet/RKNetController.hpp>
#include <MarioKartWii/RKNet/ROOM.hpp>
#include <MarioKartWii/RKNet/USER.hpp>
#include <MarioKartWii/RKNet/EVENT.hpp>
#include <MarioKartWii/Scene/GameScene.hpp>
#include <DirectJoin/DirectJoin.hpp>
#include <DirectJoin/DirectSecurity.hpp>

//See DirectSecurity.hpp. Re-implemented from wfc-patcher-wii (github.com/WiiLink24/wfc-patcher-wii): an altered version, not the original.
//WiiLink offers it under the license below or the GPL; it is used here under the license below, which fits this repository's MIT license.
/*
Copyright (c) 2023-2026 WiiLink

This software is provided 'as-is', without any express or implied warranty.
In no event will the authors be held liable for any damages arising from the
use of this software.

Permission to use, copy, modify, and/or distribute this software for any
purpose with or without fee is hereby granted, provided that the following
conditions are met:

1. The origin of this software must not be misrepresented; you must not claim
that you wrote the original software. If you use this software in a product,
an acknowledgment along with a link to this software's website (see the
following example) in the product documentation is required.
Online communications credit to WiiLink WFC - https://wfc.wiilink.ca

2. Neither the name of the copyright holder nor the names of its contributors
may be used to endorse or promote products derived from this software without
specific prior written permission.

3. Altered source versions must be plainly marked as such, and must not be
misrepresented as being the original software.

4. This notice may not be removed or altered from any source distribution.
*/

//for the assembly at the end: where Direct Join's mode is, 0 (MODE_OFF) while it is off
extern "C" {
const Pulsar::DirectJoin::Mode* pulDirectJoinMode = &Pulsar::DirectJoin::Mgr::sInstance.mode;
}

namespace Pulsar {
namespace DirectJoin {
namespace Security {

enum RACESection { //the sizes in a RACE packet's header are in this order, and so is what follows it
    RACE_HEADER,
    RACE_RH1,
    RACE_RH2,
    RACE_ROOM_SELECT,
    RACE_RACEDATA,
    RACE_USER,
    RACE_ITEM,
    RACE_EVENT,
    RACE_SECTION_COUNT
};

//The least a section holds: the unchanged game's sizes (for ROOM/SELECT a ROOM packet's, for RACEDATA and ITEM one player's, for EVENT
//its entry types alone). The pack's own packets are that long or longer (Network/PacketExpansion.hpp)
static const u8 minSizes[RACE_SECTION_COUNT] ={ 0x10, 0x28, 0x28, 0x04, 0x40, 0xc0, 0x08, 0x18 };

//The most: the game's table of its buffers' sizes, which PacketExpansion.cpp raises to the pack's
kmRuntimeUse(0x8089a194);
static const u32* GetMaxSizes() { return reinterpret_cast<const u32*>(kmRuntimeAddr(0x8089a194)); }

static bool IsSectionSizeValid(u32 section, u32 size, const u32* maxSizes) {
    if(section != RACE_HEADER && size == 0) return true; //not sent this time
    return size >= minSizes[section] && size <= maxSizes[section];
}

//In a friend room every packet in ROOM/SELECT's place is taken as a ROOM packet, whatever its length (ROOMHandler::Update with the
//pack's patch at 8065adc8), the room starts on anybody's START, and a guest takes the pack's rules from any START of PulROOM's size,
//whoever sent it (PulROOM.cpp's AfterROOMReception). Only the host starts a room
static bool IsROOMValid(const u8* data, u8 aid) {
    if(RKNet::ROOMHandler::sInstance == nullptr) return true; //SELECT's time: no ROOM packets are read
    if(reinterpret_cast<const RKNet::ROOMPacket*>(data)->messageType != RKNet::ROOM_START) return true;
    const RKNet::Controller* controller = RKNet::Controller::sInstance;
    return aid == controller->subs[controller->currentSub].hostAid;
}

static u32 CountTrailingOnes(u32 value) {
    u32 count = 0;
    while((value & 1) != 0) {
        ++count;
        value >>= 1;
    }
    return count;
}

kmRuntimeUse(0x800eb8d8); //DWC::CheckFriendKey
//The game's own VR and BR stop at 9999 (WiiLink's payload allows no more). The limit here is higher so that nobody is sent away over a VR
//raised some other way (Network/VRSaveToSD.cpp takes what its file says), and a VR changes nothing in a friend room
static const u32 maxUserRating = 30000;

static bool IsUSERValid(const RKNet::USERPacket& packet) {
    //the Miis: every console sends 2 places with 1 or 2 of them filled, and the game's code for them counts on it
    const u32 miiCount = CountTrailingOnes(packet.rflPacket.presentMiis);
    if(miiCount < 1 || miiCount > 2) return false;
    if(packet.rflPacket.maxMiiCount != 2) return false;

    //the friend code: one that a profile can have (every region's is made for the Japanese game's code)
    typedef BOOL(*CheckFriendKeyFn)(const DWC::AccUserData* userData, u64 friendKey);
    const CheckFriendKeyFn checkFriendKey = reinterpret_cast<CheckFriendKeyFn>(kmRuntimeAddr(0x800eb8d8));
    DWC::AccUserData userData;
    memset(&userData, 0, sizeof(DWC::AccUserData));
    userData.gamecode = 'RMCJ';
    if(!checkFriendKey(&userData, packet.fc)) return false;

    return packet.vr <= maxUserRating && packet.br <= maxUserRating;
}

//An EVENT packet's entries each name an item (5 bits) and what happened to it. The game looks the item up in tables that only have the
//15 real ones: 0x10 means none, the rest must not get that far. Nothing reads these packets outside a race
static bool IsEVENTValid(const RKNet::EVENTPacket& packet) {
    const GameScene* scene = GameScene::GetCurrent();
    if(scene == nullptr || scene->id != SCENE_ID_RACE) return true;
    for(u32 i = 0; i < 0x18; ++i) {
        const u32 item = packet.entryTypes[i].value & 0x1f;
        if(item != OBJ_NONE && item > OBJ_THUNDER_CLOUD) return false;
    }
    return true;
}

bool IsRacePacketValid(const RKNet::RACEPacketHeader& packet, u32 size, u8 aid) {
    if(size < sizeof(RKNet::RACEPacketHeader)) return false;

    const u32* maxSizes = GetMaxSizes();
    u32 total = 0;
    for(u32 section = 0; section < RACE_SECTION_COUNT; ++section) {
        const u32 sectionSize = packet.sizes[section];
        if(!IsSectionSizeValid(section, sectionSize, maxSizes)) return false;
        total += sectionSize;
    }
    if(size < total) return false; //it says it holds more than came

    const u8* data = reinterpret_cast<const u8*>(&packet);
    for(u32 section = 0; section < RACE_SECTION_COUNT; ++section) {
        const u32 sectionSize = packet.sizes[section];
        if(sectionSize != 0) {
            bool isValid = true;
            if(section == RACE_ROOM_SELECT) isValid = IsROOMValid(data, aid);
            else if(section == RACE_USER) isValid = IsUSERValid(*reinterpret_cast<const RKNet::USERPacket*>(data));
            else if(section == RACE_EVENT) isValid = IsEVENTValid(*reinterpret_cast<const RKNet::EVENTPacket*>(data));
            if(!isValid) return false;
        }
        data += sectionSize;
    }
    return true;
}

void ReportBadPacket(u8 aid, const char* what) {
    static u64 lastReports[12];
    if(aid >= 12) return;
    const u64 now = OS::GetTime();
    if(lastReports[aid] != 0 && OS::TicksToMilliseconds(now - lastReports[aid]) < 1000) return;
    lastReports[aid] = now;
    OS::Report("DJ: packet from aid %d not looked at (%s)\n", aid, what);
}

}//namespace Security
}//namespace DirectJoin
}//namespace Pulsar

/*
Match commands from a connected player (DWCi_HandleGT2UnreliableMatchCommandMessage, 800e5830). The game copies the command's data into
a 0x80-byte buffer on its stack, by the length the command's own header gives (1 byte, so up to 255), after only checking that the
message is as long as that says:
    800e591c  lbz r5, 17(sp)        the data's length
    800e5920  addi r0, r5, 20
    800e5924  cmplw r31, r0         the message's length
    800e5928  beq 0x800e5940        <- here
    800e592c  ...                   "wrong data size": the command is dropped
    800e5940  ...                   the copy, then DWCi_ProcessRecvMatchCommand
In Direct Join a command with more than 0x80 bytes of data is dropped the same way. Outside of it this does what the game did: Retro
WFC's payload puts its own check over these same instructions.
*/
extern "C" {
asmFunc DirectJoinMatchCommandGuard() {
    ASM(
        nofralloc;
        bnelr;                              //not as long as its header says
        cmplwi r5, 0x80;
        ble copy;                           //fits the buffer
        lis r12, pulDirectJoinMode@ha;
        lwz r12, pulDirectJoinMode@l(r12);
        lwz r12, 0(r12);
        cmpwi r12, 0;
        bnelr;                              //too long, in Direct Join
    copy:
        mflr r12;
        addi r12, r12, 0x14;
        mtlr r12;
        blr;
    )
}
}
kmCall(0x800e5928, DirectJoinMatchCommandGuard);
