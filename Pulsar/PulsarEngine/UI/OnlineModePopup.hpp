#ifndef _PUL_ONLINEMODEPOPUP_
#define _PUL_ONLINEMODEPOPUP_
#include <kamek.hpp>
#include <MarioKartWii/UI/Page/Menu/MainMenu.hpp>
#include <MarioKartWii/UI/Page/Other/YesNo.hpp>

/*The main menu's Retro WFC buttons (1P and 2P) first ask which network to play on: Retro WFC or Direct Join (Network/OnlineMode.hpp,
DirectJoin/). The question is the game's two-button box (Pages::YesNoPopUp, which ExpSection adds to the main
menu's sections: Title.szs has its controls), over the main menu. When it has closed, the mode is set (Network::SetOnlineMode, which
clears the network state) and the button's click goes on as usual; if the mode can't be set, a message says so and the game stays on
the main menu, never online in the other mode.
B closes the box without a choice (the game's box has no back handler of its own: its online vote must be answered), and the main
menu stays as it was.
The other ways online don't ask: booting into Retro WFC and the time trials' "Go to Retro WFC" are Retro WFC.
Direct Join uses the room server built into DirectJoin (DirectJoinEntry.cpp) whenever there is one.
*/
namespace Pulsar {
namespace UI {
class OnlineModePopup {
public:
    static void OnMainMenuActivate(Pages::MainMenu& mainMenu); //its online buttons click here
    static void OnMainMenuResume(Pages::MainMenu& mainMenu); //the box has closed
private:
    OnlineModePopup();
    void OnWifiButtonClick(PushButton& button, u32 hudSlotId);
    void OnChoice(u32 choice, PushButton& button);
    void OnBackPress(u32 hudSlotId);
    void GoOnline(Pages::MainMenu& mainMenu, u32 mode); //a Network::OnlineMode
    PtmfHolder_2A<OnlineModePopup, void, PushButton&, u32> onWifiClickHandler;
    PtmfHolder_2A<OnlineModePopup, void, u32, PushButton&> onChoiceHandler;
    PtmfHolder_1A<OnlineModePopup, void, u32> onBackPressHandler; //the box's manipulator keeps a pointer to it
    Pages::MainMenu* mainMenu;
    PushButton* clickedButton;
    u32 clickedHudSlot;
    s32 choice; //-1: none to act on
    bool isOpen; //the box shows this question (B only closes it then)
    static OnlineModePopup sInstance;
};
}//namespace UI
}//namespace Pulsar
#endif
