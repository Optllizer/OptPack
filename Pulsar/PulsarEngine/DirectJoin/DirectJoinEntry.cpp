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

#include <DirectJoin/DirectJoin.hpp>
#include <DirectJoin/DirectJoinUI.hpp>
#include <DirectJoin/Net/Broadcast.hpp>
#include <Network/OnlineMode.hpp>
#include <runtimeWrite.hpp>
#include <MarioKartWii/UI/Page/Other/WFCConnect.hpp>
#include <MarioKartWii/UI/Page/Other/FriendRoom.hpp>
#include <MarioKartWii/RKNet/RKNetController.hpp>
#include <MarioKartWii/Input/InputManager.hpp>
#include <MarioKartWii/UI/Section/SectionMgr.hpp>
#include <MarioKartWii/UI/Section/SectionParams.hpp>
#include <MarioKartWii/Race/RaceData.hpp>
#include <MarioKartWii/UI/Page/Other/Disconnect.hpp>
#include <core/rvl/OS/OS.hpp>
#include <core/rvl/dvd/dvd.hpp>
#include <core/egg/Thread.hpp>
#include <MarioKartWii/RKSYS/RKSYSMgr.hpp>
#include <include/c_string.h>

extern "C" void OSSleepTicks(s64 ticks); //801aaca8

