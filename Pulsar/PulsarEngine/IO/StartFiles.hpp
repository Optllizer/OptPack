#ifndef _PUL_STARTFILES_
#define _PUL_STARTFILES_
#include <kamek.hpp>

/*
What the game loads only once, at its start, and My Stuff can have another of: the fonts (Font.szs), the sound bank (revo_kart.brsar), the parts all Miis are made of (RFLRes01.arc)
and the HOME menu (homeBtn_ENG.szs or the language's, homeBtnIcon.tpl, home.csv, config.txt, HomeButtonSe.arc, SpeakerSe.arc). Without this a change of these would need a new start
of the game. Every scene (a menu, a race, the globe) begins with a look at them: when the setting gives others than the ones in use, they are exchanged. Nothing of the last scene is
there any more at that moment: no text, no sound, no Mii.
Saving the settings in an offline menu makes that menu once more (SettingsPanel), so that a change is there at once. Online it comes with the next menu or race.
*/
namespace Pulsar {
namespace StartFiles {

void NoteLookup(const char* path); //every file the game looks up, before it gets it (IO/MyStuff.cpp): at the start, these files of the player's are looked at first (FileCheck)
bool NeedsSwitch(); //the setting as it is now gives others than the ones in use
void Switch(); //a scene's start, before it has its sound heap and its section
void RedrawMiis(); //a section's start, before its pages are made

}//namespace StartFiles
}//namespace Pulsar
#endif
