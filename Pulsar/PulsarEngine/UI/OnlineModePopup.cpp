#include <MarioKartWii/UI/Section/SectionMgr.hpp>
#include <MarioKartWii/UI/Page/Other/Message.hpp>
#include <UI/OnlineModePopup.hpp>
#include <UI/UI.hpp>
#include <Network/OnlineMode.hpp>

namespace Pulsar {
namespace UI {

OnlineModePopup OnlineModePopup::sInstance;

OnlineModePopup::OnlineModePopup() : mainMenu(nullptr), clickedButton(nullptr), clickedHudSlot(0), choice(-1), isOpen(false) {
    this->onWifiClickHandler.subject = this;
    this->onWifiClickHandler.ptmf = &OnlineModePopup::OnWifiButtonClick;
    this->onChoiceHandler.subject = this;
    this->onChoiceHandler.ptmf = &OnlineModePopup::OnChoice;
    this->onBackPressHandler.subject = this;
    this->onBackPressHandler.ptmf = &OnlineModePopup::OnBackPress;
}

//the page's own handler (Pages::MainMenu::OnButtonClick) is what SetButtonHandlers gave every button when the page was made
void OnlineModePopup::OnMainMenuActivate(Pages::MainMenu& mainMenu) {
    sInstance.choice = -1;
    sInstance.isOpen = false;
    if(!Network::IsDirectJoinSupported()) return; //no Direct Join on this disc: nothing to ask, the buttons go online as they always did
    if(SectionMgr::sInstance->curSection->Get<Pages::YesNoPopUp>() == nullptr) return;
    sInstance.mainMenu = &mainMenu;
    if(mainMenu.topMenuWifi1P != nullptr) mainMenu.topMenuWifi1P->SetOnClickHandler(sInstance.onWifiClickHandler, 0);
    if(mainMenu.topMenuWifi2P != nullptr) mainMenu.topMenuWifi2P->SetOnClickHandler(sInstance.onWifiClickHandler, 0);
}

void OnlineModePopup::OnWifiButtonClick(PushButton& button, u32 hudSlotId) {
    Pages::YesNoPopUp* popup = SectionMgr::sInstance->curSection->Get<Pages::YesNoPopUp>();
    if(popup == nullptr || this->mainMenu == nullptr) return;
    this->clickedButton = &button;
    this->clickedHudSlot = hudSlotId;
    this->choice = -1;
    popup->Reset();
    popup->SetMessageBoxMsg(BMG_ONLINE_MODE_QUESTION, nullptr);
    popup->PrepareButton(0, BMG_ONLINE_MODE_RWFC, nullptr, 0, this->onChoiceHandler);
    popup->PrepareButton(1, BMG_ONLINE_MODE_DIRECTJOIN, nullptr, 0, this->onChoiceHandler);
    popup->initialButtonIdx = Network::IsDirectJoinPicked() ? 1 : 0; //the mode picked last time
    //set every time: the handler stays on the box, which only this question uses in the main menu's sections
    popup->controlsManipulatorManager.SetGlobalHandler(BACK_PRESS, this->onBackPressHandler, false, false);
    this->isOpen = true;
    this->mainMenu->AddPageLayer(PAGE_VOTERANDOM_MESSAGE_BOX, 0);
}

//the box closes after this; the main menu resumes then
void OnlineModePopup::OnChoice(u32 choice, PushButton& button) {
    this->choice = choice;
}

//B: the box closes as after a click (its next page is none, so the main menu under it resumes), with no choice to act on
void OnlineModePopup::OnBackPress(u32 hudSlotId) {
    Pages::YesNoPopUp* popup = SectionMgr::sInstance->curSection->Get<Pages::YesNoPopUp>();
    if(!this->isOpen || popup == nullptr || popup->currentState != STATE_ACTIVE) return;
    this->isOpen = false;
    this->choice = -1;
    popup->EndStateAnimated(1, 0.0f);
}

void OnlineModePopup::GoOnline(Pages::MainMenu& mainMenu, u32 mode) {
    if(!Network::SetOnlineMode(static_cast<Network::OnlineMode>(mode))) {
        //Never online in the other mode than the one picked: the game says so and stays on the main menu
        Pages::MessageBoxTransparent* messageBox = SectionMgr::sInstance->curSection->Get<Pages::MessageBoxTransparent>();
        if(messageBox != nullptr) {
            messageBox->Reset();
            messageBox->SetMessageWindowText(BMG_ONLINE_MODE_FAILED, nullptr);
            mainMenu.AddPageLayer(PAGE_MESSAGE_BOX_TRANSPARENT, 0);
        }
        return;
    }
    mainMenu.OnButtonClick(*this->clickedButton, this->clickedHudSlot); //goes online: the page's own click
}

void OnlineModePopup::OnMainMenuResume(Pages::MainMenu& mainMenu) {
    OnlineModePopup& self = sInstance;
    self.isOpen = false; //the box has closed, whichever way
    if(self.clickedButton == nullptr || self.mainMenu != &mainMenu) return;
    if(self.choice < 0) return;
    const Network::OnlineMode mode = self.choice == 1 ? Network::ONLINEMODE_DIRECTJOIN : Network::ONLINEMODE_RWFC;
    self.choice = -1;
    self.GoOnline(mainMenu, mode);
}

}//namespace UI
}//namespace Pulsar
