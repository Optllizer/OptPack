#ifndef _DWC_MATCH_  // to split into multiple files ultimately
#define _DWC_MATCH_
#include <types.hpp>
#include <core/GS/GT2/GT2.hpp>
#include <core/GS/GP/GP.hpp>
#include <core/rvl/DWC/DWCAccount.hpp>
#include <core/rvl/DWC/DWCError.hpp>
#include <core/rvl/OS/OS.hpp>

// Credit Seeky

namespace DWC {  // this is probably C, but don't care

// Values verified against the state-name string table at 0x80279694 (used by the
// "status changed %s -> %s" DWC_Printf); matches the Chadsoft LAN mod's mkw.h.
enum MatchState {
    DWC_MATCH_STATE_INIT = 0x0,  // Initial state
    DWC_MATCH_STATE_CL_WAITING = 0x1,  // Wait status
    DWC_MATCH_STATE_CL_SEARCH_HOST = 0x2,  // Open host search status (only when not specifying friends)
    DWC_MATCH_STATE_CL_WAIT_RESV = 0x3,  // Waiting for response from server to be reserved
    DWC_MATCH_STATE_CL_NN = 0x4,  // NAT negotiation in progress
    DWC_MATCH_STATE_CL_GT2 = 0x5,  // Establishing GT2 connection
    DWC_MATCH_STATE_CL_CANCEL_SYN = 0x6,
    DWC_MATCH_STATE_CL_SYN = 0x7,
    DWC_MATCH_STATE_CL_SVDOWN_1 = 0x8,
    DWC_MATCH_STATE_CL_SVDOWN_2 = 0x9,
    DWC_MATCH_STATE_CL_SVDOWN_3 = 0xa,
    DWC_MATCH_STATE_CL_SEARCH_GROUPID_HOST = 0xb,  // ServerBrowser search for a specific group id
    DWC_MATCH_STATE_SV_WAITING = 0xc,  // Host waiting for reservations (joinable room)
    DWC_MATCH_STATE_SV_OWN_NN = 0xd,
    DWC_MATCH_STATE_SV_OWN_GT2 = 0xe,
    DWC_MATCH_STATE_SV_CANCEL_SYN = 0xf,
    DWC_MATCH_STATE_SV_CANCEL_SYN_WAIT = 0x10,
    DWC_MATCH_STATE_SV_SYN = 0x11,
    DWC_MATCH_STATE_SV_SYN_WAIT = 0x12,
    DWC_MATCH_STATE_WAIT_CLOSE = 0x13,  // Waiting for connection close to complete
    DWC_MATCH_STATE_SEARCH_OWN = 0x14,  // ServerBrowser self-lookup (learning own public endpoint)
    DWC_MATCH_STATE_NUM
};

enum MatchCommand {
    MATCH_COMMAND_RESERVATION = 1,
    MATCH_COMMAND_RESV_OK = 2,
    MATCH_COMMAND_RESV_DENY = 3,
    MATCH_COMMAND_RESV_WAIT = 4,
    MATCH_COMMAND_RESV_CANCEL = 5,
    MATCH_COMMAND_TELL_ADDR = 6,
    MATCH_COMMAND_NEW_PID_AID = 7,
    MATCH_COMMAND_CANCEL = 0xc,
    MATCH_COMMAND_CANCEL_SYN = 0xd,
    MATCH_COMMAND_CANCEL_SYN_ACK = 0xe,
    MATCH_COMMAND_CANCEL_ACK = 0xf,
    MATCH_COMMAND_SL_CLOSE_CL = 0x10,
    MATCH_COMMAND_SVDOWNQUERY = 0x52,
    MATCH_COMMAND_SVDOWN_ACK = 0x53,
    MATCH_COMMAND_SVDOWN_NAK = 0x54,
    MATCH_COMMAND_SVDOWN_KEEP = 0x55,
    MATCH_COMMAND_SB_RETRY_SEARCH = 0x70,
    MATCH_COMMAND_SUSPEND_MATCH = 0x82,
    MATCH_COMMAND_SLOT_LIST = 0x83,
    MATCH_COMMAND_DUMMY = 0xff,
};

enum MatchType {
    MATCH_TYPE_ANYBODY,
    MATCH_TYPE_FRIEND,
    MATCH_TYPE_SC_SV,
    MATCH_TYPE_SV_CL
};

// friend specified/unspecified peer matchmaking completion cb
typedef void (*MatchedCallback)(Error error, BOOL cancel, void *param);

// server-client matchmaking complete cb
typedef void (*MatchedSCCallback)(Error error, BOOL cancel, BOOL self, BOOL isServer, int index, void *param);

// New connection client
typedef void (*NewClientCallback)(int index, void *param);

// player evaluation, negative ret = no matchmaking, positive = the higher the more likely to be selected
typedef int (*EvalPlayerCallback)(int index, void *param);

// server-client matchmaking cancellation complete cb
typedef void (*StopSCCallback)(void *param);

// connection attempt (non-official)
typedef bool (*ConnectionAttemptCallback)(void *userData, void *param);  // false = deny connection

struct NNInfo {
    u8 isQR2;  // 1: Retry unnecessary because QR2, 0: Retry required because SB
    u8 retryCount;  // Counter to measure retry attempts
    u16 port;  // NAT Negotiation destination port number
    u32 ip;  // 0x4 NAT Negotiation destination IP
    int cookie;  // 0x8 NAT Negotiation cookie value. 0 indicates no NN in progress
};  // 0xc

struct MatchCommandControl {
    u8 command;  // Send command
    u8 count;  // Number of retries
    u16 port;  // Send destination QR2 public port number
    u32 ip;  // 0x4 Send destination QR2 IP
    u32 data[32];  // 0x8 Added send data
    int profileID;  // 0x88 Send destination profile ID
    int len;  // 0x8c Added send data request count
    OS::Time sendTime;  // 0x90 Send time
};  // 0x98

struct NodeInfo {
    u32 pid;
    u32 publicIP;  // 0x4
    u32 localIP;  // 0x8
    u16 publicPort;  // 0xc
    u16 localPort;  // 0xe
    u32 gt2IP;  // 0x10
    u16 gt2Port;  // 0x14
    u8 aid;  // 0x16
    u8 hasPrivateAddresses;  // 0x17
    int nnTryCount;  // 0x18
    u8 unknown_0x1c[4];  // 0x1c
    OS::Time nextMeshMakeTryTime;  // 0x20
    u32 connectionUserData;  // 0x28 RKNet::ConnectionUserData (playersAtConsole)
    u8 unknown_0x2c[4];  // 0x2c
};  // 0x30

// size_assert(NodeInfo, 0x30);

struct MatchControl {
    static MatchControl *sInstance;  // 8038630C

