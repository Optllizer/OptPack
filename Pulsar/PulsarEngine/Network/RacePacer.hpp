#ifndef _PUL_RACE_PACER_
#define _PUL_RACE_PACER_
#include <types.hpp>

/*
How often each console of the room gets this one's race packets, by patchzyy for Retro Rewind (github.com/Retro-Rewind-Team/rr-pulsar, branch p2p-lag,
GPL-3.0), as changed in Luminous Redux.
Who is near gets up to 30 a second, everybody else fewer, and all together no more than the console and each connection can take: every console
tells the others how many of their packets were lost or had to wait on the way (RaceTrailer). Changed in Luminous Redux:
- thrown items and hits go to everybody early, not only to those who are near, and those who are far get a few packets more;
- a console whose packets have no trailer (an older version, somebody who watches the race) gets no more than it did before, and a newcomer whose packets
  still go by way of the host only few;
- a queue on a line shows in what even the quickest packets had to wait (LeastWait). An average took Wi-Fi with short stops for one, and a slow
  console. When nothing gets through without a wait, this console's own line is full, and it stays just below what fits (UpdateLine);
- with a queue in one direction only, half of the round trip isn't the way of a packet (OnTrailer)
*/

#pragma pack(push, 4)  // RKNet/RACEDATA.hpp leaves 1-byte packing on: floats at odd addresses stop a real console
namespace Pulsar {
namespace Network {

// Decides which aids get a RACE packet on a pass of the network loop, how many a link can take and how many we want back.
// Has no game dependencies so it can be tested on a PC. Rates are packets per second, times are milliseconds.

static const float PACER_STOCK_RATE = 30.0f;  // to all peers together, also the lowest budget
static const float PACER_PAIR_MAX = 30.0f;
static const float PACER_PAIR_START = 15.0f;
static const float PACER_PAIR_SILENT = 8.0f;  // before the first trailer
static const float PACER_PAIR_BASE = 5.0f;  // everyone gets this, the rest goes to the nearest karts
static const float PACER_BASE_SHARE = 0.4f;  // but no more than this part of the budget
static const float PACER_RELAYED_SHARE = 0.25f;  // of the plain rate, by way of the host, which has to pass each one on
static const float PACER_MIN_WEIGHT = 0.05f;
static const float PACER_RECEIVE_RATIO = 1.5f;  // what we accept, compared to what we send
static const float PACER_MAX_CREDIT = 1.5f;
static const float PACER_URGENT_CAP = 8.0f;  // slower links never send early
static const u32 PACER_HOST_GAP = 500;  // goes first after this, a host link times out after 7s
static const u32 PACER_PEER_GAP = 600;
static const u32 PACER_MAX_STEP = 100;

static const u32 LINK_EPOCH = 500;
static const u32 LINK_HOLD = 1000;
static const u32 LINK_STALE = 2000;  // without a trailer
static const u32 LINK_MIN_BLOCK = 5000;
static const u32 LINK_BACKLOG = 200;  // after an outage: what comes first waited for one of the two consoles, not on the way
static const u32 LINK_STALL_BACKLOG = 50;  // after a frame that took long
// What even the quickest packets of half a second had to wait: a queue on the line. Some that are late are none, Wi-Fi has that all the time
static const float LINK_MAX_DELAY = 45.0f;  // on the way to the peer
static const float LINK_MIN_ECHO_DELAY = 45.0f;  // there and back, by this console's own clock
static const float LINK_MAX_LOSS = 0.4f;
static const float LINK_LOSS_FLOOR = 4.0f;  // stock shares, loss alone never cuts below this
static const float LINK_CUT = 0.7f;
static const float LINK_ADD = 2.0f;  // per epoch
static const float LINK_RESTORE = 0.5f;
static const s32 LINK_UNEVEN = 10;  // a longer queue in one direction than in the other counts from here on

// This console's own line is full when nothing gets to anybody without a wait. Then it stays just below what went through it, and tries a little more
// again and again
static const float LINE_MIN_DELAY = 40.0f;  // to each of the others
static const float LINE_CUT = 0.85f;
static const float LINE_ADD = 1.5f;  // per epoch
static const float LINE_ADD_LATER = 6.0f;
static const u32 LINE_QUIET = 10;  // epochs without a queue until then

static const float LOAD_LONG_PASS = 0.25f;  // share of the passes in an epoch
static const u32 LOAD_LONG_PASS_TIME = 42;  // 2.5 retraces
static const float LOAD_CUT = 0.8f;
static const u32 LOAD_HOLD = 2000;
static const float LOAD_ADD = 0.05f;  // of the maximum budget, per epoch

enum {
    TRAILER_HAS_ECHO = 1
};

// After the last section of a RACE packet
struct RaceTrailer {
    u16 magic;
    u16 sequence;
    u16 stamp;  // ms
    u16 echo;  // the last stamp received from this peer, plus the time since then
    u8 flags;
    u8 grant;  // packets per second it may send us, times 4
    u8 loss;  // percent, of its packets
    u8 delay;  // ms / 2, how long even the quickest of its packets waited on the way
};

// For a console without trailers: what the earlier netcode sent by the size of the room
inline float GetPlainRate(u32 peerCount) {
    if (peerCount <= 3)
        return 30.0f;
    if (peerCount <= 6)
        return 20.0f;
    return peerCount <= 8 ? 15.0f : 12.0f;
}

// Smallest of a value that wraps, in this block of 5 seconds and the one before it
class RecentMinimum {
public:
    void Reset() {
        this->hasValue = false;
    }
    void Add(u16 value, bool isNewBlock) {
        if (!this->hasValue) {
            this->hasValue = true;
            this->current = value;
            this->previous = value;
        } else if (isNewBlock) {
            this->previous = this->current;
            this->current = value;
        }
        if (static_cast<s16>(value - this->current) < 0)
            this->current = value;
    }
    u16 Get() const {
        return static_cast<s16>(this->current - this->previous) < 0 ? this->current : this->previous;
    }

private:
    u16 current;
    u16 previous;
    bool hasValue;
};

// Smallest of the values between two calls of Update
class LeastWait {
public:
    void Reset() {
        this->count = 0;
        this->wait = 0.0f;
    }
    void Add(u32 value) {
        if (this->count == 0 || value < this->least)
            this->least = static_cast<u16>(value);
        if (this->count < 255)
            ++this->count;
    }
    void Update(u32 least) {
        if (this->count < least)
            return;
        this->wait = static_cast<float>(this->least);
        this->count = 0;
    }
    float Get() const {
        return this->wait;
    }

private:
    float wait;
    u16 least;
    u8 count;
};

class RaceLatency {
public:
    void Reset() {
        this->snapshot = 0;
        this->lastEcho = 0;
        this->older = 0;
        this->previous = 0;
        this->roundTrip = 0.0f;
    }

