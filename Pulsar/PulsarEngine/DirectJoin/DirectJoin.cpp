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
#include <DirectJoin/JoinCode.hpp>
#include <DirectJoin/Net/IOSSocket.hpp>
#include <DirectJoin/Net/Reachability.hpp>
#include <DirectJoin/Net/Broadcast.hpp>
#include <Network/RoomKey.hpp>
#include <PulsarSystem.hpp>
#include <MarioKartWii/RKNet/RKNetController.hpp>
#include <core/rvl/DWC/DWCCore.hpp>
#include <core/rvl/OS/OS.hpp>
#include <include/c_string.h>

namespace Pulsar {
namespace DirectJoin {

Mgr Mgr::sInstance;

static const u32 BRINGUP_TIMEOUT = 8 * 60;
static const u32 DISCOVERY_TIMEOUT = 10 * 60;

GT2::Socket* Mgr::GetGameSocket() const {
    DWC::FriendsMatchControl* fmc = DWC::FriendsMatchControl::sInstance;
    if (fmc == nullptr) return nullptr;
    return fmc->gt2Socket;
}

void Mgr::Reset() {
    Net::BroadcastBeaconClose();
    Net::BroadcastListenClose();
    // Restore the tapped callback so a later normal connection is unaffected.
    if (tapInstalled) {
        GT2::Socket* s = GetGameSocket();
        if (s != nullptr) {
            s->unrecognizedMessagecb = reinterpret_cast<GT2::UnrecognizedMessageCallback>(originalUnrecognizedCb);
        }
        tapInstalled = false;
    }
    mode = MODE_OFF;
    stage = STAGE_IDLE;
    failReason = FAIL_NONE;
    stageFrames = 0;
    portVariant = 0;
    localPort = 0;
    lanIp = 0;
    hostIp = 0;
    hostPort = 0;
    hostLanIp = 0;
    hostLanPort = 0;
    hostSeen = false;
    helloSent = false;
    codeIp = 0;
    hostPid = 0;
    hostGroupId = 0;
    helloCountdown = 0;
    publicIp = 0;
    joinCode = 0;
    discoveredIp = 0;
    discoveryDone = false;
    portMapped = false;     // Add this line
    cgnatSuspected = false; // Add this line
    enteredRoom = false;
    originalUnrecognizedCb = nullptr;
    traversalIp = 0;
    traversalPort = 0;
    traversalRegistered = false;
    traversalTaken = false;
    traversalLastSend = 0;
    traversalHostIp = 0;
    traversalHostPort = 0;
    traversalAnswerMs = 0;
    wwSearching = false;
    wwSelfIp = 0;
    wwSelfPort = 0;
    wwCount = 0;
    wwBusy = false;
    wwRetrySearch = false;
    wwRetries = 0;
    wwToken = 0;
    wwPool = 0;
    wwPeerPid = 0;
    wwPeerIp = 0;
    wwPeerLanIp = 0;
    wwPeerPort = 0;
    wwPeerLanPort = 0;
    wwPeerSeen = false;
    wwSaidLeft = false;
    wwSeenIp = 0;
    wwSeenPort = 0;
    wwPeerSinceMs = 0;
    wwAvoidPid = 0;
    wwAvoidUntilMs = 0;
    wwNextStatusMs = 0;
    wwNextHelloMs = 0;
    wwLeftUntilMs = 0;
    wwLastState = 0;
    wwLastPlayers = -1;
    wwLastFlags = -1;
    StirServerToken();  // every session starts and ends here, when the player pressed something
}

// Expose the Nintendo SDK socket close function at the top of DirectJoin.cpp
extern "C" int SOClose(int s);

void Mgr::CleanupOnExit() {
    if (mode == MODE_OFF && stage == STAGE_IDLE) return;
    OS::Report("DJ: cleanup on exit\n");

    // The room server forgets the room now rather than when its keep-alives stop (best effort)
    if (mode == MODE_HOST && traversalRegistered) SendTraversal(TraversalPacket::UNREGISTER);
    if (mode == MODE_WORLDWIDE && wwSelfIp != 0) SendWorldwideStatus(0, 1);  // and that we look for a worldwide room no more

    // --- PREVENT VANILLA SOCLEANUP DEADLOCK ---
    // Manually close the GT2 hardware socket so the unpatched vanilla SOCleanup
    // sees an empty socket pool and doesn't corrupt the heap on teardown.
    GT2::Socket* s = GetGameSocket();
    if (s != nullptr && s->socket != 0) {
        OS::Report("DJ: Forcefully closing GT2 hardware socket %d\n", s->socket);
        SOClose(static_cast<int>(s->socket));
        s->socket = 0;
    }

    // Wipe spoofed states so DWC_Shutdown doesn't attempt GameSpy disconnects
    // on the hardware socket we just ripped away.
    DWC::FriendsMatchControl* fmc = DWC::FriendsMatchControl::sInstance;
    if (fmc != nullptr) fmc->state = DWC::DWC_STATE_INIT;
    
    DWC::MatchControl* mc = DWC::MatchControl::sInstance;
    if (mc != nullptr) mc->state = DWC::DWC_MATCH_STATE_INIT;

    Reset();
    RKNet::Controller* controller = RKNet::Controller::sInstance;
    if (controller != nullptr) controller->ScheduleShutdown();
}

void Mgr::StartHost() {
    Reset();
    mode = MODE_HOST;
    stage = STAGE_BRINGUP;
}

void Mgr::StartJoin() {
    Reset();
    mode = MODE_GUEST;
    stage = STAGE_BRINGUP;
}

void Mgr::SetJoinTarget(u32 ip, u32 variant) {
    hostIp = ip;
    codeIp = ip;  // hostIp moves to where the host answers from: this one stays (IsHostAddress)
    helloSent = false;
    portVariant = static_cast<u16>(variant);
    hostPort = HOST_PORT_BASE + portVariant;
    // A host on our own subnet is reached via its beacon address instead (the public IP
    // in the code would hairpin through the router, which most home NATs refuse).
    Net::BroadcastListenOpen();
    if (stage == STAGE_HELLO) stageFrames = 0;
}

// UPnP mapping + public IP discovery blocks for several seconds, so it runs on the task
// thread. The host needs it before showing the code; the guest runs the STUN-only variant
// while the code is being typed: with both peers advertising their TRUE public IP, the
// stock route selection sees them match behind a shared NAT and uses LAN addresses.
static void DiscoveryTask(void* arg) {
    Mgr* self = static_cast<Mgr*>(arg);
    u32 externalIp = 0;
    const bool mapped = Net::TryMapPort(self->localPort, &externalIp);
    if (externalIp == 0) externalIp = Net::StunGetPublicIp();
    OS::Report("DJ: discovery mapped=%d publicIp=%08x\n", mapped, externalIp);
    
    self->portMapped = mapped;
    
    // Check if the external IP falls into Private or CGNAT subnets
    bool cgnat = false;
    if (externalIp == 0) cgnat = true;
    else if ((externalIp >> 24) == 10) cgnat = true;                     // 10.0.0.0/8
    else if ((externalIp & 0xFFF00000) == 0xAC100000) cgnat = true;      // 172.16.0.0/12
    else if ((externalIp & 0xFFFF0000) == 0xC0A80000) cgnat = true;      // 192.168.0.0/16
    else if ((externalIp & 0xFFC00000) == 0x64400000) cgnat = true;      // 100.64.0.0/10 (CGNAT)
    self->cgnatSuspected = cgnat;

    self->ResolveTraversalServer();  // also on this thread: a name lookup blocks, and shares the shim with STUN
    self->discoveredIp = externalIp;
    self->discoveryDone = true;
}

static void GuestStunTask(void* arg) {
    Mgr* self = static_cast<Mgr*>(arg);
    const u32 externalIp = Net::StunGetPublicIp();
    OS::Report("DJ: guest stun publicIp=%08x\n", externalIp);
    self->ResolveTraversalServer();
    self->discoveredIp = externalIp;
    self->discoveryDone = true;
}

void Mgr::Update() {
    if (mode == MODE_OFF) return;
    ++stageFrames;

    switch (stage) {
        case STAGE_BRINGUP: {
            if (BringUpDwcOffline()) {
                stageFrames = 0;
                if (mode == MODE_HOST) {
                    stage = STAGE_DISCOVERY;
                    discoveredIp = 0;
                    discoveryDone = false;
                    System* system = System::sInstance;
                    if (system != nullptr && system->taskThread != nullptr) {
                        system->taskThread->Request(&DiscoveryTask, this, 0);
                    } else {
                        discoveryDone = true;  // fall through to the LAN-ip fallback
                    }
                } else {
                    // Guest: wait for the code (SetJoinTarget); the numpad is open meanwhile.
                    // STUN our own public IP in the background (see DiscoveryTask comment).
                    // Worldwide: the same task (our address for a room server on our own network, and the server's own address)
                    discoveredIp = 0;
                    discoveryDone = false;
                    System* system = System::sInstance;
                    if (system != nullptr && system->taskThread != nullptr) {
                        system->taskThread->Request(&GuestStunTask, this, 0);
                    } else {
                        discoveryDone = true;
                    }
                    if (mode == MODE_WORLDWIDE) {
                        stage = STAGE_WW_SERVER;  // DirectWorldwide.cpp's WorldwideUpdate
                    } else {
                        stage = STAGE_HELLO;
                        helloCountdown = 1;
                    }
                }
            } else if (stageFrames > BRINGUP_TIMEOUT) {
                failReason = FAIL_ACTIVATE;
                stage = STAGE_FAILED;
            }
            break;
        }

        case STAGE_DISCOVERY: {
            if (discoveryDone || stageFrames > DISCOVERY_TIMEOUT) {
                publicIp = discoveredIp;
                if (publicIp == 0) publicIp = Net::GetLanIp();  // LAN-only hosting fallback
                if (publicIp == 0) {
                    failReason = FAIL_NO_ADDRESS;
                    stage = STAGE_FAILED;
                    break;
                }
                // Our advertised endpoint: what the RESERVATION/RESV_OK payloads carry and
                // what SendResvCommand gates on being nonzero.
                DWC::MatchControl* mc = DWC::MatchControl::sInstance;
                if (mc != nullptr) {
                    mc->qr2IP = publicIp;
                    mc->qr2Port = localPort;
                }
                joinCode = EncodeJoinCode(publicIp, portVariant);
                Net::BroadcastBeaconOpen(localPort, GetSavedProfileId(), Network::HARD_CODED_ROOM_KEY);
                OS::Report("DJ: hosting ip=%08x port=%d variant=%d\n", publicIp, localPort, portVariant);
                stage = STAGE_HOST_READY;
                stageFrames = 0;
            }
            break;
        }

        case STAGE_HOST_READY: {
            // Keep announcing on the LAN (self-rate-limited to ~1/s). Once the room is
            // entered this moves to the FriendRoomWaiting per-frame hook.
            Net::BroadcastBeaconTick();
            TraversalHostTick();  // same: the room server's registration
            break;
        }

        case STAGE_HELLO: {
            if (hostIp == 0) break;  // code not typed yet
            // While the guest STUN task is in flight, hold the probes: the IOSSocket shim's
            // buffers are shared, so the menu thread must not send while the task thread is
            // mid-STUN (bounded: the STUN itself caps at ~3s and sets discoveryDone).
            if (!discoveryDone && stageFrames < 8 * 60) break;
            // A LAN beacon hands us the host's exact local endpoint. (Not in the pack this comes from: only while the host
            // can be on our network at all, see IsHostAddress. Any host's beacon was taken for the code's host, and it was
            // read before the hold above, when our own public address, which tells whether the host can be here, isn't known.)
            u32 beaconIp = 0;
            u16 beaconPort = 0;
            if (hostLanIp == 0 && HostMayBeHome() &&
                Net::BroadcastListenPoll(Network::HARD_CODED_ROOM_KEY, &beaconIp, &beaconPort, nullptr)) {
                if (beaconIp != 0 && beaconPort != 0) {
                    OS::Report("DJ: LAN beacon host=%08x port=%d\n", beaconIp, beaconPort);
                    hostLanIp = beaconIp;
                    hostLanPort = beaconPort;
                    hostPort = beaconPort;
                }
            }
            if (helloCountdown == 0 || --helloCountdown == 0) {
                helloCountdown = HELLO_INTERVAL_FRAMES;
                helloSent = true;
                if (stageFrames < HELLO_INTERVAL_FRAMES * 2) {
                    OS::Report("DJ: probing pub=%08x lan=%08x own=%08x port=%d\n", hostIp, hostLanIp, lanIp,
                               HOST_PORT_BASE + portVariant);
                }
                SendControl(hostIp, HOST_PORT_BASE + portVariant, ControlPacket::HELLO);
                if (hostLanIp != 0) SendControl(hostLanIp, hostPort, ControlPacket::HELLO);
                // The code carries the host's PUBLIC address, which a router won't hairpin
                // when the host is behind the same NAT - and two Dolphin instances on one
                // PC share one address entirely (where the beacon can't help either: the
                // host's beacon socket owns the discovery port). Probing our own LAN
                // address reaches a host on the same machine directly; a stray answer from
                // a different room is fenced off by the roomKey in the HELLO exchange.
                if (lanIp != 0 && lanIp != hostLanIp) {
                    SendControl(lanIp, HOST_PORT_BASE + portVariant, ControlPacket::HELLO);
                }
                // Where the room server sees the host, which also had the host punch toward us: its
                // router may have given its game socket another public port than the code's
                const u32 serverSeenIp = traversalHostIp;
                const u16 serverSeenPort = traversalHostPort;
                if (serverSeenIp != 0 && (serverSeenIp != hostIp || serverSeenPort != HOST_PORT_BASE + portVariant)) {
                    SendControl(serverSeenIp, serverSeenPort, ControlPacket::HELLO);
                }
            }
            TraversalGuestTick();
            // Re-check the stage: the HELLO_ACK is parsed on the RKNet thread and may have
            // moved us to STAGE_GUEST_READY while this frame was blocked in SendControl.
            // Once the host has answered at all we're only waiting for it to open its room,
            // which is a person pressing A - give that a much longer leash.
            const u32 timeout = hostSeen ? HELLO_ROOM_TIMEOUT_FRAMES : HELLO_TIMEOUT_FRAMES;
            if (stage == STAGE_HELLO && stageFrames > timeout) {
                failReason = hostSeen ? FAIL_HOST_ROOM_CLOSED : FAIL_HOST_UNREACHABLE;
                stage = STAGE_FAILED;
            }
            break;
        }

        case STAGE_GUEST_READY: {
            // Nothing to do. In particular do NOT "upgrade" our advertised address to the
            // STUN result: the HELLO_ACK already put the endpoint the host OBSERVED us at
            // into MatchControl.qr2IP, and that is the address the host sends its RESV_OK
            // to. Behind a shared NAT the STUN result is the router's public address, so
            // overwriting it makes the reply hairpin and the reservation silently expire.
            break;
        }

        case STAGE_WW_SERVER:
            WorldwideUpdate();
            break;

        case STAGE_IN_ROOM:
            // The game's own packets and GT2's keep-alives hold the route open. The pack this comes from sent the host
            // a KEEP_ALIVE here, which would have cost a guest its connection (IsControlPacket, DirectTransport.cpp).
            break;

        case STAGE_FAILED:
        case STAGE_IDLE:
        default:
            break;
    }
}

void DirectJoinPump() {
    Mgr::sInstance.Update();
}

}  // namespace DirectJoin
}  // namespace Pulsar