    GP::Connection **gpConnection;
    GT2::Socket *gt2Socket;  // 0x4
    GT2::ConnectionCallbacks *gt2Callbacks;  // 0x8

    u8 gt2ConnectCount;  // 0xc GT2 retry counter
    u8 gt2NumConnection;  // Number of established GT2 connections
    u8 gt2NumValidConn;  // Number of valid GT2 connections that have completed connection to all members
    u8 padding;

    void *qr2;  // 0x10 Pointer to QR2 object
    vu8 qr2MatchType;  // 0x14 Matchmaking type advertised via QR2
    vu8 matchType;  // 0x15 Matchmaking type DWC_MATCH_TYPE_* enumerator
    vu8 hostState;  // 0x16 dwc_hoststate: 1 guest, 2 server
    vu8 qr2NumEntry;  // 0x17 The maximum number to be gathered, excluding self
    vu8 qr2IsReserved;  // 0x18 1: Completed NN Reservation to self, 0: No reservation
    u8 unknown_0x19[0x30 - 0x19];
    int nodeCount;  // 0x30 number of valid entries in nodes
    u32 _34;  // 0x34
    NodeInfo nodes[32];  // 0x38 nodes[0] = self once the (normally SB-driven) self-lookup completed
    NodeInfo newNodeInfo;  // 0x638 the host being connected to / node being added
    NodeInfo newClientInfo;  // 0x668
    int inMeshMaking;  // 0x698
    u32 stateBeforeStopMeshMaking;  // 0x69c
    NodeInfo nodeInfoBeforeStopMeshMaking;  // 0x6a0
    u16 qr2Port;  // 0x6d0 own public port (learned from the master server normally)
    u8 padding3[2];
    u32 qr2IP;  // 0x6d4 own public IP; RESERVATION send is delayed while this is 0
    u8 unknown_0x6d8[4];
    void *serverBrowser;  // 0x6dc
    int serverBrowserUpdateFlag;  // 0x6e0 2 = retry the SB update
    int unknown_0x6e4;
    OS::Time sbUpdateTime;  // 0x6e8
    OS::Time sbUpdateRequestTime;  // 0x6f0 nonzero = SB update in flight, timeout deadline
    u8 nnRecvCount;  // 0x6f8 Count for receiving the same NAT negotiation
    u8 nnFailureCount;  // 0x6f9 NN failure count
    u16 nnCookieRand;  // 0x6fa Random number for cookies used in NAT negotiation
    int nnLastCookie;  // 0x6fc Cookie for NN  received the time before
    OS::Time nnFailedTime;  // 0x700 Time when NAT negotiation failed
    OS::Time nnFinishTime;  // 0x708 Time when NAT negotiation terminated
    NNInfo nnInfo;  // 0x710 NAT negotiation data structure
    MatchState state;  // 0x71c Matchmaking progress status