    // The way to the peer and back, or twice the way from there to here if that is another one
    void Add(s32 ways, u32 now) {
        if (ways > 1000)
            return;
        const u16 rtt = static_cast<u16>(ways < 1 ? 1 : ways);
        if (this->previous && now - this->lastEcho > LINK_STALE)
            this->Reset();
        if (this->older) {
            // Median of three, then follow queues on the same timescale as the kart's delay average.
            const u16 low = this->older < this->previous ? this->older : this->previous;
            const u16 high = this->older > this->previous ? this->older : this->previous;
            const float sample = static_cast<float>(rtt < low ? low : (rtt > high ? high : rtt));
            const float elapsed = static_cast<float>(now - this->lastEcho);
            if (this->roundTrip == 0.0f)
                this->roundTrip = sample;
            else
                this->roundTrip += elapsed / (1000.0f + elapsed) * (sample - this->roundTrip);
            // Pack the 22-bit timestamp and 10-bit round trip (ms) into one word.
            this->snapshot = (now << 10) | static_cast<u32>(this->roundTrip + 0.5f);
        }
        this->older = this->previous;
        this->previous = rtt;
        this->lastEcho = now;
    }

    u32 GetSnapshot(u32 now) const {
        return this->snapshot && now - this->lastEcho <= LINK_STALE ? this->snapshot : 0;
    }

