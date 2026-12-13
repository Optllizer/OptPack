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
 
#ifndef _PUL_DIRECTJOIN_UI_
#define _PUL_DIRECTJOIN_UI_
#include <kamek.hpp>
#include <MarioKartWii/UI/Page/Page.hpp>
#include <MarioKartWii/UI/Page/Other/WFCConnect.hpp>

namespace Pulsar {
namespace DirectJoin {

/*
The user-facing flow, all layered over the stock connect screen:
  go online with Server = Direct-Join
    -> "Create a room, or join a friend's room?"  (YesNoPopUp)
  HOST: "Setting up your room..." -> "Share this code: XXXX-XXXX-XXXX. Press A..." ->
        dismiss -> the game's own friend room, hosting (guests appear as they join)
  JOIN: numeric code entry (vanilla friend-code numpad) -> "Looking for the room..." ->
        found -> the game's own friend room, joining
All text is dynamic wchar via BMG_TEXT; no BMG assets are added.
In this pack: leaving the room (host or guest) comes back to "Create a room, or join a friend's room?" with a fresh network session, and
B on that popup goes back to the main menu.
With worldwide rooms offered (DirectWorldwide.cpp), a question comes first: "Worldwide" or "Friend Room".
  WORLDWIDE: "Connecting to the room server..." -> the game's mode page (VS, Battle, Online TT), its search (the globe), then its rooms
  FRIEND ROOM: the question above; B on it comes back to this one, and B on this one goes back to the main menu
Leaving a worldwide search or room comes back to this question as well.
*/
enum UIStep {
    UISTEP_NONE,
    UISTEP_DISCLAIMER_1,
    UISTEP_DISCLAIMER_2,
    UISTEP_ASK_ROLE,
    UISTEP_HOST_PREP,  // bring-up + discovery running
    UISTEP_HOST_CODE,  // code on screen; dismissing it enters the room
    UISTEP_GUEST_ENTER_CODE,  // numpad open
    UISTEP_GUEST_SEARCH,  // HELLOing the host
    UISTEP_ENTERING,  // friend-room entry triggered
    UISTEP_MESSAGE,  // terminal error box; dismissing returns to the role choice
    UISTEP_ASK_KIND,  // "Worldwide" or "Friend Room"
    UISTEP_WW_PREP  // worldwide: bring-up, then the room server's first answer
};

// Off-section object that only exists to host the popup PTMF handlers (a PTMF call is
// just object+method, so it does not need to be a live page in the section). Constructed
// lazily on first use, never as a global static: it derives from the game's Page, whose
// constructor must not run at boot-time static-init before the game's systems exist.
class Controller : public Page {
   public:
    static Controller& Get();
    Controller();

    void OnRoleClick(u32 choice, PushButton& button);
    void OnCodeOk(PushButton& button, u32 hudSlotId);
    void OnKindClick(u32 choice, PushButton& button);

    PtmfHolder_2A<Controller, void, u32, PushButton&> onRoleHandler;
    PtmfHolder_2A<Controller, void, PushButton&, u32> onCodeOkHandler;
    PtmfHolder_2A<Controller, void, u32, PushButton&> onKindHandler;
};

// Set from the login gate; the role popup opens on the next UI poll.
void RequestDirectJoinEntry();

// Per-frame UI refresh, pumped from the WFCConnect per-frame hook.
void DirectJoinUIPoll();

// Clears all UI flow state (called on connect-screen exit).
void ResetDirectJoinUIState();

// True once the flow wants WFCConnect to replace into the friend room (read by the
// WFCConnect::GetNextPage override).
bool ShouldEnterFriendRoom();
// The page it goes to then: the friend room, or the game's search for a worldwide race
PageId GetEnterTargetPage();

bool IsProtectedStep();
bool IsUIActive();

// Not in the pack this comes from. Leaving a room goes back to the role popup (DirectJoinEntry.cpp's ReturnToRoleChoice): armed when the
// room is left, read by the next connect screen's entry (no notices then), dropped if another section comes first
void ArmRoleChoiceReturn();
bool IsRoleChoiceReturnArmed();
void DisarmRoleChoiceReturn();

// B on the role popup leaves Direct Join (the connect screen's own disconnect), once B has been up since the popup came: TrackRoleBack
// gets each frame's B (any controller), before the UI poll
void TrackRoleBack(bool backHeld);
bool CanLeaveFromRoleChoice();
// DirectJoinEntry.cpp: the game's Retro WFC menus came up while Direct Join is picked (a worldwide search or room was left): back to
// Direct Join's first question, with a fresh network session
void LeaveToFirstQuestion();

// B was pressed on the role popup while it has a question before it (worldwide rooms offered): back to that question
void RoleChoiceBack();
bool IsRoleChoiceUnderKind();

}  // namespace DirectJoin
}  // namespace Pulsar
#endif