    u8 unknown_0x720[0x778 - 0x720];
    volatile int profileID;  // 0x778 This players Profile ID
    int reqProfileID;  // 0x77c Profile ID of partner that send NN request for friend specified peer matching
    u8 unknown_0x780[4];
    const char *gameName;  // 0x784 GameSpy
    const char *secretKey;  // 0x788 GameSpy
    const AccFriendData *friendList;  // 0x78c Pointer to Friend roster
    int friendListLen;  // 0x790  Friend roster length
    u8 friendIdxList[64];  // 0x794 Matchmaking friend index list
    int friendIdxListLen;  // 0x7d4 Matchmaking friend index list length
    MatchCommandControl commandControl;  // 0x7d8 Matchmaking command control structure
    MatchedSCCallback matchedCallback;  // 0x870
    void *matchedParam;
    NewClientCallback newClientCallback;  // 0x878
    void *newClientParam;
    EvalPlayerCallback evalCallback;  // 0x880
    void *evalParam;
    StopSCCallback stopSCCallback;  // 0x888 server-client matchmaking cancellation complete callback
    void *stopSCParam;  // 0x88c RKNet::Controller in mkwii

    u32 groupId;  // 0x890 room group id (host: profileID + rand(1e7) + 1e8)
    u8 searchGroupIdRetryHostCount;  // 0x894
    u8 connectGroupId;  // 0x895 nonzero = joining a specific group (direct-connect path, no host search)
    u8 serverDownQueryCount;  // 0x896
    u8 serverDownNakCount;  // 0x897
    OS::Time serverPollingTime;  // 0x898
    u8 unknown_0x8a0[4];
    ConnectionAttemptCallback attemptCallback;  // 0x8a4
    u32 userData;  // 0x8a8 RKNet::ConnectionUserData in mkwii
    void *attemptCallbackParam;  // 0x8ac RKNet::Controller in mkwii