    static float Read(u32 snapshot, u32 now) {
        const u32 age = (now + 100 - (snapshot >> 10)) & 0x3FFFFF;  // the clock may have gone back a little
        return age <= LINK_STALE + 100 ? 0.5f * static_cast<float>(snapshot & 0x3FF) : 0.0f;
    }

private:
    u32 snapshot;
    u32 lastEcho;
    u16 older;
    u16 previous;
    float roundTrip;
};

struct RaceLinkState {
    void Reset(u32 now) {
        this->cap = PACER_PAIR_SILENT;
        this->savedCap = 0.0f;
        this->grant = PACER_PAIR_MAX;
        this->loss = 0.0f;
        this->remoteLoss = 0.0f;
        this->remoteDelay = 0.0f;
        this->lastTrailer = now;
        this->lossStart = now;
        this->holdEnd = now;
        this->ForgetQuickest(now);
        this->latency.Reset();
        this->echoStart = now;
        this->expected = 0;
        this->received = 0;
        this->remoteSequence = 0;
        this->remoteStamp = 0;
        this->hasTrailer = false;
        this->isPlain = false;
        this->slowness = 0;
    }

    // A packet without a trailer. slowness: how often the number of packets is to be halved for it, as the earlier netcode asks when it can't keep up
    void OnPlainPacket(u32 slowness, u32 now) {
        this->hasTrailer = false;
        this->isPlain = true;
        this->slowness = static_cast<u8>(slowness);
        this->lastTrailer = now;
    }

    void ForgetQuickest(u32 now) {
        this->blockStart = now;
        this->oneWay.Reset();
        this->roundTrip.Reset();
        this->KeepQuickest();
        this->KeepQuickest();
        this->delay.Reset();
        this->echoDelay.Reset();
    }

    // This console stood still. What it took from the socket meanwhile and just after it seems to have come too early or too late
    void OnStall(u32 now) {
        this->oneWay = this->oneWayBefore[1];
        this->roundTrip = this->roundTripBefore[1];
        this->oneWayBefore[0] = this->oneWay;  // or the next stall would go back to the disturbed pass
        this->roundTripBefore[0] = this->roundTrip;
        if (static_cast<s32>(this->echoStart - now) < static_cast<s32>(LINK_STALL_BACKLOG))
            this->echoStart = now + LINK_STALL_BACKLOG;
    }

    // Once per pass, after its packets: OnStall goes back to where the pass before the last one left off
    void KeepQuickest() {
        this->oneWayBefore[1] = this->oneWayBefore[0];
        this->oneWayBefore[0] = this->oneWay;
        this->roundTripBefore[1] = this->roundTripBefore[0];
        this->roundTripBefore[0] = this->roundTrip;
    }

    // Trailers older than the last one are not passed on
    void OnTrailer(const RaceTrailer &trailer, u32 now) {
        if (!this->hasTrailer) {
            this->hasTrailer = true;
            this->cap = PACER_PAIR_START;
            this->remoteSequence = trailer.sequence - 1;
        } else if (now - this->lastTrailer > 1000 || static_cast<u16>(trailer.sequence - this->remoteSequence) > 0x100) {
            // An outage or a restart isn't a lossy link
            this->remoteSequence = trailer.sequence - 1;
            this->expected = 0;
            this->received = 0;
            this->lossStart = now;
            this->latency.Reset();
            this->echoStart = now + LINK_BACKLOG;
        }
        this->expected += static_cast<u16>(trailer.sequence - this->remoteSequence);
        ++this->received;
        this->remoteSequence = trailer.sequence;
        this->remoteStamp = trailer.stamp;
        this->lastTrailer = now;

        const u16 way = static_cast<u16>(now - trailer.stamp);  // and the difference of the two clocks
        const u16 rtt = static_cast<u16>(now - trailer.echo);
        const bool hasEcho = (trailer.flags & TRAILER_HAS_ECHO) != 0 && rtt <= 2000;
        const bool isNewBlock = hasEcho && now - this->blockStart > LINK_MIN_BLOCK;
        if (isNewBlock)
            this->blockStart = now;
        this->oneWay.Add(way, isNewBlock);
        this->delay.Add(static_cast<u16>(way - this->oneWay.Get()));
        if (hasEcho) {
            this->roundTrip.Add(rtt, isNewBlock);
            this->echoDelay.Add(static_cast<u16>(rtt - this->roundTrip.Get()));
            // The way here is half of the round trip, unless there is a queue in one direction only. An upload in somebody's home makes such a one
            if (static_cast<s32>(now - this->echoStart) >= 0) {
                const s32 uneven = static_cast<s32>(this->delay.Get()) - 2 * trailer.delay;
                this->latency.Add(rtt + (uneven > LINK_UNEVEN || uneven < -LINK_UNEVEN ? uneven : 0), now);
            }
        }
        this->isPlain = false;
        this->grant = static_cast<float>(trailer.grant) * 0.25f;
        this->remoteLoss = static_cast<float>(trailer.loss) * 0.01f;
        this->remoteDelay = static_cast<float>(trailer.delay) * 2.0f;
    }

