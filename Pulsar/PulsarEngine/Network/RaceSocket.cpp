#include <Network/RaceSocket.hpp>
#include <core/GS/GT2/GT2.hpp>
#include <core/rvl/OS/OS.hpp>

/*
How the game's online socket is used, by patchzyy for Retro Rewind (github.com/Retro-Rewind-Team/rr-pulsar, branch p2p-lag, GPL-3.0), as changed in Luminous Redux.
GameSpy's library asks the Wii's network chip before every packet whether it could take one, or whether one is there, and then does it: two calls
to the chip for each packet, and the network loop waits for each. Here a packet is sent or taken at once, and the answer tells the rest: measured in
a full room, less than half of the time.
patchzyy's code also does what Luminous Redux's Network/ClosedPorts.cpp was for: a console that is gone from one moment to the next (a crash, Dolphin closed) says no goodbye. Some
computers answer every packet that still goes there with "port closed", and Windows, so Dolphin, hands such an answer to the game as an error of its
next receive call. The library then closed the connection to whoever had sent the packet before it, and a room of 12 had fallen apart after 2 seconds
Changed in Luminous Redux: the buffer for what comes in starts on a whole cache line, and the measuring for test builds is left out
*/

extern "C" {
int GSIRecvFrom(int fd, void *buffer, int length, int flags, void *from, int *fromLength);  // always passes DONTWAIT
int GSISendTo(int fd, const void *buffer, int length, int flags, const void *to, int toLength);
int GOAGetLastError(int fd);
int CanReceiveOnSocket(int fd);
int CanSendOnSocket(int fd);
BOOL SetReceiveBufferSize(int fd, int size);
void DWCi_GT2SocketErrorCallback(GT2::Socket *socket);
}

namespace Pulsar {
namespace Network {
namespace RaceSocket {

enum SocketError {
    ERROR_WOULD_BLOCK = -6,
    ERROR_IPC_QUEUE_FULL = -8,
    ERROR_CONNECTION_RESET = -15,
    ERROR_IPC_HEAP_FULL = -22,
    ERROR_HOST_UNREACHABLE = -23,
    ERROR_MESSAGE_SIZE = -35,
    ERROR_NETWORK_DOWN = -38,
    ERROR_NETWORK_UNREACHABLE = -40,
    ERROR_NO_BUFFERS = -42,
    ERROR_NO_MEMORY = -49
};

struct SocketAddress {
    u8 length;
    u8 family;
    u16 port;
    u32 ip;
};
size_assert(SocketAddress, 0x8);

static const int RECV_LENGTH = 0x5E0;  // 32 byte multiple above the largest unfragmented datagram (1472)
static const u32 RECV_BUDGET_MS = 50;  // the game's is 1000
static const u32 RECV_MAX_DATAGRAMS = 64;
static const u32 RECV_MAX_PEER_ERRORS = 8;
static const int RECV_BUFFER_SIZE = 0x4000;  // 70 race packets, IOS starts with half of it and drops the newest
static const u32 FAILURE_LIMIT_MS = 5000;
static const u32 FAILURE_GAP_MS = 2000;

// OS::MillisecondsToTicks uses the bus clock, which is 4 times the timer clock
static u64 ToTicks(u32 milliseconds) {
    return milliseconds * (OS::GetTimerClock() / 1000);
}

// Time since the first failure of an uninterrupted run of failures.
struct FailureRun {
    u64 start;
    u64 last;

    void Reset() {
        this->last = 0;
    }