namespace Pulsar {
namespace DirectJoin {

// Not in the pack this comes from: the room server (DirectJoin.hpp's notes, DirectJoinServer/djserver.py at the repository's root). A
// host name or a dotted address (ResolveTraversalServer handles both). An empty name turns the room server off: Direct Join then works as it did without one
static const char traversalServerHost[] = "server.renverse.xyz";
static const u16 traversalServerPort = TRAVERSAL_DEFAULT_PORT;  // 47800, djserver.py's own

bool GetTraversalServer(const char*& host, u16& port) {
    if (traversalServerHost[0] == '\0') return false;
    host = traversalServerHost;
    port = traversalServerPort;
    return true;
}

// The host's registration also runs during races: the server keeps the room, and the host's router
// keeps letting its punch requests in (in the room it's FriendRoomWaitingAfterControlUpdate's)
static void TraversalRaceTick() {
    if (Mgr::IsHost()) Mgr::sInstance.TraversalHostTick();
}
static RaceFrameHook traversalRaceTick(TraversalRaceTick);

// True when serverless Direct Join was picked. In this pack that is the main menu's question
// (Retro WFC or Direct Join: UI/OnlineModePopup, Network/OnlineMode), asked every time the
// player goes online from there; the pack this comes from has a Host setting for it instead.
bool IsDirectJoinSelected() {
    return Network::IsDirectJoinPicked();
}

// Called from the DWC_LoginAsync callsite hook inside ConnectToWFC (the existing
// Network/Rating/RatingConnectionBlock.cpp::CheckVRAndLogin wrapper). By this point
// ConnectToWFC has already done all of its local, server-free init (SOStartup,
// DWC_InitFriendsMatch, recv buffers, callbacks). If Direct-Join is selected, skip the
// server login entirely and open the Host/Join flow; WFCConnect then parks at
// STATUS_AWAIT_LOGIN (connectionState never reaches idle) until the flow is ready.

// Standard IEEE 802.3 CRC32 (matches DWC and SZS checksums)
static u32 ComputeCRC32(const u8* data, u32 size) {
    u32 crc = 0xFFFFFFFF;
    for (u32 i = 0; i < size; i++) {
        crc ^= data[i];
        for (u32 j = 0; j < 8; j++) {
            crc = (crc & 1) ? (crc >> 1) ^ 0xEDB88320 : (crc >> 1);
        }
    }
    return ~crc;
}

// Checks the current license and upgrades it if it is offline.
// Returns true if an upgrade was performed.
static bool TryUpgradeOfflineProfile() {
    RKSYS::Mgr* rksys = RKSYS::Mgr::sInstance;
    if (rksys == nullptr) return false;

    const s32 id = rksys->curLicenseId;
    if (id < 0 || id >= 4) return false;

    DWC::AccUserData* userData = &rksys->licenses[id].dwcAccUserData;

    if (!DWC::CheckUserData(userData) || userData->gsProfileId == 0) {
        DWC::CreateUserData(userData, 0x524D434A); // 'RMCJ'
        userData->gsProfileId = 0x60000000 | (static_cast<u32>(OS::GetTime()) & 0x0FFFFFFF);
        userData->crc32 = ComputeCRC32(reinterpret_cast<const u8*>(userData), 0x3C);
        return true; 
    }

    return false; 
}

bool HandleLoginGate() {
    if (Mgr::IsActive()) Mgr::sInstance.Reset();
    ResetDirectJoinUIState();

    if (!IsDirectJoinSelected()) return false;

    // Upgrade the profile silently in the background
    TryUpgradeOfflineProfile();

    OS::Report("DJ: build " __DATE__ " " __TIME__ "\n");
    RequestDirectJoinEntry();
    return true; 
}

// Universal engine-level exit hook: catches any network teardown globally (disconnects, kicks, errors)
// and forces GT2 hardware socket closure before vanilla SOCleanup can corrupt the heap[cite: 3].
static void OnScheduleShutdown(RKNet::Controller* controller) {
    OS::Report("DJ-DBG: [OnScheduleShutdown] Triggered. IsActive=%d, enteredRoom=%d\n", 
               Mgr::IsActive(), Mgr::sInstance.enteredRoom);
               
    if (Mgr::IsActive() && Mgr::sInstance.enteredRoom) {
        OS::Report("DJ-DBG: [OnScheduleShutdown] Cleaning up DJ state.\n");
        Mgr::sInstance.enteredRoom = false; 
        Mgr::sInstance.CleanupOnExit();
        ResetDirectJoinUIState();
    }
    controller->shutdownScheduled = true;
}
kmBranch(0x806561a8, OnScheduleShutdown);

// Leaving the connect screen. If we are moving INTO the friend room the session must
// survive; on any other exit (user backed out, error) tear everything down so a later
// re-entry starts fresh (re-initing DWC on the live forced-online instance crashes).
static void WFCConnectOnDeactivate(Pages::WFCConnect* page) {
    OS::Report("DJ-DBG: [WFCConnectOnDeactivate] Triggered. enteredRoom=%d\n", Mgr::sInstance.enteredRoom);
    if (!Mgr::sInstance.enteredRoom) {
        Mgr::sInstance.CleanupOnExit();
        ResetDirectJoinUIState();
    }
    page->WFCConnect::OnDeactivate();
}
// vtable slot 808bfad8: see InstallPageHooks below

// Success on WFCConnect normally leads to the WFC main menu; when the Direct-Join flow
// finished its handshake we go straight to the friend room instead (the page's role
// fields were prepared by EnterFriendRoom in DirectJoinUI.cpp).
static PageId WFCConnectGetNextPage(const Pages::WFCConnect* page) {
    bool shouldEnter = ShouldEnterFriendRoom();
    PageId vanillaNext = page->WFCConnect::GetNextPage();
    OS::Report("DJ-DBG: [WFCConnectGetNextPage] ShouldEnter=%d, VanillaNext=0x%x\n", shouldEnter, vanillaNext);
    
    if (shouldEnter) {
        const PageId target = GetEnterTargetPage();  // the friend room, or the game's search for a worldwide race
        // Clear immediately so any future return to WFCConnect routes to vanilla menu
        ResetDirectJoinUIState();
        return target;
    }
    return vanillaNext;
}
// vtable slot 808bfab4: see InstallPageHooks below

// While the host sits in the friend room the WFCConnect pump no longer runs, so keep the
// LAN discovery beacon ticking from the friend-room page (self-rate-limited to ~1/s).
// This is also the safety net for the room-entry seam: StartRoom/JoinRoom (called by this
// page's OnActivate) bail SILENTLY unless connectionState is idle at that exact moment,
// leaving roomType at NONE and the page waiting forever. Detect that and retry.
static void FriendRoomWaitingAfterControlUpdate(Pages::FriendRoomWaiting* page) {
    if (Mgr::IsHost()) {
        Net::BroadcastBeaconTick();
        Mgr::sInstance.TraversalHostTick();  // the room server's registration, a keep-alive by now
    }

    // If the room disbanded or the page exited, completely clear DJ session
    if (Mgr::IsActive() && Mgr::sInstance.enteredRoom) {
        RKNet::Controller* controller = RKNet::Controller::sInstance;
        // If controller disconnected or room is no longer a friend room
        if (controller == nullptr || controller->connectionState == RKNet::CONNECTIONSTATE_SHUTDOWN) {
            OS::Report("DJ-DBG: Detected disconnection in FriendRoomWaiting. Cleaning up.\n");
            Mgr::sInstance.CleanupOnExit();
            ResetDirectJoinUIState();
            return;
        }
    }

    static u32 s_retryTimer = 0;
    if (page->currentState != STATE_ACTIVE) s_retryTimer = 0;
    
    if (Mgr::IsActive() && Mgr::sInstance.enteredRoom && page->currentState == STATE_ACTIVE) {
        RKNet::Controller* controller = RKNet::Controller::sInstance;
        if (controller != nullptr && controller->roomType == RKNet::ROOMTYPE_NONE &&
            (page->roleState == 0 || page->roleState == 1)) {
            if (++s_retryTimer >= 60) {
                s_retryTimer = 0;
                OS::Report("DJ: room start retry (role=%d phase=%d connState=%d)\n", page->roleState, page->phase,
                           controller->connectionState);
                controller->connectionState = RKNet::CONNECTIONSTATE_IDLE;
                if (page->roleState == 0) {
                    controller->StartRoom(page->localPlayerCount);
                } else {
                    controller->JoinRoom(page->friendIdx, page->localPlayerCount);
                }
            }
        } else {
            s_retryTimer = 0;
        }
    }

    page->FriendRoomWaiting::AfterControlUpdate();
}
// vtable slot 808b8e44: see InstallPageHooks below

// Not in the pack this comes from. Leaving a Direct Join room (host or guest, through the game's own leave) goes back to "Create a Room /
// Join a Room" instead of the game's Retro WFC friend menus, which are of no use without a server: FriendRoomWaiting's next page is
// 0x8D (the friends menu) for a host and 0x96 (the friend list) for a guest, after the game has left the room (ResetRH1andROOM). It goes
// back the way a player goes online from the main menu: the room's network session ends, and the online section starts over with its
// connect screen (PrepareRoleChoiceReturn waits for that end), so the next room has a fresh session, as the first one did. The connect
// screen then skips the two notices (DirectJoinUI.cpp)
static void ReturnToRoleChoice(const Pages::FriendRoomWaiting& page) {
    OS::Report("DJ: room left, back to Create a Room / Join a Room\n");
    SectionMgr* sectionMgr = SectionMgr::sInstance;
    // the session ends quietly: the section's disconnect watcher could take a late error of the closed socket for a disconnection and go
    // to the main menu (status 1 pauses it, as the game's "Disconnect from WFC?" popup does while it is up)
    Pages::DisconnectMgr* disconnectMgr = sectionMgr->curSection->Get<Pages::DisconnectMgr>();
    if (disconnectMgr != nullptr) disconnectMgr->status = 1;
    if (Mgr::IsActive()) {
        Mgr::sInstance.CleanupOnExit();  // closes the game socket, schedules the network shutdown
    } else if (RKNet::Controller::sInstance != nullptr) {
        RKNet::Controller::sInstance->ScheduleShutdown();
    }
    ResetDirectJoinUIState();
    ArmRoleChoiceReturn();
    const u32 localPlayerCount = page.localPlayerCount > 1 ? 2 : 1;
    sectionMgr->sectionParams->localPlayerCount = localPlayerCount;
    sectionMgr->SetNextSection(localPlayerCount > 1 ? SECTION_P2_WIFI : SECTION_P1_WIFI, 0);
    sectionMgr->RequestSceneChange(0, 0xFF);
}

static PageId FriendRoomWaitingGetNextPage(const Pages::FriendRoomWaiting* page) {
    const PageId next = page->nextPageId;  // what the game's own GetNextPage returns
    if (Network::IsDirectJoinPicked() && (next == PAGE_WFC_FRIENDS_MENU || next == PAGE_FRIEND_LIST)) {
        ReturnToRoleChoice(*page);
        return PAGE_NONE;  // the room's page just closes: the section change is on its way
    }
    return next;
}
// vtable slot 808b8e08: see InstallPageHooks below

// Not in the pack this comes from. A dropped connection (a host or a guest that went away, or idling too long) shows the
// disconnection screen (SECTION_WIFI_DISCONNECT_ERROR, or ..._GENERAL after the idle timeout), whose OnActivate has already ended the
// network session (Section::ScheduleDisconnection; OnScheduleShutdown above ends Direct Join's). A there goes to the main menu, for the
// errors one can leave. With Direct Join in use it goes back to "Create a Room / Join a Room" instead, as leaving a room does:
// PrepareRoleChoiceReturn waits for the session's end once the online section loads. This replaces
// DisconnectError::OnClick, whose other cases are kept as they were.
// The online section the role choice opens in (1 or 2 players on this console)
static SectionId RoleChoiceSection() {
    return SectionMgr::sInstance->sectionParams->localPlayerCount > 1 ? SECTION_P2_WIFI : SECTION_P1_WIFI;
}

// For a section change to RoleChoiceSection() whose network session is already ending: the connect screen then opens the role choice
static void ArmReturnAfterSessionEnd() {
    ResetDirectJoinUIState();
    ArmRoleChoiceReturn();
    SectionParams* params = SectionMgr::sInstance->sectionParams;
    params->localPlayerCount = params->localPlayerCount > 1 ? 2 : 1;
}

// Not in the pack this comes from. The game's Retro WFC menus (its online main menu and the VS / Battle choice after it) are of no use
// in Direct Join; the game goes to them when its search for a worldwide race is left with B, or a worldwide room in other ways. Their
// pages call this when they come up with Direct Join picked (Settings/UI/ExpWFCMainPage.cpp): back to Direct Join's first question, the
// way a left friend room goes back to it (ReturnToRoleChoice above)
void LeaveToFirstQuestion() {
    OS::Report("DJ: the game's online menu came up, back to Direct Join's first question\n");
    SectionMgr* sectionMgr = SectionMgr::sInstance;
    Pages::DisconnectMgr* disconnectMgr = sectionMgr->curSection->Get<Pages::DisconnectMgr>();
    if (disconnectMgr != nullptr) disconnectMgr->status = 1;
    if (Mgr::IsActive()) {
        Mgr::sInstance.CleanupOnExit();
    } else if (RKNet::Controller::sInstance != nullptr) {
        RKNet::Controller::sInstance->ScheduleShutdown();
    }
    ArmReturnAfterSessionEnd();
    sectionMgr->SetNextSection(RoleChoiceSection(), 0);
    sectionMgr->RequestSceneChange(0, 0xFF);
}

static void DisconnectErrorOnClick(Pages::DisconnectError* page, u32 hudSlotId) {
    SectionMgr* sectionMgr = SectionMgr::sInstance;
    const u32 errorType = page->errorType;
    if (sectionMgr->curSection->sectionId != SECTION_WIFI_DISCONNECT_GENERAL && errorType != 1 && errorType != 2 && errorType != 4) {
        return;  // the game's own: no way out of this one
    }
    if (Network::IsDirectJoinPicked()) {
        OS::Report("DJ: disconnected (type %d, code %d), back to Create a Room / Join a Room\n", errorType, page->error);
        ArmReturnAfterSessionEnd();
        page->ChangeSectionBySceneChange(RoleChoiceSection(), 0, 0.0f);
        return;
    }
    page->ChangeSectionBySceneChange(SECTION_MAIN_MENU_FROM_MENU, 0, 0.0f);
}
kmBranch(0x80649fd8, DisconnectErrorOnClick);

// Not in the pack this comes from. Quitting a race from the online pause (Network/OnlinePause.cpp, whose Quit confirmation ends the
// network session) goes to the main menu: RaceMenu's quit branch takes SECTION_MAIN_MENU_FROM_MENU's music, then changes to it. In a
// Direct Join room it goes back to "Create a Room / Join a Room" instead, as leaving a room does. Only that
// branch's two calls change; every other quit keeps the main menu.
static bool IsDirectJoinRaceQuit(SectionId target) {
    if (target != SECTION_MAIN_MENU_FROM_MENU || !Network::IsDirectJoinPicked()) return false;
    const Racedata* racedata = Racedata::sInstance;
    if (racedata == nullptr) return false;
    const GameMode mode = racedata->menusScenario.settings.gamemode;
    if (mode == MODE_PUBLIC_VS || mode == MODE_PUBLIC_BATTLE) return true;  // a worldwide room's (DirectWorldwide.cpp)
    return mode >= MODE_PRIVATE_VS && mode <= MODE_PRIVATE_BATTLE;  // a friend room's race or battle, as the online pause's
}

static u32 RaceQuitSoundId(SectionId target) {
    return Section::GetSoundId(IsDirectJoinRaceQuit(target) ? RoleChoiceSection() : target);
}
kmCall(0x8085a43c, RaceQuitSoundId);  // Section::GetSoundId(SECTION_MAIN_MENU_FROM_MENU)

static void RaceQuitChangeSection(Page* page, SectionId target, u32 animDirection, float animLength) {
    if (IsDirectJoinRaceQuit(target)) {
        OS::Report("DJ: quit the race, back to Create a Room / Join a Room\n");
        ArmReturnAfterSessionEnd();
        target = RoleChoiceSection();
    }
    page->ChangeSectionBySceneChange(target, animDirection, animLength);
}
kmCall(0x8085a46c, RaceQuitChangeSection);  // the page's ChangeSectionBySceneChange(SECTION_MAIN_MENU_FROM_MENU), a bctrl

static bool IsNetworkDown() {
    const RKNet::Controller* controller = RKNet::Controller::sInstance;
    if (controller == nullptr || controller->taskThread == nullptr) return true;
    return !controller->taskThread->isTaskExist() && controller->connectionState == RKNet::CONNECTIONSTATE_SHUTDOWN;
}

// The online section after a left room. The room's session ends on the network thread meanwhile: wait for it here, while the screen is
// black and before the section's pages start (the connect screen would find the old session still up and skip connecting), 10 seconds at
// most. Then clear what it leaves, as going online from the main menu does: the network's last errors (which the new section's disconnect
// watcher would act on), DWC's error and Pulsar's network state (Network::SetOnlineMode)
static void PrepareRoleChoiceReturn() {
    if (!IsRoleChoiceReturnArmed()) return;
    const SectionId id = SectionMgr::sInstance->curSection->sectionId;
    if (id != SECTION_P1_WIFI && id != SECTION_P2_WIFI) {  // somewhere else after all (a disconnection's error screen...)
        DisarmRoleChoiceReturn();
        return;
    }
    const s64 frame = OS::GetTimerClock() / 60;
    for (int i = 0; i < 10 * 60 && !IsNetworkDown(); ++i) OSSleepTicks(frame);
    if (!IsNetworkDown()) {
        OS::Report("DJ: the left room's network session didn't end, no return to the role choice\n");
        DisarmRoleChoiceReturn();
        return;
    }
    RKNet::Controller* controller = RKNet::Controller::sInstance;
    if (controller != nullptr) {
        controller->errorParams.errorParam1 = 0;
        controller->errorParams.dwcErrorCode = 0;
    }
    Network::SetOnlineMode(Network::ONLINEMODE_DIRECTJOIN);
}
static SectionLoadHook prepareRoleChoiceReturn(PrepareRoleChoiceReturn);

static void WFCConnectAfterControlUpdate(Pages::WFCConnect *page) {
    Input::Manager *inputManager = Input::Manager::sInstance;
    bool backHeld = false;
    if (inputManager != nullptr) {
        for (u32 i = 0; i < 4; ++i) {
            if ((inputManager->realControllerHolders[i].uiinputStates[0].buttonActions & 2) != 0) backHeld = true;
        }
    }
    TrackRoleBack(backHeld);

    // 1. Snapshot the UI state before PollUI advances any animations. B on the role popup isn't erased once it may leave Direct Join
    // (DirectJoinUI.cpp's CanLeaveFromRoleChoice): it takes the disconnect below, as on the notices
    bool isDjActive = IsUIActive();
    const bool canLeave = CanLeaveFromRoleChoice();
    const bool isRoleUnderKind = IsRoleChoiceUnderKind();
    bool isProtected = IsProtectedStep() && !canLeave;

    DirectJoinPump();
    DirectJoinUIPoll();

    if (inputManager == nullptr) {
        page->WFCConnect::AfterControlUpdate();
        return;
    }

    for (u32 i = 0; i < 4; ++i) {
        Input::UIState &state = const_cast<Input::UIState&>(inputManager->realControllerHolders[i].uiinputStates[0]);
        
        if (page->status >= Pages::WFCConnect::STATUS_INIT_CONNECTION && 
            page->status <= Pages::WFCConnect::STATUS_AWAIT_FRIEND_INFO && 
            (state.buttonActions & 2) != 0) {
            
            // Only intercept the button if DirectJoin menus are on screen
            if (isDjActive) {
                // Not in the pack this comes from: B on the role's question, when the worldwide / friend room one came before it,
                // goes back to that one
                if (isRoleUnderKind) {
                    if (canLeave) RoleChoiceBack();
                    state.buttonActions &= ~0x2;
                    break;
                }
                // 2. Protected Screens (Numpad & Ask Role)
                if (isProtected) {
                    // Erase 'B' so it doesn't trigger the vanilla disconnect.
                    // The Numpad naturally processes it as a backspace earlier in the frame.
                    state.buttonActions &= ~0x2;
                    break; 
                }

                // 3. Unprotected Screens: Universal Brute-Force Disconnect
                SectionMgr::sInstance->curSection->ScheduleDisconnection();
                page->OnDisconnect();

                // Hardware Socket Cleanup
                if (Mgr::IsActive()) {
                    Mgr::sInstance.CleanupOnExit();
                }
                ResetDirectJoinUIState();
                
                return; // Block vanilla from processing the frame
            }
        }
    }
    
    // Vanilla update handles everything else
    page->WFCConnect::AfterControlUpdate();
}
// vtable slot 808bfaf0: see InstallPageHooks below

// The page hooks above are vtable slots of Pages::WFCConnect (808bfaa4) and
// Pages::FriendRoomWaiting (808b8df8); GetNextPage's is this pack's own. The pack this comes from writes the others with
// kmWritePointer when the code is loaded. In this pack they are written when the first
// section loads instead, and only on the discs whose vtables were found in the game's own
// files (PAL, NTSC-U, NTSC-J = Network::IsDirectJoinSupported):
//  - GameSource/versions.txt has no place for them on Korean discs, where Kamek would keep
//    the PAL addresses and write into other data;
//  - that pack's NTSC-U place for the FriendRoomWaiting vtable (0x6430 below PAL's) is float
//    data: the vtable is 0x1bf0 above PAL's there (versions.txt here has the right one).
// The slots only change what the pages do while Direct Join is in use: with Retro WFC picked
// they go straight on to the game's own functions.
kmRuntimeUse(0x808bfad8);
kmRuntimeUse(0x808bfab4);
kmRuntimeUse(0x808bfaf0);
kmRuntimeUse(0x808b8e44);
kmRuntimeUse(0x808b8e08);  // FriendRoomWaiting::GetNextPage's slot, not in the pack this comes from (holds 805de844, 8062ed54 on NTSC-U, 805de120 on NTSC-J)
static void InstallPageHooks() {
    static bool s_installed = false;
    if (s_installed || !Network::IsDirectJoinSupported()) return;
    s_installed = true;
    *reinterpret_cast<u32*>(kmRuntimeAddr(0x808bfad8)) = (u32)&WFCConnectOnDeactivate;
    *reinterpret_cast<u32*>(kmRuntimeAddr(0x808bfab4)) = (u32)&WFCConnectGetNextPage;
    *reinterpret_cast<u32*>(kmRuntimeAddr(0x808bfaf0)) = (u32)&WFCConnectAfterControlUpdate;
    *reinterpret_cast<u32*>(kmRuntimeAddr(0x808b8e44)) = (u32)&FriendRoomWaitingAfterControlUpdate;
    *reinterpret_cast<u32*>(kmRuntimeAddr(0x808b8e08)) = (u32)&FriendRoomWaitingGetNextPage;
}
static SectionLoadHook installPageHooks(InstallPageHooks);

}  // namespace DirectJoin
}  // namespace Pulsar