    // Once per epoch, before Update
    void UpdateQueues() {
        this->delay.Update(2);
        this->echoDelay.Update(2);
    }

    // The echo only uses our own clock, a peer that runs too slow looks like a queue otherwise
    bool IsQueued() const {
        return this->hasTrailer && this->remoteDelay > LINK_MAX_DELAY && this->echoDelay.Get() > LINK_MIN_ECHO_DELAY;
    }

    void Update(u32 now, float stockShare, u32 peerCount, bool isLineFull) {
        if (this->isPlain && now - this->lastTrailer <= LINK_STALE) {
            this->cap = GetPlainRate(peerCount) / static_cast<float>(1 << this->slowness);
            this->grant = PACER_PAIR_MAX;
            this->savedCap = 0.0f;
            return;
        }
        if (this->expected >= 8 || (this->expected >= 3 && now - this->lossStart > 1500)) {
            const float lost = 1.0f - static_cast<float>(this->received) / static_cast<float>(this->expected);
            this->loss += 0.6f * ((lost > 0.0f ? lost : 0.0f) - this->loss);
            this->expected = 0;
            this->received = 0;
            this->lossStart = now;
        }

        if (now - this->lastTrailer > LINK_STALE) {
            // Nothing comes back, our packets may not arrive either
            if (this->savedCap == 0.0f)
                this->savedCap = this->cap;
            this->Cut(stockShare);
            return;
        }
        if (this->savedCap > 0.0f) {
            if (this->cap < this->savedCap * LINK_RESTORE)
                this->cap = this->savedCap * LINK_RESTORE;
            this->savedCap = 0.0f;
            this->holdEnd = now + LINK_EPOCH;
        }
        if (!this->hasTrailer)
            return;

        const bool isQueued = !isLineFull && this->IsQueued();
        const bool isHeld = static_cast<s32>(now - this->holdEnd) < 0;
        if (isQueued || this->remoteLoss > LINK_MAX_LOSS) {
            if (isHeld)
                return;
            this->Cut(isQueued ? stockShare : LINK_LOSS_FLOOR * stockShare);
            this->holdEnd = now + LINK_HOLD;
        } else if (!isHeld && !isLineFull) {
            const float maximum = stockShare > PACER_PAIR_MAX ? stockShare : PACER_PAIR_MAX;
            this->cap += LINK_ADD;
            if (this->cap > maximum)
                this->cap = maximum;
        }
    }

    void Cut(float minimum) {
        if (this->cap <= minimum)
            return;
        this->cap *= LINK_CUT;
        if (this->cap < minimum)
            this->cap = minimum;
    }

    float cap;
    float savedCap;  // before the peer went silent
    float grant;
    float loss;  // of what the peer sends us
    float remoteLoss;  // of what we send
    float remoteDelay;
    u32 lastTrailer;
    u32 lossStart;
    u32 holdEnd;
    RecentMinimum oneWay;
    RecentMinimum roundTrip;
    RecentMinimum oneWayBefore[2];
    RecentMinimum roundTripBefore[2];
    LeastWait delay;  // of the peer's packets
    LeastWait echoDelay;
    RaceLatency latency;
    u32 echoStart;
    u32 blockStart;
    u16 expected;
    u16 received;
    u16 remoteSequence;
    u16 remoteStamp;
    bool hasTrailer;
    bool isPlain;
    u8 slowness;
};

class RacePacer {
public:
    void Reset(float startBudget, float maxBudget, u32 now) {
        this->maxBudget = maxBudget;
        this->budget = startBudget;
        this->peers = 0;
        this->hostLinks = 0;
        this->relayed = 0;
        this->peerCount = 0;
        this->urgent = 0;
        this->passes = 0;
        this->longPasses = 0;
        this->isOverloaded = false;
        this->isStruggling = false;
        this->lineLimit = maxBudget;
        this->lineHold = now;
        this->quietEpochs = 0;
        this->sends = 0;
        this->lineDelay.Reset();
        this->lastPass = now;
        this->epochStart = now;
        this->holdEnd = now;
        for (u32 aid = 0; aid < 12; ++aid) {
            this->links[aid].Reset(now);
            this->credit[aid] = static_cast<float>(aid) / 12.0f;
            this->lastSend[aid] = now;
            this->receiveRates[aid] = 0.0f;
        }
    }