    bool AddFailure(u64 now) {
        if (this->last == 0 || now - this->last > ToTicks(FAILURE_GAP_MS))
            this->start = now;
        this->last = now;
        return now - this->start >= ToTicks(FAILURE_LIMIT_MS);
    }
};

// Whole cache lines, or the system copies every packet once more. A static's own alignment is lost when the code is loaded.
static u8 sRecvSpace[RECV_LENGTH + 31];
static u8 *GetRecvBuffer() {
    return reinterpret_cast<u8 *>((reinterpret_cast<u32>(sRecvSpace) + 31) & ~31);
}
static SocketAddress sRecvFrom;
static int sRecvLength = -1;
static int sRecvError = 0;
static bool sIsDraining = false;
static u64 sDrainStart = 0;
static u32 sDrainCount = 0;
static FailureRun sRecvFailures;

static int sSendError = 0;
static u32 sRefusedSends = 0;
static bool sIsRacing = false;
static bool sIsBufferSet = false;
static FailureRun sSendFailures;

u32 TakeRefusedSends() {
    const u32 count = sRefusedSends;
    sRefusedSends = 0;
    return count;
}

void SetRacing(bool isRacing) {
    if (isRacing && !sIsRacing)
        sIsBufferSet = false;
    sIsRacing = isRacing;
}

// The login code owns a second GT2 socket, which keeps the game's behaviour.
static bool IsMatchSocket(const GT2::Socket *socket) {
    return socket->socketErrorcb == reinterpret_cast<GT2::SocketErrorCallback>(DWCi_GT2SocketErrorCallback);
}

static bool IsTransientError(int error) {
    switch (error) {
        case ERROR_WOULD_BLOCK:
        case ERROR_NO_BUFFERS:
        case ERROR_NO_MEMORY:
        case ERROR_NETWORK_DOWN:
        case ERROR_NETWORK_UNREACHABLE:
        case ERROR_IPC_QUEUE_FULL:
        case ERROR_IPC_HEAP_FULL:
            return true;
    }
    return false;
}

// Errors GT2 already handles without closing the socket.
static bool IsPeerError(int error) {
    return error == ERROR_CONNECTION_RESET || error == ERROR_HOST_UNREACHABLE || error == ERROR_MESSAGE_SIZE;
}

// These calls get the GT2 socket instead of its descriptor.
kmWrite32(0x8010d0f8, 0x7f03c378);  // mr r3, r24
kmWrite32(0x8010cf18, 0x7f03c378);  // mr r3, r24
kmWrite32(0x8010cf34, 0x7f03c378);  // mr r3, r24
kmWrite32(0x8010e500, 0x7fa3eb78);  // mr r3, r29
kmWrite32(0x8010e54c, 0x7fa3eb78);  // mr r3, r29
kmWrite32(0x8010e564, 0x7fa3eb78);  // mr r3, r29

// Receives right away instead of polling first. Returning 0 ends the drain.
static int ReceiveNext(GT2::Socket *socket) {
    if (!IsMatchSocket(socket))
        return CanReceiveOnSocket(socket->socket);

    const u64 start = OS::GetTime();
    if (!sIsDraining || start - sDrainStart > ToTicks(RECV_BUDGET_MS * 4)) {
        sIsDraining = true;
        sDrainStart = start;
        sDrainCount = 0;
    } else if (sDrainCount >= RECV_MAX_DATAGRAMS || start - sDrainStart >= ToTicks(RECV_BUDGET_MS)) {
        sIsDraining = false;
        return 0;
    }

    if (sIsRacing && !sIsBufferSet) {
        SetReceiveBufferSize(socket->socket, RECV_BUFFER_SIZE);
        sIsBufferSet = true;
    }

    int length;
    int error;
    u32 peerErrors = 0;
    do {
        int fromLength = sizeof(SocketAddress);
        length = GSIRecvFrom(socket->socket, GetRecvBuffer(), RECV_LENGTH, 0, &sRecvFrom, &fromLength);
        error = length < 0 ? GOAGetLastError(socket->socket) : 0;
        // These come without an address, the game would close the sender of the packet before it
    } while ((error == ERROR_CONNECTION_RESET || error == ERROR_HOST_UNREACHABLE) && ++peerErrors < RECV_MAX_PEER_ERRORS);
    if (error == ERROR_CONNECTION_RESET || error == ERROR_HOST_UNREACHABLE)
        error = ERROR_WOULD_BLOCK;
    const u64 end = OS::GetTime();

    sRecvLength = length;
    sRecvError = error;
    if (length >= 0) {
        ++sDrainCount;
        sRecvFailures.Reset();
        return 1;
    }
    if (error == ERROR_WOULD_BLOCK) {
        sRecvFailures.Reset();
        sIsDraining = false;
        return 0;
    }
    if (IsPeerError(error))
        return 1;
    // The game only sees an error if the poll reports the socket as readable.
    if ((!IsTransientError(error) || sRecvFailures.AddFailure(end)) && CanReceiveOnSocket(socket->socket))
        return 1;
    sIsDraining = false;
    return 0;
}
kmCall(0x8010d0fc, ReceiveNext);

static int GetReceived(GT2::Socket *socket, void *buffer, int length, int flags, SocketAddress *from, int *fromLength) {
    if (!IsMatchSocket(socket))
        return GSIRecvFrom(socket->socket, buffer, length, flags, from, fromLength);
    if (sRecvLength < 0)
        return -1;
    memcpy(buffer, GetRecvBuffer(), sRecvLength);
    *from = sRecvFrom;
    return sRecvLength;
}
kmCall(0x8010cf24, GetReceived);

static int GetReceiveError(GT2::Socket *socket) {
    return IsMatchSocket(socket) ? sRecvError : GOAGetLastError(socket->socket);
}
kmCall(0x8010cf38, GetReceiveError);

// Always ready on a console, so not worth a call
static int CanSend(GT2::Socket *socket) {
    return IsMatchSocket(socket) ? 1 : CanSendOnSocket(socket->socket);
}
kmCall(0x8010e504, CanSend);

// Returns the error GT2 should see. ERROR_WOULD_BLOCK drops the datagram quietly.
static int FilterSendError(int error, u64 now) {
    if (IsPeerError(error))
        return sIsRacing && error != ERROR_MESSAGE_SIZE ? ERROR_WOULD_BLOCK : error;
    ++sRefusedSends;
    if (error == ERROR_WOULD_BLOCK || error == ERROR_NO_BUFFERS)
        return ERROR_WOULD_BLOCK;
    if (IsTransientError(error) && !sSendFailures.AddFailure(now))
        return ERROR_WOULD_BLOCK;
    return error;
}

static int Send(GT2::Socket *socket, const void *data, int length, int flags, const SocketAddress *to, int toLength) {
    const int fd = socket->socket;
    if (!IsMatchSocket(socket))
        return GSISendTo(fd, data, length, flags, to, toLength);

    const int ret = GSISendTo(fd, data, length, flags, to, toLength);
    if (ret >= 0) {
        sSendFailures.Reset();
        return ret;
    }
    sSendError = FilterSendError(GOAGetLastError(fd), OS::GetTime());
    // The game never reaches the send if the poll fails
    if (sSendError != ERROR_WOULD_BLOCK && !IsPeerError(sSendError) && !CanSendOnSocket(fd))
        sSendError = ERROR_WOULD_BLOCK;
    return -1;
}
kmCall(0x8010e558, Send);

static int GetSendError(GT2::Socket *socket) {
    return IsMatchSocket(socket) ? sSendError : GOAGetLastError(socket->socket);
}
kmCall(0x8010e568, GetSendError);

}  // namespace RaceSocket
}  // namespace Network
}  // namespace Pulsar
