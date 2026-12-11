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
 
#include <DirectJoin/DirectJoinUI.hpp>
#include <DirectJoin/DirectJoin.hpp>
#include <DirectJoin/JoinCode.hpp>
#include <MarioKartWii/UI/Section/SectionMgr.hpp>
#include <MarioKartWii/UI/Page/Other/YesNo.hpp>
#include <MarioKartWii/UI/Page/Other/Message.hpp>
#include <MarioKartWii/UI/Page/Other/ActionLess.hpp>
#include <MarioKartWii/UI/Page/Other/RegisterFriend.hpp>
#include <MarioKartWii/UI/Page/Other/WFCConnect.hpp>
#include <MarioKartWii/UI/Page/Other/FriendRoom.hpp>
#include <MarioKartWii/RKNet/RKNetController.hpp>
#include <MarioKartWii/UI/Text/Text.hpp>
#include <UI/UI.hpp>
#include <include/c_wchar.h>

namespace Pulsar {
namespace DirectJoin {

// Lazily placement-new'd on first use so Page::Page() runs when the game is up, not at
// boot-time static init (which crashes). Aligned storage, never freed.
static u64 s_controllerBuf[(sizeof(Controller) + 7) / 8];
static Controller* s_controller = nullptr;

Controller& Controller::Get() {
    if (s_controller == nullptr) s_controller = new (s_controllerBuf) Controller();
    return *s_controller;
}

Controller::Controller() {
    onRoleHandler.subject = this;
    onRoleHandler.ptmf = &Controller::OnRoleClick;
    onCodeOkHandler.subject = this;
    onCodeOkHandler.ptmf = &Controller::OnCodeOk;
}

static UIStep s_step = UISTEP_NONE;
static u32 s_prepFrames = 0;
static bool s_pendingEntry = false;  // open the role popup on the next poll
static bool s_shouldEnterRoom = false;  // WFCConnect::GetNextPage should return the friend room
static u32 s_enterWatchdog = 0;  // frames spent in UISTEP_ENTERING
static PageId s_pendingLayer = PAGE_NONE;  // pushed once the section's layer stack is settled
static Page* s_pendingLayerFrom = nullptr;
static u32 s_pendingLayerFrames = 0;
static bool s_sawHostWait = false;  // guest: the "waiting for the host" text was shown
static Pages::MessageBox* s_statusBox = nullptr;
static bool s_sawStatusActive = false;  // status box reached ACTIVE at least once
static Pages::RegisterFriend* s_numpad = nullptr;
static bool s_numpadHandlerSwapped = false;
static wchar_t s_text[256];
static wchar_t s_text2[256];
static Pages::AutoEnding* s_actionLessBox = nullptr;
// Not in the pack this comes from. Set when a Direct Join room is left (DirectJoinEntry.cpp's ReturnToRoleChoice): the next connect screen
// then opens "Create a Room / Join a Room" at once, without the two notices. ResetDirectJoinUIState leaves it alone, as the new session's
// login gate resets the UI before the entry reads it
static bool s_roleChoiceReturn = false;
// B on the role popup leaves Direct Join, but only once B has been up since the popup came: B still held from the number pad (where it
// erases digits, and closes the pad when it is empty) doesn't
static bool s_roleBackReleased = false;

void ArmRoleChoiceReturn() { s_roleChoiceReturn = true; }
bool IsRoleChoiceReturnArmed() { return s_roleChoiceReturn; }
void DisarmRoleChoiceReturn() { s_roleChoiceReturn = false; }

void ResetDirectJoinUIState() {
    OS::Report("DJ-DBG: [ResetDirectJoinUIState] Clearing UI flags.\n");
    s_step = UISTEP_NONE;
    s_prepFrames = 0;
    s_pendingEntry = false;
    s_shouldEnterRoom = false; // This flag determines if we get sent back to the room
    s_statusBox = nullptr;
    s_sawStatusActive = false;
    s_actionLessBox = nullptr;
    s_numpad = nullptr;
    s_numpadHandlerSwapped = false;
    s_enterWatchdog = 0;
    s_pendingLayer = PAGE_NONE;
    s_pendingLayerFrom = nullptr;
    s_pendingLayerFrames = 0;
    s_sawHostWait = false;
    s_roleBackReleased = false;
}
void RequestDirectJoinEntry() {
    ResetDirectJoinUIState();
    Mgr::sInstance.Reset();
    s_pendingEntry = true;
}

static const wchar_t* GetNatString() {
    Mgr& mgr = Mgr::sInstance;
    if (mgr.publicIp == 0) return L"OFFLINE";
    if (mgr.portMapped) return L"OPEN";
    if (mgr.cgnatSuspected) return L"STRICT";
    return L"MODERATE";
}

// Not in the pack this comes from: whether the room server has the room, when there is one (GetTraversalServer)
static const wchar_t* GetRoomServerString() {
    const char* host = nullptr;
    u16 port = 0;
    if (!GetTraversalServer(host, port)) return nullptr;
    const Mgr& mgr = Mgr::sInstance;
    if (mgr.traversalTaken) return L"code in use";
    if (mgr.traversalRegistered) return L"connected";
    if (mgr.traversalIp == 0) return L"not found";
    return L"no answer";
}

bool ShouldEnterFriendRoom() { return s_shouldEnterRoom; }

static Section* CurSection() {
    if (SectionMgr::sInstance == nullptr) return nullptr;
    return SectionMgr::sInstance->curSection;
}

static Pages::WFCConnect* CurWFC() {
    Section* section = CurSection();
    if (section == nullptr) return nullptr;
    return section->Get<Pages::WFCConnect>();
}

// The game's layer stack is 10 pages from Section+0x354, the top at [layerCount - 1]. Section.hpp
// declares pages[0xD2] and activePages[11] from 0x350, but the game has 0xD3 page slots, so its
// layer i is activePages[i + 1] in that header (as ExpCupSelect::IsTopLayer and ExpSection's own
// push already use it). The pack this comes from has the same header and read activePages[i]:
// the slot below every layer, so the check below never saw the TOP layer - the one closing.
// Popups were then pushed on top of closing ones, which stayed in the stack (the same page
// pushed again over itself even stays there deactivated for good), until all 10 slots were
// full: the game's pop of a full stack then sets layerCount to -1 (see the RemovePageLayers
// patch below), and the next pop crashed (the friend room entry on the guest).
static const u32 maxLayers = 10;
static Page* LayerAt(const Section* section, u32 i) {
    return section->activePages[i + 1];
}

// Section::UpdateLayers only ever pops the TOP layer: a page that ends while another layer
// sits above it is stuck in activePages in STATE_EXITED forever, is never deactivated, and
// blocks every pop/OnResume below it. Our popups all open from another popup's click
// handler (which ends that popup), so pushing straight away from the handler would stack a
// layer on top of an exiting page - the request is queued instead and issued once nothing
// in the stack is mid-exit. Entering/activating layers are fine: those still pop in order.
static bool LayersSettled(const Section* section) {
    if (section->layerCount == 0 || section->layerCount > maxLayers) return false;
    for (u32 i = 0; i < section->layerCount; ++i) {
        const Page* page = LayerAt(section, i);
        if (page == nullptr) continue; // Skip null pointers instead of deadlocking
        const PageState state = page->currentState;
        if (state == STATE_EXITING || state == STATE_EXITED) return false;
    }
    return true;
}

// Not in the pack this comes from. A popup is only pushed if it isn't in the stack already (the
// same page twice would leave one of them there deactivated for good) and if it doesn't fill the
// 10th and last slot (a full stack can't be popped safely). Until then the request stays queued.
static bool CanPushLayer(const Section* section, PageId id) {
    if (section->layerCount + 1 >= maxLayers) return false;
    const Page* page = section->pages[id];
    for (u32 i = 0; i < section->layerCount; ++i) {
        if (LayerAt(section, i) == page) return false;
    }
    return true;
}

// Section::RemovePageLayers (which only EnterFriendRoom uses: the game never calls it) clears
// the slot ABOVE the top layer before lowering layerCount: activePages[layerCount], 0x354 +
// layerCount * 4. With all 10 layers in use that is layerCount itself (0x37c), so a pop from a
// full stack set it to 0 and then -1. Clear the removed slot (0x350 + layerCount * 4) instead.
kmWrite32(0x80623354, 0x93e30350);  // stw r31, 0x350(r3), was stw r31, 0x354(r3)

// `from` is the page the layer is pushed from (Page::AddPageLayer also reinits that page's
// input manager, which the section-level push does not do); it falls back to the connect
// page if it went away while the request was queued.
static void RequestLayer(PageId id, Page* from) {
    s_pendingLayer = id;
    s_pendingLayerFrom = from;
    s_pendingLayerFrames = 0;
}

static void IssuePendingLayer(Section* section) {
    const PageId id = s_pendingLayer;
    Page* from = s_pendingLayerFrom;
    s_pendingLayer = PAGE_NONE;
    s_pendingLayerFrom = nullptr;
    if (from == nullptr || from->currentState != STATE_ACTIVE) from = CurWFC();
    if (from != nullptr) {
        from->AddPageLayer(id, 0);
    } else {
        section->AddPageLayerAnimated(id, 0);
    }
}

static void ShowActionLess(u32 bmgId, const Text::Info* info = nullptr) {
    Section* section = CurSection();
    if (section == nullptr) return;
    
    // Grab the standard AutoEnding page instead
    Pages::AutoEnding* box = section->Get<Pages::AutoEnding>();
    if (box == nullptr) return;
    
    box->SetMessageWindowText(bmgId, info);
    s_actionLessBox = box;
    
    // Request the AutoEnding ID
    RequestLayer(Pages::AutoEnding::id, section->GetTopLayerPage());
}

static void ShowActionLess(wchar_t* text) {
    Text::Info info;
    info.strings[0] = text;
    ShowActionLess(UI::BMG_TEXT, &info);
}

// Prepare the shared MessageBox with a one-string message and queue it; it stays
// addressable via s_statusBox for in-place refreshes (host code / guest search progress).
static void ShowMessage(u32 bmgId, const Text::Info* info = nullptr) {
    Section* section = CurSection();
    if (section == nullptr) return;
    Pages::MessageBox* box = section->Get<Pages::MessageBox>();
    if (box == nullptr) return;
    box->Reset();
    box->SetMessageWindowText(bmgId, info);
    box->nextPageId = PAGE_NONE;
    s_statusBox = box;
    s_sawStatusActive = false;
    RequestLayer(Pages::MessageBox::id, section->GetTopLayerPage());
}

static void ShowMessage(wchar_t* text) {
    Text::Info info;
    info.strings[0] = text;
    ShowMessage(UI::BMG_TEXT, &info);
}

static bool StatusBoxActive() {
    return s_statusBox != nullptr && s_statusBox->currentState == STATE_ACTIVE;
}

// The status MessageBox was shown and the user has since dismissed it (pressing A ends the
// page, so it leaves STATE_ACTIVE). Entering the room while it is still animating out is
// fine now that EnterFriendRoom collapses the layer stack itself.
static bool StatusBoxDismissed() {
    if (!s_sawStatusActive) return false;
    if (s_statusBox == nullptr) return true;
    return s_statusBox->currentState != STATE_ACTIVE;
}

static void RefreshStatusBox(u32 bmgId, const Text::Info* info = nullptr) {
    if (s_statusBox == nullptr) return;
    s_statusBox->SetMessageWindowText(bmgId, info);
}

static void RefreshStatusBox(wchar_t* text) {
    if (s_statusBox == nullptr) return;
    Text::Info info;
    info.strings[0] = text;
    s_statusBox->SetMessageWindowText(UI::BMG_TEXT, &info);
}

static void AskRole() {
    Section* section = CurSection();
    if (section == nullptr) return;
    Pages::YesNoPopUp* box = section->Get<Pages::YesNoPopUp>();
    if (box == nullptr) return;
    
    box->Reset();
    box->SetMessageBoxMsg(UI::BMG_DJ_ASK_ROLE, nullptr);

    box->PrepareButton(0, UI::BMG_DJ_HOST, nullptr, 0, Controller::Get().onRoleHandler);
    box->PrepareButton(1, UI::BMG_DJ_JOIN, nullptr, 0, Controller::Get().onRoleHandler);
    box->initialButtonIdx = 0;
    RequestLayer(Pages::YesNoPopUp::id, CurWFC());
}

void Controller::OnRoleClick(u32 choice, PushButton& button) {
    Mgr& mgr = Mgr::sInstance;
    // The YesNo popup ends itself on this click; both branches queue their page so it is
    // pushed only after that popup has actually been popped.
    if (choice == 0) {  // Host
        mgr.StartHost();
        s_step = UISTEP_HOST_PREP;
        s_prepFrames = 0;
        ShowActionLess(UI::BMG_DJ_HOST_PREP); // Updated
    } else {  // Join
        mgr.StartJoin();
        s_step = UISTEP_GUEST_ENTER_CODE;
        RequestLayer(PAGE_REGISTER_FRIEND, CurWFC());
    }
}

// Numpad OK: decode the 12-digit room code (a mistyped code is caught immediately).
void Controller::OnCodeOk(PushButton& button, u32 hudSlotId) {
    if (s_numpad == nullptr) return;
    const u64 sum = s_numpad->numericBox.ComputeSum();
    u32 ip = 0;
    u32 variant = 0;
    const CodeError err = DecodeJoinCode(sum, ip, variant);
    
    if (err != CODE_OK) {
        ShowMessage(UI::BMG_DJ_INVALID_CODE);
        s_step = UISTEP_MESSAGE; // Route to the terminal message state
        
        // Close the numpad safely
        s_numpad->EndStateAnimated(1, 0.0f);
        s_numpad = nullptr;
        s_numpadHandlerSwapped = false;
        return;
    }
    
    Mgr::sInstance.joinCode = sum;  // what the guest looks up on the room server (DirectTransport.cpp)
    Mgr::sInstance.SetJoinTarget(ip, variant);
    s_step = UISTEP_GUEST_SEARCH;
    s_prepFrames = 0; // Reset frame counter for the 60-second timeout
    
    // Close the numpad
    s_numpad->EndStateAnimated(1, 0.0f);
    s_numpad = nullptr;
    s_numpadHandlerSwapped = false;
    
    // Use the standard BMG lookup just like the rest of the flow
    ShowActionLess(UI::BMG_DJ_LOOKING);
}

// Once the numpad is up, redirect its OK button to our handler (a plain subject+ptmf swap,
// the mechanism every page uses) so we never patch a game function entry.
static void EnsureNumpadHandler() {
    if (s_step != UISTEP_GUEST_ENTER_CODE || s_numpadHandlerSwapped) return;
    Section* section = CurSection();
    if (section == nullptr) return;
    Pages::RegisterFriend* numpad = section->Get<Pages::RegisterFriend>();
    if (numpad == nullptr || numpad->currentState != STATE_ACTIVE) return;
    s_numpad = numpad;
    numpad->okButton.SetOnClickHandler(Controller::Get().onCodeOkHandler, 0);
    s_numpadHandlerSwapped = true;
}

bool IsProtectedStep() {
    // True if we are on the Host/Join selection OR typing the 12-digit code
    return s_step == UISTEP_ASK_ROLE || s_step == UISTEP_GUEST_ENTER_CODE;
}

void TrackRoleBack(bool backHeld) {
    if (s_step != UISTEP_ASK_ROLE) {
        s_roleBackReleased = false;
        return;
    }
    if (!backHeld) s_roleBackReleased = true;
}

// Not in the pack this comes from: there, B did nothing on the role popup, which was fine with the room's leave going to the game's
// Retro WFC menus (B from there goes to the main menu). Now that leaving a room comes back to this popup, B on it is the way out of
// Direct Join: the connect screen's own disconnect, as B on the notices. Only on the popup itself, settled and on top
bool CanLeaveFromRoleChoice() {
    if (s_step != UISTEP_ASK_ROLE || !s_roleBackReleased || s_pendingLayer != PAGE_NONE) return false;
    Section* section = CurSection();
    if (section == nullptr) return false;
    Pages::YesNoPopUp* box = section->Get<Pages::YesNoPopUp>();
    return box != nullptr && box->currentState == STATE_ACTIVE && section->GetTopLayerPage() == box;
}

bool IsUIActive() {
    // True if any DirectJoin UI step is running, or if a connection is active
    return s_step != UISTEP_NONE || s_pendingEntry || Mgr::IsActive();
}

// Not in the pack this comes from. The game's waiting boxes (Pages::AutoEnding: the connect screen's own "Connecting to Retro WFC...",
// page 0x50; "Setting up your room...") stay open under Direct Join's notices, questions and number pad:
//  - their spinner (message_window BusySymbol at (250, -150)) sat where a message box shows its A button (OKKey at (240, -155));
//  - the number pad is see-through between its keys, and the connect screen's text showed behind it.
// While Direct Join's screens are up, a waiting box only shows when it is the top layer, and the connect screen's text not at all once
// those screens have started (it isn't connecting to Retro WFC; this way it can't flash between two screens either). Everything hidden
// here is shown again once Direct Join's screens are gone, and before the room (which may use the same boxes) takes over
static const PageId waitingPageIds[3] = { PAGE_AUTO_ENDING, PAGE_AUTO_ENDING2, PAGE_LARGE_INFO_BOX_WITH_SPINNER };  // all Pages::AutoEnding
static bool s_waitBoxHidden = false;

static void SetWaitBoxes(Section* section, bool hideCovered, bool hideConnectText) {
    const Page* top = section->GetTopLayerPage();
    bool anyHidden = false;
    for (u32 i = 0; i < 3; ++i) {
        const PageId id = waitingPageIds[i];
        Pages::AutoEnding* waiting = static_cast<Pages::AutoEnding*>(section->pages[id]);
        if (waiting == nullptr) continue;
        const bool isOpen = waiting->currentState == STATE_ACTIVE;  // a box out of the layer stack keeps its controls as the game left them
        const bool covered = hideCovered && isOpen && static_cast<const Page*>(waiting) != top;
        const bool hideText = covered || (hideConnectText && isOpen && id == PAGE_AUTO_ENDING2);
        waiting->busySymbol.isHidden = covered;
        if (waiting->messageWindow != nullptr) waiting->messageWindow->isHidden = hideText;
        if (covered || hideText) anyHidden = true;
    }
    s_waitBoxHidden = anyHidden;
}

static void UpdateWaitBoxes(Section* section) {
    if (IsUIActive()) SetWaitBoxes(section, true, s_step != UISTEP_NONE);
    else if (s_waitBoxHidden) SetWaitBoxes(section, false, false);
}

// Drive WFCConnect into the game's own friend room: set the network state the friend-room
// pages expect, arm the role fields on FriendRoomWaiting, then hand the page swap to the
// section itself.
static void EnterFriendRoom() {
    Section* section = CurSection();
    if (section == nullptr) return;
    RKNet::Controller* controller = RKNet::Controller::sInstance;
    Pages::WFCConnect* wfc = section->Get<Pages::WFCConnect>();
    Pages::FriendRoomWaiting* waiting = section->Get<Pages::FriendRoomWaiting>();
    
    // --- SPOT 1: The Null Pointer Check ---
    if (controller == nullptr || wfc == nullptr || waiting == nullptr) {
        OS::Report("DJ: cannot enter friend room (controller=%d wfc=%d waiting=%d)\n", controller != nullptr,
                   wfc != nullptr, waiting != nullptr);
                   
        // Close the ActionLess box if it's open, then show the error box
        if (s_actionLessBox != nullptr) s_actionLessBox->EndStateAnimated(0, 0.0f);
        ShowMessage(UI::BMG_DJ_COULDNT_OPEN); // Replaces RefreshStatusBox
        
        s_step = UISTEP_MESSAGE;
        return;
    }

    const u32 startLayers = section->layerCount;
    for (u32 guard = 0; guard < 10; ++guard) {
        if (section->GetTopLayerPage() == static_cast<Page*>(wfc)) break;
        if (section->layerCount == 0) break;
        section->RemovePageLayers(section->layerCount - 1);
    }
    
    // --- SPOT 2: The Layer Stack Check ---
    if (section->GetTopLayerPage() != static_cast<Page*>(wfc)) {
        Page* top = section->GetTopLayerPage();
        OS::Report("DJ: connect page never reached the top (layers %d -> %d, top id=0x%x)\n", startLayers,
                   section->layerCount, top != nullptr ? top->pageId : -1);
                   
        // Close the ActionLess box if it's open, then show the error box
        if (s_actionLessBox != nullptr) s_actionLessBox->EndStateAnimated(0, 0.0f);
        ShowMessage(UI::BMG_DJ_COULDNT_OPEN); // Replaces RefreshStatusBox
        
        s_step = UISTEP_MESSAGE;
        return;
    }
    
    s_statusBox = nullptr;
    s_sawStatusActive = false;
    s_pendingLayer = PAGE_NONE;
    s_pendingLayerFrom = nullptr;
    SetWaitBoxes(section, false, false);  // the room may show these boxes

    controller->connectionState = RKNet::CONNECTIONSTATE_IDLE;
    waiting->roleState = Mgr::IsHost() ? 0 : 1;
    waiting->friendIdx = 0;

    Mgr::sInstance.enteredRoom = true;
    s_shouldEnterRoom = true;
    s_step = UISTEP_ENTERING;
    s_enterWatchdog = 0;
    wfc->status = Pages::WFCConnect::STATUS_SUCCESS;
    wfc->EndStateAnimated(0, 0.0f);
    OS::Report("DJ: entering friend room as %s (layers %d -> %d, connState=%d wfcState=%d)\n",
               Mgr::IsHost() ? "host" : "guest", startLayers, section->layerCount, controller->connectionState,
               wfc->currentState);
}

static void PollUI() {
    Section* section = CurSection();
    if (section == nullptr) return;
    Pages::WFCConnect* wfc = section->Get<Pages::WFCConnect>();
    if (StatusBoxActive()) s_sawStatusActive = true;
    UpdateWaitBoxes(section);

    if (s_pendingLayer != PAGE_NONE) {
        ++s_pendingLayerFrames;
        const bool forced = s_pendingLayerFrames > 2 * 60;
        if (forced || LayersSettled(section)) {
            if (forced && s_pendingLayerFrames == 2 * 60 + 1) {
                OS::Report("DJ: layer 0x%x still queued after %d frames, forcing; stack:\n", s_pendingLayer,
                           s_pendingLayerFrames);
                for (u32 i = 0; i < section->layerCount && i < maxLayers; ++i) {
                    const Page* page = LayerAt(section, i);
                    OS::Report("DJ:   [%d] id=0x%x state=%d\n", i, page != nullptr ? page->pageId : -1,
                               page != nullptr ? page->currentState : -1);
                }
            }
            if (CanPushLayer(section, s_pendingLayer)) {
                IssuePendingLayer(section);
            } else if (s_pendingLayerFrames % 120 == 1) {
                OS::Report("DJ: layer 0x%x held (layers %d, or already in the stack)\n", s_pendingLayer,
                           section->layerCount);
            }
        }
    }

    if (s_pendingEntry) {
        if (wfc != nullptr && wfc->currentState == STATE_ACTIVE) {
            s_pendingEntry = false;
            if (s_roleChoiceReturn) {  // back from a room: the notices were seen when going online
                s_roleChoiceReturn = false;
                s_step = UISTEP_ASK_ROLE;
                AskRole();
            } else {
                s_step = UISTEP_DISCLAIMER_1;
                ShowMessage(UI::BMG_DJ_DISCLAIMER_1);
            }
        }
        return;
    }

    Mgr& mgr = Mgr::sInstance;

    switch (s_step) {
        // When Box 1 is dismissed, automatically open Box 2
        case UISTEP_DISCLAIMER_1: {
            if (StatusBoxDismissed()) {
                s_step = UISTEP_DISCLAIMER_2;
                ShowMessage(UI::BMG_DJ_DISCLAIMER_2);
            }
            break;
        }
        // When Box 2 is dismissed, move to the Host/Join role selection
        case UISTEP_DISCLAIMER_2: {
            if (StatusBoxDismissed()) {
                s_step = UISTEP_ASK_ROLE;
                AskRole();
            }
            break;
        }
        case UISTEP_HOST_PREP: {
            if (mgr.stage == STAGE_HOST_READY) {
                if (s_actionLessBox != nullptr) {
                    s_actionLessBox->EndStateAnimated(0, 0.0f);
                }
                wchar_t code[16];
                FormatJoinCode(mgr.joinCode, code, 16);
                
                // Format the initial waiting text
                swprintf(s_text, 256, L"Share this room code:\n%ls\n\nFinishing up room setup...", code);
                // the ready text is made when it shows (UISTEP_HOST_CODE), with the room server's answer by then

                ShowActionLess(s_text); // Show waiting text with no 'A' button
                s_step = UISTEP_HOST_CODE;
                s_prepFrames = 0; // Begin the 3-second delay timer
            } else if (mgr.stage == STAGE_FAILED) {
                if (s_actionLessBox != nullptr) {
                    s_actionLessBox->EndStateAnimated(0, 0.0f);
                }
                ShowMessage(UI::BMG_DJ_HOST_FAILED);
                s_step = UISTEP_MESSAGE;
            }
            break;
        }
        case UISTEP_HOST_CODE: {
            ++s_prepFrames;
            
            // At 3 seconds (180 frames), switch to the standard MessageBox
            if (s_prepFrames == 180) {
                if (s_actionLessBox != nullptr) {
                    s_actionLessBox->EndStateAnimated(0, 0.0f);
                }
                wchar_t code[16];
                FormatJoinCode(mgr.joinCode, code, 16);
                const wchar_t* server = GetRoomServerString();
                if (server != nullptr) {
                    swprintf(s_text2, 256, L"Share this room code:\n%ls\n\nRoom setup complete.\nNAT Type: %ls\nRoom server: %ls\n\nPress A to open your friend room.",
                             code, GetNatString(), server);
                } else {
                    swprintf(s_text2, 256, L"Share this room code:\n%ls\n\nRoom setup complete.\n\nNAT Type: %ls\n\nPress A to open your friend room.",
                             code, GetNatString());
                }
                ShowMessage(s_text2); // Use the second buffer with the 'A' button text
            } else if (s_prepFrames > 180) {
                // Wait for the user to dismiss the newly opened MessageBox
                if (StatusBoxDismissed()) EnterFriendRoom();
            }
            break;
        }
        case UISTEP_GUEST_ENTER_CODE: {
            // If the numpad is no longer active, the user pressed 'B' to back out
            if (s_numpad != nullptr && s_numpad->currentState != STATE_ACTIVE) {
                s_numpad = nullptr;
                s_numpadHandlerSwapped = false;
                
                // Return to the Host/Join prompt instead of softlocking on a blank screen
                s_step = UISTEP_ASK_ROLE;
                AskRole();
            }
            break;
        }
        case UISTEP_GUEST_SEARCH: {
            ++s_prepFrames;
            
            if (mgr.stage == STAGE_GUEST_READY && mgr.GuestEndpointSettled()) {
                if (s_actionLessBox != nullptr) {
                    s_actionLessBox->EndStateAnimated(0, 0.0f);
                }
                EnterFriendRoom();
            } else if (mgr.stage == STAGE_FAILED || s_prepFrames > 3600) {
                if (s_actionLessBox != nullptr) {
                    s_actionLessBox->EndStateAnimated(0, 0.0f);
                }
                
                if (s_prepFrames > 3600) {
                    ShowMessage(UI::BMG_DJ_HOST_UNREACHABLE); // Or a specific timeout BMG if you add one
                } else if (mgr.failReason == FAIL_HOST_ROOM_CLOSED) {
                    ShowMessage(UI::BMG_DJ_HOST_CLOSED);
                } else {
                    ShowMessage(UI::BMG_DJ_HOST_UNREACHABLE);
                }
                s_step = UISTEP_MESSAGE;
            } else if (mgr.hostSeen && !s_sawHostWait) {
                s_sawHostWait = true;
                if (s_actionLessBox != nullptr) {
                    s_actionLessBox->SetMessageWindowText(UI::BMG_DJ_WAITING_HOST, nullptr);
                }
            }
            break;
        }
        case UISTEP_ENTERING: {
            if (wfc == nullptr || wfc->currentState != STATE_ACTIVE) {
                s_step = UISTEP_NONE;
                break;
            }

            ++s_enterWatchdog;
            if (s_enterWatchdog == 120) {
                OS::Report("DJ: entry watchdog (wfc=%d layers=%d), retrying page end\n", wfc->currentState,
                           section->layerCount);  // the other pack logs this one to the SD card (its SDLog), which this pack doesn't have
                wfc->EndStateAnimated(0, 0.0f);
            }
            break;
        }
        case UISTEP_MESSAGE: {
            // Wait for the user to press 'A' to dismiss the timeout/error box
            if (StatusBoxDismissed()) {
                
                // 1. Fully kill the hanging background connection tasks and sockets
                Mgr::sInstance.Reset();
                
                // 2. Safely return to the Host/Join prompt. 
                // The user can try again, or safely press 'B' to fully disconnect from WFC.
                s_step = UISTEP_ASK_ROLE;
                AskRole();
            }
            break;
        }
        default:
            break;
    }

    EnsureNumpadHandler();
}

void DirectJoinUIPoll() { PollUI(); }

}  // namespace DirectJoin
}  // namespace Pulsar