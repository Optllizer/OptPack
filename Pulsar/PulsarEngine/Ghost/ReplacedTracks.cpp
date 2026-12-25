#include <MarioKartWii/Archive/ArchiveMgr.hpp>
#include <core/rvl/dvd/dvd.hpp>
#include <PulsarSystem.hpp>
#include <Ghost/ReplacedTracks.hpp>

namespace Pulsar {
namespace Ghosts {

//Sizes of Nintendo's files by CourseId. The files are the same on PAL, NTSC-U, NTSC-J and NTSC-K discs, and no two sizes are equal
static const u32 originalSizes[32] ={
    2577993, 2872850, 3100552, 3402114, //MC, MMM, MG, GV
    2774024, 2670524, 1872282, 2031038, //TF, CM, DKS, WGM
    2063297, 2430017, 2831333, 3148030, //LC, DC, MH, MT
    2898863, 2244260, 1973959, 2877740, //BC, RR, DDR, KC
    1762522, 1705353, 1214514, 1571807, //rPB, rMC, rWS, DKM
    994400, 1403883, 1381933, 2323022,  //rYF, rDH, rPG, rDS
    525642, 439825, 1385968, 1581980,   //MC3, rGV, rMR, rSL
    1464098, 1698268, 710775, 953314    //rBC, rDK, BC3, SGB
};

//Same CRC32 as OS::CalcCRC32, which can only do a whole file at once
static u32 UpdateCRC32(u32 crc32, const u8* buffer, u32 length) {
    static const u32 table[16] ={
        0x00000000, 0x1db71064, 0x3b6e20c8, 0x26d930ac, 0x76dc4190, 0x6b6b51f4, 0x4db26158, 0x5005713c,
        0xedb88320, 0xf00f9344, 0xd6d6a3e8, 0xcb61b38c, 0x9b64c2b0, 0x86d3d2d4, 0xa00ae278, 0xbdbdf21c
    };
    for(u32 i = 0; i < length; ++i) {
        crc32 ^= buffer[i];
        crc32 = (crc32 >> 4) ^ table[crc32 & 0xF];
        crc32 = (crc32 >> 4) ^ table[crc32 & 0xF];
    }
    return crc32;
}

u32 GetReplacedTrackCRC32(PulsarId id) {
    if(!CupsConfig::IsReg(id)) return 0;
    const CourseId courseId = CupsConfig::ConvertTrack_PulsarIdToRealId(id);
    if(courseId >= 32) return 0;

    char path[0x40];
    snprintf(path, 0x40, "/Race/Course/%s.szs", ArchiveMgr::courseFileNames[courseId]);
    const s32 entryNum = DVD::ConvertPathToEntryNum(path);
    DVD::FileInfo info;
    if(entryNum < 0 || !DVD::FastOpen(entryNum, &info)) return 0;

    u32 crc32 = 0;
    if(info.length != originalSizes[courseId]) { //only a replaced track has to be read, and only once
        static s32 lastEntryNum = -1;
        static u32 lastCRC32 = 0;
        if(entryNum != lastEntryNum) {
            const u32 bufferSize = 0x10000;
            u8* buffer = new(System::sInstance->heap, 0x20) u8[bufferSize];
            crc32 = 0xFFFFFFFF;
            for(u32 offset = 0; offset < info.length; offset += bufferSize) {
                u32 length = info.length - offset;
                if(length > bufferSize) length = bufferSize;
                DVD::ReadPrio(&info, buffer, nw4r::ut::RoundUp(length, 0x20), offset, 2);
                crc32 = UpdateCRC32(crc32, buffer, length);
            }
            delete[] buffer;
            lastCRC32 = ~crc32;
            lastEntryNum = entryNum;
        }
        crc32 = lastCRC32;
    }
    DVD::Close(&info);
    return crc32;
}

}//namespace Ghosts
}//namespace Pulsar
