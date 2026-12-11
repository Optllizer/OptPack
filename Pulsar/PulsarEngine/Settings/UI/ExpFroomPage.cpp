#include <MarioKartWii/UI/Page/Other/Globe.hpp>
#include <MarioKartWii/3D/GlobeMgr.hpp>
#include <PulsarSystem.hpp>
#include <Settings/UI/ExpFroomPage.hpp>
#include <UI/TeamSelect/TeamSelect.hpp>
#include <UI/UI.hpp>
#include <Settings/UI/ExpWFCMainPage.hpp>
#include <DirectJoin/DirectJoin.hpp>
#include <DirectJoin/JoinCode.hpp>
#include <MarioKartWii/UI/Layout/ControlLoader.hpp>
#include <MarioKartWii/UI/Text/Text.hpp>
#include <include/c_wchar.h>

namespace Pulsar {
namespace UI {

kmWrite32(0x805d8260, 0x60000000); //nop initcontrolgroup

/*The Direct Join room code goes in the middle of the top bar (TopMenuOverlay's bg/MenuObiTop), right above the Mii heads: the friend room
puts them in a row centered on x 0 at y 136 (FriendRoomManager::AfterControlUpdate, 50 apart), so a host alone has its head in the middle.
Its look is the globe's friend code line under a Mii name (globe/NameWindow's user_id and its shadow, kart_kanji_font at 25.8), with the
name and flag hidden. The text box is centered on the control: x 0 in both formats.
Above the heads, the bar's teal line is at y 194 and the screen ends at 228. Left of the heads the line rises to a spike (y 205 at its top;
x -107 in 16:9, where the bar is stretched, -79 in 4:3), so the text stays above y 207: at scale 0.75 the line's center is 12 x 0.75 under
the control, its base line 8.4 x 0.75 under that center, and capitals about 13 tall. "Room Code: 1234-5678-9012" is 255 wide*/
static const float roomCodeScale = 0.75f;
static const float roomCodeY = 224.5f; //the text's center at 215.5: base line at 209.2, tops at about 222

static void LoadRoomCode(LayoutUIControl& control) {
    static const char* noAnimGroups[2] = { nullptr, nullptr }; //the brctr has no groups, but a nullptr list is never safe
    ControlLoader loader(&control);
    loader.Load("globe", "NameWindow", "Name", noAnimGroups);
    control.SetPaneVisibility("mii_name_null", false);
    control.SetPaneVisibility("flag_null", false);
    PositionAndScale& place = control.positionAndscale[0];
    place.position.x = 0.0f;
    place.position.y = roomCodeY;
    place.scale.x = roomCodeScale;
    place.scale.z = roomCodeScale;
    control.CalcPositions();
    control.isHidden = true;
}

ExpFroom::ExpFroom() : areControlsHidden(false), roomCodeShown(0), isRoomCodeSet(false) {
        this->onSettingsClickHandler.subject = this;
        this->onSettingsClickHandler.ptmf = &ExpFroom::OnSettingsButtonClick;
        this->onTeamsClickHandler.subject = this;
        this->onTeamsClickHandler.ptmf = &ExpFroom::OnTeamsButtonClick;
        this->onKickClickHandler.subject = this;
        this->onKickClickHandler.ptmf = &ExpFroom::OnKickButtonClick;
        this->onButtonSelectHandler.ptmf = &ExpFroom::ExtOnButtonSelect;
}

void ExpFroom::OnInit() {

    this->InitControlGroup(9); //5 usually + settings, teams and kick buttons + the Direct Join room code
    FriendRoom::OnInit();

    this->AddControl(5, settingsButton, 0);
    this->settingsButton.Load(UI::buttonFolder, "Settings1P", "Settings", 1, 0, false);
    this->settingsButton.buttonId = 5;
    this->settingsButton.SetOnClickHandler(this->onSettingsClickHandler, 0);
    this->settingsButton.SetOnSelectHandler(this->onButtonSelectHandler);
    this->topSettingsPage = SettingsPanel::id;

    this->AddControl(6, teamsButton, 0);
    this->teamsButton.Load(UI::buttonFolder, "FroomButton", "Teams", 1, 0, false);
    this->teamsButton.buttonId = 6;
    this->teamsButton.SetOnClickHandler(this->onTeamsClickHandler, 0);
    this->teamsButton.SetOnSelectHandler(this->onButtonSelectHandler);

    this->AddControl(7, kickButton, 0);
    this->kickButton.Load(UI::buttonFolder, "FroomButton", "Kick", 1, 0, false);
    this->kickButton.buttonId = 7;
    this->kickButton.SetOnClickHandler(this->onKickClickHandler, 0);
    this->kickButton.SetOnSelectHandler(this->onButtonSelectHandler);

    this->AddControl(8, this->roomCode, 0);
    LoadRoomCode(this->roomCode);
    this->isRoomCodeSet = false;
}

void ExpFroom::OnResume() {
    if(this->areControlsHidden) GlobeMgr::sInstance->DisplayMii();
    this->areControlsHidden = false;
    FriendRoom::OnResume();
}

void ExpFroom::OnActivate() {
    this->isRoomCodeSet = false; //a new room can have a new code
    ExpWFCModeSel::ClearModeContexts();
    System::sInstance->netMgr.region = 0x36B;
    FriendRoom::OnActivate();
}
void ExpFroom::ExtOnButtonSelect(PushButton& button, u32 hudSlotId) {
    if(button.buttonId == 5) {
        u32 bmgId = BMG_SETTINGS_BOTTOM + 1;
        if(this->topSettingsPage == PAGE_VS_TEAMS_VIEW) bmgId += 1;
        else if(this->topSettingsPage == PAGE_BATTLE_MODE_SELECT) bmgId += 2;
        this->bottomText.SetMessage(bmgId, 0);
    }
    else if(button.buttonId == 6) this->bottomText.SetMessage(BMG_TEAMS_BOTTOM, 0);
    else if (button.buttonId == 7) this->bottomText.SetMessage(BMG_KICK_BOTTOM, 0);
    else this->OnButtonSelect(button, hudSlotId);
}

void ExpFroom::OnSettingsButtonClick(PushButton& button, u32 hudSlotId) {
    this->areControlsHidden = true;
    ExpSection::GetSection()->GetPulPage<SettingsPanel>()->prevPageId = PAGE_FRIEND_ROOM;
    this->AddPageLayer(static_cast<PageId>(this->topSettingsPage), 0);
}

void ExpFroom::OnTeamsButtonClick(PushButton& button, u32 hudSlotId) {
    this->areControlsHidden = true;
    this->AddPageLayer(static_cast<PageId>(PULPAGE_TEAMSELECT), 0);
}

void ExpFroom::OnKickButtonClick(PushButton& button, u32 hudSlotId) {
    this->areControlsHidden = true;
    this->AddPageLayer(static_cast<PageId>(PULPAGE_ROOMKICK), 0);
}

void ExpFroom::AfterControlUpdate() {
    FriendRoom::AfterControlUpdate();
    //Direct Join rooms are made and joined with a room code: no friend roster to add to
    if(DirectJoin::Mgr::IsActive()) {
        this->addFriendsButton.isHidden = true;
        this->addFriendsButton.manipulator.inaccessible = true;
    }
    const Section* section = SectionMgr::sInstance->curSection;
    Pages::Globe* globe = section->Get<Pages::Globe>();
    Pages::FriendRoomWaiting* waiting = section->Get<Pages::FriendRoomWaiting>();
    Pages::FriendRoomManager* mgr = section->Get<Pages::FriendRoomManager>();

    const bool hidden = this->areControlsHidden;
    this->messagesButton.isHidden = hidden;
    this->backButton.isHidden = hidden;
    this->bottomText.isHidden = hidden;
    this->settingsButton.isHidden = hidden;
    this->teamsButton.isHidden = hidden;
    globe->message.isHidden = hidden;
    globe->miiName.isHidden = hidden;
    for(FriendMatchingPlayer* player = &mgr->miiIcons[0]; player < &mgr->miiIcons[24]; player++) player->isHidden = hidden;
    mgr->titleText.isHidden = hidden;
    if(hidden) { //these get updated by the game too, so only need to update their isHidden when they should be forced hidden
        this->startButton.isHidden = hidden;
        this->addFriendsButton.isHidden = hidden;
        waiting->messageWindow.isHidden = hidden;
        mgr->busySymbol.isHidden = hidden;
        GlobeMgr* globeMgr = GlobeMgr::sInstance;
        globeMgr->earthmodel->isMiiShown = false;
        globeMgr->ResetGlobeMii();

    }
    else { //if controls are enabled, teamsButton is only visible for hosts when >2players in room
        const RKNet::Controller* controller = RKNet::Controller::sInstance;
        const RKNet::ControllerSub& sub = controller->subs[controller->currentSub];
        bool teamHidden = true;
        if(sub.hostAid == sub.localAid && sub.playerCount >= 2) teamHidden = false;
        this->teamsButton.isHidden = teamHidden;
        this->teamsButton.manipulator.inaccessible = teamHidden;
    }
    this->kickButton.isHidden = this->teamsButton.isHidden;
    this->kickButton.manipulator.inaccessible = this->teamsButton.isHidden;
    this->UpdateRoomCode(hidden);
}

//Only on the Direct Join host's screen, from when its code exists (the room is made after that, so always in the room), as long as the
//room's controls show (not under the settings, teams and kick pages)
void ExpFroom::UpdateRoomCode(bool hidden) {
    const DirectJoin::Mgr& mgr = DirectJoin::Mgr::sInstance;
    const bool hasCode = DirectJoin::Mgr::IsHost() && (mgr.stage == DirectJoin::STAGE_HOST_READY || mgr.stage == DirectJoin::STAGE_IN_ROOM);
    this->roomCode.isHidden = hidden || !hasCode;
    if(!hasCode) {
        this->isRoomCodeSet = false;
        return;
    }
    if(this->isRoomCodeSet && this->roomCodeShown == mgr.joinCode) return;
    static wchar_t text[40]; //"Room Code: " and the code's 14 characters
    wchar_t code[16];
    DirectJoin::FormatJoinCode(mgr.joinCode, code, 16);
    swprintf(text, 40, L"Room Code: %ls", code);
    Text::Info info;
    info.strings[0] = text;
    this->roomCode.SetTextBoxMessage("user_id", BMG_TEXT, &info);
    this->roomCode.SetTextBoxMessage("user_id_shadow", BMG_TEXT, &info);
    this->roomCodeShown = mgr.joinCode;
    this->isRoomCodeSet = true;
}

void ExpFroom::OnMessageBoxClick(Pages::MessageBoxTransparent* msgBoxPage) {
    Section* section = SectionMgr::sInstance->curSection;
    section->activePages[section->layerCount - 1] = msgBoxPage;
    section->layerCount--;
}

void FixLayerCountOnMsgBoxClick(Pages::MessageBoxTransparent* msgBoxPage) {
    Section* section = SectionMgr::sInstance->curSection;
    if(section->layerCount == 9) {
        section->activePages[section->layerCount] = nullptr;
        section->layerCount--;
    }
    msgBoxPage->Reset();
}
kmCall(0x805d860c, FixLayerCountOnMsgBoxClick);

}//namespace UI
}//namespace Pulsar