#ifndef _PUL_MYSTUFF_
#define _PUL_MYSTUFF_
#include <kamek.hpp>

/*
My Stuff: the player's own files in place of the game's and the pack's, picked with the My Stuff scroller of the settings' 6th page.
The XML always shows the 3 folders to the game: /optpack/My Stuff as /MyStuff1, /optpack/My Stuff 2 as /MyStuff2, /ctgpr/My Stuff as /MyStuffCTGP.
A folder the player doesn't have is simply not there. In each of them a file is looked for, in this order:
    packmusic/<name>        only for music (/sound/strm), new songs included
    <the file's own path>   ex. My Stuff/Race/Course/castle_course.szs
    <name>                  ex. My Stuff/castle_course.szs
A change counts from the next file the game loads: the next menu, race or song. What the game loads only once, at its start (the fonts, the sound
bank, the Mii parts, the HOME Menu), is exchanged when the next menu or race begins (IO/StartFiles.cpp). Only what is seen at a start anyway waits
for the next one: the boot screen, the save's banner.
Such a file of the player's that is broken (another kind of file, cut off) is left out, and the game's own is used (IO/FileCheck.cpp).
*/
namespace Pulsar {
namespace MyStuff {

u32 GetMode(); //MenuSetting2MyStuff
s32 GetEntryNumFor(const char* path, u32 mode); //what the lookup gives with that setting
s32 GetOwnEntry(const char* path); //the player's file that the setting gives as it is now, -1 for none
void Refuse(s32 entry); //a file of the player's that is no good: from now on it isn't there
s32 GetSoundArchiveEntry(); //the sound bank's file that is open, -1 before the game opens it
void NoteSoundArchiveAgain(); //it was closed: the next one looked up is the one that is opened

}//namespace MyStuff
}//namespace Pulsar
#endif
