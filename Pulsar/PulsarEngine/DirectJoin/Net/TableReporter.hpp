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
 
#ifndef _PUL_DIRECTJOIN_TABLEREPORTER_
#define _PUL_DIRECTJOIN_TABLEREPORTER_

#include <types.hpp>

namespace Pulsar {
namespace DirectJoin {
namespace Net {

enum {
    PULT_MAGIC = 0x50554C54, // 'PULT' - Discord Bot Subscribe Request
    PULA_MAGIC = 0x50554C41, // 'PULA' - Host Subscribe ACK
    PULR_MAGIC = 0x50554C52, // 'PULR' - Race Result Packet
    PULL_MAGIC = 0x50554C4C  // 'PULL' - Lobby Roster Packet
};

#pragma pack(push, 1)
struct PlayerResultEntry {
    u8  slotId;         // 0..11 Racedata slot
    u8  finishPos;      // 1..12
    u16 totalScore;     // Cumulative points
    u32 pid;            // Player slot/PID
    u16 miiName[11];    // 10 UTF-16BE chars + null terminator
};

struct RaceResultPacket {
    u32 magic;          // PULR_MAGIC (0x50554C52)
    u8  version;        // 1
    u8  raceNum;        // Increments 1..12
    u8  playerCount;    // Number of players in race
    u8  pad;
    u32 roomKey;        // Room verification key
    PlayerResultEntry entries[12];
};

struct LobbyPlayerEntry {
    u8  slotId;
    u32 pid;
    u16 miiName[11];
};

struct LobbyResultPacket {
    u32 magic;          // PULL_MAGIC (0x50554C4C)
    u8  version;        // 1
    u8  playerCount;
    u16 pad;
    u32 roomKey;
    LobbyPlayerEntry entries[12];
};
#pragma pack(pop)

bool HandleTableBotPacket(s32 gt2SocketFd, const void* data, s32 len, u32 srcIp, u16 srcPort, u32 hostRoomKey);
void EmitRaceResultsToBot();
void EmitLobbyStateToBot(); // Call this when a player joins/leaves the friend room
void ResetTableRaceCounter();

}  // namespace Net
}  // namespace DirectJoin
}  // namespace Pulsar

#endif