    void OnTrailer(u32 aid, const RaceTrailer &trailer, u32 now) {
        this->links[aid].OnTrailer(trailer, now);
        if (trailer.flags & TRAILER_HAS_ECHO)
            this->lineDelay.Add(static_cast<u16>(static_cast<u16>(now - trailer.echo) - this->links[aid].roundTrip.Get()));
    }

    void OnPlainPacket(u32 aid, u32 slowness, u32 now) {
        this->links[aid].OnPlainPacket(slowness, now);
    }

    void OnStall(u32 now) {
        for (u32 aid = 0; aid < 12; ++aid) this->links[aid].OnStall(now);
    }

    // Consoles this one has no connection of its own to yet
    void SetRelayed(u32 aids) {
        this->relayed = aids;
    }

    void SetOverloaded() {
        this->isOverloaded = true;
    }

    // Something happened to the local player, nearby peers get their next packet early and pay for it afterwards
    void SetUrgent(const float *weights) {
        for (u32 aid = 0; aid < 12; ++aid) {
            if (weights[aid] >= 0.3f)
                this->urgent |= 1 << aid;
        }
    }

    // Thrown items and hits: everybody plays them, near or not
    void SetUrgentForAll() {
        this->urgent = 0xFFF;
    }

    // Once per pass, hostLinks are the peers that can time out
    void Advance(u32 now, u32 peers, u32 hostLinks, const float *weights) {
        this->SetPeers(peers, hostLinks, now);
        const u32 step = now - this->lastPass;
        this->lastPass = now;
        ++this->passes;
        for (u32 aid = 0; aid < 12; ++aid) this->links[aid].KeepQuickest();
        if (step > LOAD_LONG_PASS_TIME)
            ++this->longPasses;
        if (this->peerCount == 0)
            return;
        if (now - this->epochStart >= LINK_EPOCH)
            this->UpdateEpoch(now);

        float rates[12];
        this->ShareBudget(rates, this->budget < this->lineLimit ? this->budget : this->lineLimit, weights);
        this->ShareBudget(this->receiveRates, this->budget * PACER_RECEIVE_RATIO, weights);
        const float seconds = static_cast<float>(step < PACER_MAX_STEP ? step : PACER_MAX_STEP) * 0.001f;
        for (u32 aid = 0; aid < 12; ++aid) {
            if (!(this->peers & (1 << aid)))
                continue;
            const RaceLinkState &link = this->links[aid];
            float rate = rates[aid];
            const float stockShare = this->GetStockShare();
            const float grant = link.grant > stockShare ? link.grant : stockShare;
            if (rate > grant)
                rate = grant;
            const float cap = link.isPlain || link.cap > stockShare ? link.cap : stockShare;
            if (rate > cap)
                rate = cap;
            const float relayedRate = PACER_RELAYED_SHARE * GetPlainRate(this->peerCount);
            if ((this->relayed & (1 << aid)) && rate > relayedRate)
                rate = relayedRate;
            this->credit[aid] += rate * seconds;
            if (this->credit[aid] > PACER_MAX_CREDIT)
                this->credit[aid] = PACER_MAX_CREDIT;
        }
    }

