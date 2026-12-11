/*
 *   Modified by Optllizer
 *   Based on code by patchzy
 *   Based on original work by Alex Chadwick
 * 
 * Copyright (C) 2026, patchzy
 * Copyright (C) 2026, Optllizer
 * Copyright (C) 2014, Alex Chadwick
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 * SOFTWARE.
 */
 
#include <kamek.hpp>
#include <MarioKartWii/Race/RaceData.hpp>
#include <MarioKartWii/Race/RaceInfo/RaceInfo.hpp>
#include <MarioKartWii/RKNet/RKNetController.hpp>
#include <MarioKartWii/RKNet/USER.hpp>
#include <DirectJoin/Net/IOSSocket.hpp>
#include <DirectJoin/Net/TableReporter.hpp>

namespace Pulsar {
namespace DirectJoin {
namespace Net {

static s32 s_gt2Fd = -1;
static u32 s_botIp = 0;
static u16 s_botPort = 0;
static u32 s_activeRoomKey = 0;
static u8  s_raceNum = 0;

void ResetTableRaceCounter() {
    s_raceNum = 0;
}

// Safely extracts Mii names directly from the raw Wi-Fi USERPacket buffers
const wchar_t* ExtractWiFiMiiName(u8 playerId) {
    RKNet::Controller* netController = RKNet::Controller::sInstance;
    RKNet::USERHandler* userHandler = RKNet::USERHandler::sInstance;

    if (netController != nullptr && userHandler != nullptr) {
        RKNet::ControllerSub& sub = netController->subs[netController->currentSub];
        u8 aid = netController->aidsBelongingToPlayerIds[playerId];
        
        // Ensure the aid is connected and valid (0-11)
        if (aid < 12 && (sub.availableAids & (1 << aid))) {
            
            // If this is the local host console, pull from the outgoing packet
            if (aid == sub.localAid) {
                return userHandler->toSendPacket.rflPacket.rawMiis[0].miiName;
            } 
            // If this is a guest, pull from their incoming network packet
            else {
                return userHandler->receivedPackets[aid].rflPacket.rawMiis[0].miiName;
            }
        }
    }
    return nullptr;
}

bool HandleTableBotPacket(s32 gt2SocketFd, const void* data, s32 len, u32 srcIp, u16 srcPort, u32 hostRoomKey) {
    if (len < 8 || data == nullptr) return false;
    const u8* bytes = static_cast<const u8*>(data);
    const u32 magic = (static_cast<u32>(bytes[0]) << 24) |
                      (static_cast<u32>(bytes[1]) << 16) |
                      (static_cast<u32>(bytes[2]) << 8)  |
                      bytes[3];
    if (magic != PULT_MAGIC) return false;

    const u32 reqKey = (static_cast<u32>(bytes[4]) << 24) |
                       (static_cast<u32>(bytes[5]) << 16) |
                       (static_cast<u32>(bytes[6]) << 8)  |
                       bytes[7];
    if (hostRoomKey != 0 && reqKey != hostRoomKey) return true;

    s_gt2Fd = gt2SocketFd;
    s_botIp = srcIp;
    s_botPort = srcPort;
    s_activeRoomKey = reqKey;

    u32 ack[2] = { PULA_MAGIC, s_activeRoomKey };
    SendToRaw(s_gt2Fd, s_botIp, s_botPort, ack, sizeof(ack));
    return true;
}

void EmitRaceResultsToBot() {
    if (s_botIp == 0 || s_botPort == 0 || s_gt2Fd < 0 || !IsAvailable()) return;

    Racedata* raceData = Racedata::sInstance;
    Raceinfo* raceInfo = Raceinfo::sInstance;
    if (!raceData || !raceInfo) return;

    RaceResultPacket pkt;
    memset(&pkt, 0, sizeof(pkt));
    pkt.magic = PULR_MAGIC;
    pkt.version = 1;
    pkt.raceNum = ++s_raceNum;
    pkt.playerCount = raceData->racesScenario.playerCount;
    pkt.roomKey = s_activeRoomKey;

    OS::Report("DJ-BOT: Formatting Race %d results for %d players...\n", pkt.raceNum, pkt.playerCount);

    for (u8 i = 0; i < pkt.playerCount && i < 12; ++i) {
        RacedataPlayer& rdp = raceData->racesScenario.players[i];
        RaceinfoPlayer* rip = raceInfo->players[i];

        pkt.entries[i].slotId = i;
        pkt.entries[i].finishPos = rip ? rip->position : rdp.finishPos;
        pkt.entries[i].totalScore = rdp.previousScore + rdp.score;
        pkt.entries[i].pid = i;

        char debugName[12];
        memset(debugName, 0, sizeof(debugName));

        // Attempt to fetch the permanent Wi-Fi network name
        const wchar_t* miiName = ExtractWiFiMiiName(i);
        
        // Fallback to the local memory if they are an offline player/ghost
        if (miiName == nullptr) {
            miiName = rdp.mii.rawStoreMii.miiName;
        }

        if (miiName != nullptr) {
            for (int c = 0; c < 10; ++c) {
                u16 miiChar = static_cast<u16>(miiName[c]);
                if (miiChar == 0) break;
                
                pkt.entries[i].miiName[c] = miiChar; 
                debugName[c] = (miiChar < 128) ? static_cast<char>(miiChar) : '?';
            }
        }
        pkt.entries[i].miiName[10] = 0; 

        OS::Report("DJ-BOT: Slot %d | Pos %d | Mii: '%s'\n", 
                   pkt.entries[i].slotId, 
                   pkt.entries[i].finishPos, 
                   debugName);
    }

    OS::Report("DJ-BOT: Dispatching PULR UDP Packet...\n");
    for (int retry = 0; retry < 3; ++retry) {
        SendToRaw(s_gt2Fd, s_botIp, s_botPort, &pkt, sizeof(pkt));
    }
}

}  // namespace Net
}  // namespace DirectJoin
}  // namespace Pulsar