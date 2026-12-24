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
A change counts from the next file the game loads: the next menu, race or song. The sound bank, the fonts and the boot screen are only loaded
when the game starts.
*/
namespace Pulsar {
namespace MyStuff {

u32 GetMode(); //MenuSetting2MyStuff

}//namespace MyStuff
}//namespace Pulsar
#endif