    // An aid is tried at most once per call. Empty packets cost nothing, failed sends are charged like good ones.
    template <class Link>
    u32 Send(Link &link, u32 now) {
        const u32 maxSends = this->budget > 60.0f ? 3 : 2;
        u32 candidates = this->peers;
        u32 sends = 0;
        while (sends < maxSends) {
            const s32 aid = this->Pick(candidates, now);
            if (aid < 0)
                break;
            candidates &= ~(1 << aid);
            if (link.IsEmpty(aid))
                continue;
            RaceTrailer trailer;
            this->WriteTrailer(trailer, aid, now);
            link.Send(aid, trailer);
            ++sends;
            ++this->sends;
            this->urgent &= ~(1 << aid);
            this->credit[aid] -= 1.0f;
            if (this->credit[aid] < -1.0f)
                this->credit[aid] = -1.0f;
            this->lastSend[aid] = now;
        }
        return sends;
    }

    float GetBudget() const {
        return this->budget;
    }
    // For consoles that only know "half" and "a quarter" (the earlier netcode)
    u32 GetSlowness() const {
        if (!this->isStruggling)
            return 0;
        return this->budget > PACER_STOCK_RATE + 2.0f ? 1 : 2;
    }
    const RaceLinkState &GetLink(u32 aid) const {
        return this->links[aid];
    }

private:
    float GetStockShare() const {
        return PACER_STOCK_RATE / static_cast<float>(this->peerCount);
    }

    void SetPeers(u32 peers, u32 hostLinks, u32 now) {
        const u32 added = peers & ~this->peers;
        this->peers = peers;
        this->hostLinks = hostLinks & peers;
        this->urgent &= peers;
        this->peerCount = 0;
        for (u32 aid = 0; aid < 12; ++aid) {
            if (added & (1 << aid)) {
                this->links[aid].Reset(now);
                this->lastSend[aid] = now;
            }
            if (peers & (1 << aid))
                ++this->peerCount;
        }
    }

    bool UpdateLine(u32 now) {
        const float rate = static_cast<float>(this->sends) * 1000.0f / static_cast<float>(now - this->epochStart);
        this->sends = 0;
        u32 known = 0;
        u32 free = 0;
        for (u32 aid = 0; aid < 12; ++aid) {
            if (!(this->peers & (1 << aid)))
                continue;
            this->links[aid].UpdateQueues();
            if (!this->links[aid].hasTrailer)
                continue;
            ++known;
            if (this->links[aid].remoteDelay <= LINE_MIN_DELAY)
                ++free;
        }
        this->lineDelay.Update(6);
        const bool isFull = this->lineDelay.Get() > LINK_MIN_ECHO_DELAY && free * 4 < known;
        this->quietEpochs = isFull ? 0 : this->quietEpochs + 1;
        if (static_cast<s32>(now - this->lineHold) < 0)
            return isFull;
        if (isFull) {
            this->lineLimit = LINE_CUT * (rate < this->lineLimit ? rate : this->lineLimit);
            if (this->lineLimit < PACER_STOCK_RATE)
                this->lineLimit = PACER_STOCK_RATE;
            this->lineHold = now + LINK_HOLD;
        } else {
            this->lineLimit += this->quietEpochs > LINE_QUIET ? LINE_ADD_LATER : LINE_ADD;
            if (this->lineLimit > this->maxBudget)
                this->lineLimit = this->maxBudget;
        }
        return isFull;
    }

    void UpdateEpoch(u32 now) {
        const bool isLineFull = this->UpdateLine(now);
        this->epochStart = now;
        for (u32 aid = 0; aid < 12; ++aid) {
            if (this->peers & (1 << aid))
                this->links[aid].Update(now, this->GetStockShare(), this->peerCount, isLineFull);
        }

        if (this->isOverloaded || static_cast<float>(this->longPasses) > LOAD_LONG_PASS * static_cast<float>(this->passes)) {
            this->budget *= LOAD_CUT;
            if (this->budget < PACER_STOCK_RATE)
                this->budget = PACER_STOCK_RATE;
            this->holdEnd = now + LOAD_HOLD;
            this->isStruggling = true;
        } else if (static_cast<s32>(now - this->holdEnd) >= 0) {
            this->budget += this->maxBudget * LOAD_ADD;
            if (this->budget > this->maxBudget)
                this->budget = this->maxBudget;
            if (this->budget > 0.5f * this->maxBudget)
                this->isStruggling = false;
        }
        this->isOverloaded = false;
        this->passes = 0;
        this->longPasses = 0;
    }

