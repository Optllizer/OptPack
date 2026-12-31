#ifndef _PUL_FILECHECK_
#define _PUL_FILECHECK_
#include <kamek.hpp>
#include <core/rvl/arc/arc.hpp>
#include <core/egg/mem/Heap.hpp>

/*
Is a file of the player's (My Stuff) what the game takes it for? These are the files that the game loads only at its start: the fonts, the sound bank, the parts of the Miis and the
HOME menu's. The game itself checks nothing: one that is empty, of another kind or only copied in part stops it.
Looked at before the game opens such a file at its start, and before one is exchanged later (StartFiles).
What only the game's own file can tell (the names in an archive, how many texts there are) is compared with that one.
*/
namespace Pulsar {
namespace FileCheck {

enum Kind {
    KIND_NONE, //any other file
    KIND_FONTS, //Font.szs, Font_K.szs
    KIND_MIIPARTS, //RFLRes01.arc
    KIND_SOUNDBANK, //revo_kart.brsar
    KIND_HOMELAYOUT, //homeBtn_ENG.szs or the language's
    KIND_HOMESOUNDS, //HomeButtonSe.arc
    KIND_HOMESPEAKER, //SpeakerSe.arc
    KIND_HOMETEXTS, //home.csv
    KIND_HOMECONFIG, //config.txt
    KIND_HOMEICON //homeBtnIcon.tpl
};
static const u32 fontCount = 6; //Text::FontMgr's

Kind GetKind(const char* path);

u32 GetSize(s32 entry, bool isPacked); //unpacked; 0: it isn't there, or not packed as it should be
//The whole file, unpacked, at the heap's end; nullptr: it isn't there, is empty, isn't packed as it should be, is only there in part, is larger than most, or can't be read
u8* Read(s32 entry, bool isPacked, u32 most, EGG::Heap* heap, u32& size);
void Free(u8* data, u32 size, EGG::Heap* heap); //what Read gave. Cleared before: at its start the game counts on memory that nobody has used

//Of a file that is read: is it a good one? path: as the game asks for it. Not for the sound bank, which is too large to be read whole
bool IsGood(Kind kind, const char* path, s32 entry, u8* data, u32 size, EGG::Heap* heap);
bool IsSoundBank(s32 entry);
bool IsGoodFile(Kind kind, const char* path, s32 entry, EGG::Heap* heap); //the same of a file that isn't read yet

const char* GetFontName(u32 idx); //in the fonts' archive, in Text::FontMgr's order: the Korean game has one of its own
void* FindFont(ARC::Handle& archive, u32 idx, u32 size); //nullptr: it isn't there, or no good
const u8* FindMiiParts(u8* data, u32 size, u32& length); //in RFLRes01.arc

}//namespace FileCheck
}//namespace Pulsar
#endif