    u8 unknown_0x8b0[0x10];
};  // 0x8c0

// size_assert(MatchControl, 0x8c0);

struct MatchCommandHeader {
    u32 identifier;  // magic
    u32 version;  // 0x4
    u8 type;  // 0x8 see enum
    u8 sizeAppended;  // 0x9
    u16 qr2port;  // 0xa
    u32 qr2IP;  // 0xc
    u32 pid;  // 0x10
    // followed by data
};

struct Reservation {  // little endian
    MatchType type;
    u32 publicIP;  // 0x4
    u32 publicPort;  // 0x8
    u32 localIP;  // 0xc
    u32 localPort;  // 0x10
    u32 unknown_0x14;  // 0x
    u32 isFriend;
    u32 localPlayerCount;
    u32 resvCheckValue;
};  // 0x24

struct ResvOk {
    u32 maxPlayers;
    u32 clientSlotIndexSender;
    u32 pid;
    u32 publicIP;
    u32 publicPort;
    u32 localIP;
    u32 localPort;
    u32 unknown_0x1c;
    u32 localPlayerCount;
    u32 groupId;
    u32 clientSlotIndexReceiver;
    u32 consoleCountInRoom;
    u32 resvCheckValue;
};  // 0x34

struct ResvDeny {
    u32 errorId;
    /* 0x10 = room is full (but not on suspend) (never seen in-game, but is implemented in the game code)
       0x11 = Room has already started playing since you tried joining
       0x12 = Room is on suspend.
    */
};

void iMatchInit(MatchControl *control, GP::Connection *gpConnection, GT2::Socket *gt2Socket, GT2::ConnectionCallbacks *gt2Callbacks,
                const char *gameName, const char *secretKey, const AccFriendData friendList[], int friendListLen);  // 800d4bbc

void SendMatchCommand(MatchCommand type, u32 pid, u32 ip, u16 port, void *data, u32 dataSize);  // 800dbd38
void SendResvCommand(u32 pid, u32 r4);  // 800deddc
void ProcessRecvMatchCommand(MatchCommand type, u32 pid, u32 qr2IP, u32 qr2Port, void *data, u32 dataSize);  // 800dc234
MatchCommand CheckResvCommand(u32 pid, u32 publicIP, u16 port, MatchType matchType, BOOL isPriorityNN, void *userdata);  // 800de6b8 userdata = RKNet::ConnectionUserData in mkwii
u8 AddMatchKeyString(u8 keyID, const char *keyString, const char *valueSrc);  // 800d45f4
u8 AddMatchKeyInt(u8 keyID, const char *keyString, const int *valueSrc);  // 800d4258
BOOL ConnectToAnybodyAsync(u8 numEntry, const char *addFilter, MatchedCallback matchedCallback, void *matchedParam,
                           EvalPlayerCallback evalCallback, void *evalParam);  // 800d1840

// C-linkage internals used by Pulsar's serverless Direct-Join (addresses in symbols.txt)
extern "C" {
// Public entry points (state checks + DWC_STATE_MATCHING transition + gt2Connections reset)
BOOL DWC_SetupGameServer(u8 maxPlayers, void *matchedCb, void *matchedParam, void *newClientCb, void *newClientParam,
                         void *attemptCb, void *userData, void *attemptParam);  // 800d1984
BOOL DWC_ConnectToGameServerAsync(u32 friendIdx, void *matchedCb, void *matchedParam, void *newClientCb, void *newClientParam,
                                  void *attemptCb, void *userData, void *attemptParam);  // 800d1ab4 friend-specified join (needs GP)
BOOL DWC_ConnectToGameServerFromGroupID(u32 groupId, void *matchedCb, void *matchedParam, void *newClientCb, void *newClientParam,
                                        void *attemptCb, void *userData, void *attemptParam);  // 800d2ba0 sets connectGroupId=1
// Sends a RESERVATION match command to `profileId`, addressed to MatchControl.newNodeInfo's
// public endpoint, using MatchControl.nodes[0] (self) for the payload's own-address fields.
// This is the step the ServerBrowser search would normally trigger once the host is found.
void DWCi_SendResvCommand(u32 profileId, BOOL delay);  // 800deddc
// Advances the match state machine after the (normally SB-driven) self-lookup completed:
// SERVER -> SV_WAITING, guest w/ connectGroupId -> CL_SEARCH_GROUPID_HOST.
int DWCi_StartMatch(void);  // 800e73a8
// Parses a received 0x14-byte match-command frame's content (same fn the QR2/GT2/GP receive paths call)
BOOL DWCi_ProcessRecvMatchCommand(u8 command, u32 pid, u32 ip, u16 port, void *data, int dataSizeWords);  // 800dc234
u32 DWCi_GetMathRand32(u32 max);  // 800cded8 returns [0, max)
// Turns a ServerBrowser error code into a DWC error + tears matching down by calling
// MatchControl.matchedCallback. Returns the code it was given (0 stays 0).
int DWCi_HandleSBError(int sbError);  // 800e2990
// Maps a GT2_RESULT into a DWC error and, for real failures, aborts the login.
int DWCi_HandleGT2Error(int gt2Result);  // 800d2e4c
// Re-arms a timed-out reservation. For a group-id guest (connectGroupId == 1) it clears
// newNodeInfo and falls back to a ServerBrowser group search, which is serverless-hostile.
BOOL DWCi_RetryReserving(u32 profileId);  // 800df094
// Guest: drops the attempt to connect to another guest (inMeshMaking), if one is under way. Returns whether there was one.
BOOL DWCi_StopMeshMaking(void);  // 800e8138
// Asks to close (TRUE) or reopen (FALSE) the room to newcomers; call it until DWC_GetSuspendMatch (800d49b4) says so
BOOL DWC_RequestSuspendMatchAsync(BOOL suspend);  // 800d49b0
// The 3 steps of announcing a newcomer to the room: 1 host -> everybody, 2 their answers, 3 host -> everybody once all have answered
void DWCi_ProcessMatchSynPacket(u8 aid, u32 type, void *data);  // 800d96e8
// GameSpy ServerBrowser entry points hooked/reused by Direct-Join
int ServerBrowserSendMessageToServerA(void *sb, const char *addressString, int port, const void *data, int len);  // 8011e2ac
int ServerBrowserLimitUpdateA(void *sb, int async, int disconnectOnComplete, const void *basicFields, int numBasicFields,
                              const char *serverFilter, int maxServers);  // 8011e2a0
}
}  // namespace DWC

#endif