    void ShareBudget(float *rates, float total, const float *weights) const {
        const float stockShare = this->GetStockShare();
        const float maximum = stockShare > PACER_PAIR_MAX ? stockShare : PACER_PAIR_MAX;
        const float most = PACER_BASE_SHARE * total / static_cast<float>(this->peerCount);
        const float base = most < PACER_PAIR_BASE ? most : PACER_PAIR_BASE;
        float spare = total - base * static_cast<float>(this->peerCount);
        for (u32 aid = 0; aid < 12; ++aid) rates[aid] = base;

        // What a peer at the maximum can't use goes to the others
        u32 open = this->peers;
        for (u32 pass = 0; pass < 3 && open != 0 && spare > 0.01f; ++pass) {
            float sum = 0.0f;
            for (u32 aid = 0; aid < 12; ++aid) {
                if (open & (1 << aid))
                    sum += weights[aid];
            }
            if (!(sum > 0.0f))
                return;
            const float unit = spare / sum;
            for (u32 aid = 0; aid < 12; ++aid) {
                if (!(open & (1 << aid)))
                    continue;
                float extra = unit * weights[aid];
                const float room = maximum - rates[aid];
                if (extra >= room) {
                    extra = room;
                    open &= ~(1 << aid);
                }
                rates[aid] += extra;
                spare -= extra;
            }
        }
    }

    s32 PickOldest(u32 candidates, u32 now, u32 gap) const {
        s32 best = -1;
        for (s32 aid = 0; aid < 12; ++aid) {
            const u32 age = now - this->lastSend[aid];
            if ((candidates & (1 << aid)) && age >= gap) {
                gap = age + 1;
                best = aid;
            }
        }
        return best;
    }

    s32 Pick(u32 candidates, u32 now) const {
        s32 best = this->PickOldest(candidates & this->hostLinks, now, PACER_HOST_GAP);
        if (best < 0 || now - this->lastSend[best] < PACER_PEER_GAP) {
            const s32 peer = this->PickOldest(candidates, now, PACER_PEER_GAP);
            if (peer >= 0)
                best = peer;
        }
        if (best >= 0)
            return best;

        float highest = 1.0f;
        for (s32 aid = 0; aid < 12; ++aid) {
            if (!(candidates & (1 << aid)))
                continue;
            float value = this->credit[aid];
            if ((this->urgent & (1 << aid)) && value > 0.0f && this->links[aid].cap >= PACER_URGENT_CAP)
                value += 1.0f;
            if (value > highest || (value == highest && (best < 0 || now - this->lastSend[aid] > now - this->lastSend[best]))) {
                highest = value;
                best = aid;
            }
        }
        return best;
    }

    void WriteTrailer(RaceTrailer &trailer, u32 aid, u32 now) {
        const RaceLinkState &link = this->links[aid];
        trailer.magic = 0;
        trailer.sequence = ++this->sequences[aid];
        trailer.stamp = static_cast<u16>(now);
        trailer.echo = static_cast<u16>(link.remoteStamp + (now - link.lastTrailer));
        trailer.flags = link.hasTrailer ? TRAILER_HAS_ECHO : 0;
        trailer.grant = ToByte(this->receiveRates[aid] * 4.0f);
        trailer.loss = ToByte(link.loss * 100.0f);
        trailer.delay = ToByte(link.delay.Get() * 0.5f);
    }

    static u8 ToByte(float value) {
        return static_cast<u8>(value >= 255.0f ? 255 : static_cast<s32>(value + 0.5f));
    }

    RaceLinkState links[12];
    float credit[12];
    float receiveRates[12];
    u32 lastSend[12];
    u16 sequences[12];  // go on across races, receivers drop old ones
    float budget;  // to all peers together
    float maxBudget;
    float lineLimit;
    u32 lineHold;
    u32 quietEpochs;
    u32 sends;  // in this epoch
    LeastWait lineDelay;  // of all echoes
    u32 peers;
    u32 hostLinks;
    u32 relayed;
    u32 peerCount;
    u32 urgent;
    u32 passes;
    u32 longPasses;
    u32 lastPass;
    u32 epochStart;
    u32 holdEnd;
    bool isOverloaded;
    bool isStruggling;  // the budget was cut and hasn't recovered
};

}  // namespace Network
}  // namespace Pulsar
#pragma pack(pop)

#endif
