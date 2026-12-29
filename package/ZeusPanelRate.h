// SPDX-License-Identifier: BSD-2-Clause-Patent
// Panel refresh rate for zeus (SM8450, DPU 8.1, DSI0 v2.6, panel l2_38_0c_0a: 1440x3200, DSC, command mode). Pure logic over callbacks,
// so tests/zeus_panel_rate_host.cpp runs it against a simulated controller; DisplayTimingProbe.cpp supplies the registers.
//
// The live device tree (qcom,mdss_dsi_l2_38_0c_0a_dsc_cmd) gives every rate the same clock, PHY timings and transfer time, and its 60 and
// 120 Hz sequences differ in one byte: DCS 0x60 = 01 (60 Hz) or 00 (120 Hz). gpum93 sent only the four packets around that byte, in one
// transfer between two automatic refreshes: no error, still 60 frames a second. So the automatic refresh now stops while commands go out and
// each packet is a transfer of its own (as hakios-unicorn's working panel_hz=120, SM8475), and the panel's tear signal, read on its pin,
// says whether the panel switched, apart from how many frames the controller sends. The ways are tried in turn: the four packets, the whole
// device-tree sequence, the whole sequence in low-power signalling.
//
// gpum94 and gpum95: the first way works, the tear pin went from 60.65 to 121.25 Hz. They still went back to 60 Hz because the interface's
// frame counter (INTF FRAME_COUNT, +0xac) then read 62 a second. It is wrong there: gpum95's trace of the pin and the link shows a whole
// frame, 7.09 ms of link time, 14 to 20 us after every tear signal, 121 a second. So frames are counted on the link itself (DSI status, MDP
// busy); the counter is only logged. The boot loader's tear setup is kept but for the line rate.
//
// The command FIFO use (no memory, no display SMMU) and the tear-check update follow UniXNU's Xiaomi 12T Pro port (diting, SM8475, the same
// DSI v2.6: DitingBacklightProtocol.h, DitingPanelTear.h, BSD-2-Clause-Patent).
#pragma once
#include <stdint.h>

namespace zeus_panel {

struct Io {
    void *context;
    uint32_t (*dsiRead)(void *, uint32_t);
    void (*dsiWrite)(void *, uint32_t, uint32_t);
    uint32_t (*intfRead)(void *, uint32_t);              // interface 1 (DSI0)
    void (*intfWrite)(void *, uint32_t, uint32_t);
    bool (*tearPin)(void *);                             // the panel's tear signal (gpio86)
    void (*delayUs)(void *, unsigned);
    void (*sleepMs)(void *, unsigned);
    uint64_t (*nowNs)(void *);
};

enum Error : uint32_t {
    kOk = 0, kBadRate = 1, kDsiVersion = 2, kDsiState = 3, kNoAutorefresh = 4, kNoTearPin = 5, kTearCount = 6, kLinkTooSlow = 7,
    kLinkBusy = 8, kSendTimeout = 9, kSendError = 10, kPanelStayed = 11, kFramesStayed = 12, kNoFrames = 13,
};

constexpr unsigned kWays = 3, kTearWords = 15, kEvents = 24;
struct Way {uint32_t sent, error, tearMilliHz, frameMilliHz;};   // packets sent, last send error, the panel, frames on the link
// What the pin and the link did over 30 ms: each change as us << 2 | tear pin << 1 | link busy.
struct Trace {uint32_t count, at[kEvents];};
struct Result {
    uint32_t error, hz, restored;                        // hz: what the panel runs at afterwards; restored: 60 Hz set and confirmed again
    uint32_t frameBefore, tearBefore, pulseUs, busyUs;   // frames and tear signals per second x1000; tear pulse width; link time per frame
    uint32_t frameAfter, tearAfter, way;                 // way: which one worked, from 1
    uint32_t autorefresh, dsiStatus, dsiInterrupt, dsiAck, dsiDma, dsiTrigger;
    uint32_t tear[kTearWords];                           // the tear registers 0x280 .. 0x2b8 as found
    uint32_t counterBefore, counterAfter;                // the interface's frame counter, x1000 a second: not to be trusted at 120 Hz
    Way ways[kWays];
    Trace slow, fast;                                    // at 60 Hz, and after the first way
};

// INTF registers (from the interface's base).
constexpr uint32_t kFrameCount = 0xac, kTearBase = 0x280, kTearCount0 = 0x288, kTearLine = 0x2b0, kAutorefresh = 0x2b4;
constexpr uint32_t kTearPin = 1u << 20, kTearCountMask = 0x7ffffu, kRefreshOn = 1u << 31;
constexpr uint32_t kHeight = 3200;
// The link needs up to 7300 us a frame (qcom,mdss-mdp-transfer-time-us; 7074 measured); a frame period at 120 Hz is 8333 us.
constexpr uint32_t kMaxBusyUs = 8100;

// DSI controller registers.
constexpr uint32_t kDsiVersionReg = 0x000, kDsiControl = 0x004, kDsiStatus = 0x008, kDsiDmaControl = 0x03c, kDsiDmaLength = 0x04c,
                   kDsiAck = 0x068, kDsiTrigger = 0x084, kDsiDmaTrigger = 0x090, kDsiInterrupt = 0x110, kDsiPattern = 0x15c,
                   kDsiPatternData = 0x17c, kDsiFifoReset = 0x1ec;
constexpr uint32_t kDsiVersion26 = 0x20060000u, kDmaBusy = 1u << 1, kMdpBusy = 1u << 2, kDmaDone = 1u << 0, kErrorPending = 1u << 24;
constexpr uint32_t kCommandEnable = 1u << 2, kAckErrors = 0x1193bfffu, kLowPower = 1u << 26, kEmbedded = 1u << 28;
// The interrupt register's mask bits; the others are status bits, cleared by writing one.
constexpr uint32_t kInterruptMasks = (1u << 1) | (1u << 9) | (1u << 11) | (1u << 13) | (1u << 15) | (1u << 17) | (1u << 21) | (1u << 25) |
                                     (1u << 29) | (1u << 31);
constexpr uint32_t kTriggerMask = (1u << 16) | 0xfu, kPatternMask = (3u << 16) | 6u;
constexpr uint32_t kDmaMask = (3u << 30) | (1u << 29) | kEmbedded | kLowPower | (1u << 24);

struct Packet {uint8_t type, length, bytes[15];};
// qcom,mdss-dsi-timing-switch-command of wqhd_120hz_index_01, in order (wqhd_60hz_index_00 has 60 01).
constexpr Packet kSequence[] = {
    {0x39, 5, {0x2a, 0x00, 0x00, 0x05, 0x9f}},
    {0x39, 5, {0x2b, 0x00, 0x00, 0x0c, 0x7f}},
    {0x39, 3, {0xf0, 0x5a, 0x5a}},
    {0x39, 2, {0xc3, 0x0c}},
    {0x39, 3, {0xf0, 0xa5, 0xa5}},
    {0x39, 3, {0xf0, 0x5a, 0x5a}},
    {0x15, 2, {0xb9, 0x00}},
    {0x39, 4, {0xb0, 0x00, 0x06, 0xb9}},
    {0x39, 7, {0xb9, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}},
    {0x39, 2, {0xf7, 0x0f}},
    {0x39, 3, {0xf0, 0xa5, 0xa5}},
    {0x39, 3, {0xf0, 0x5a, 0x5a}},
    {0x39, 4, {0xb0, 0x00, 0x08, 0xcb}},
    {0x39, 2, {0xcb, 0x27}},
    {0x39, 3, {0xbd, 0x21, 0x82}},
    {0x39, 4, {0xb0, 0x00, 0x10, 0xbd}},
    {0x39, 2, {0xbd, 0x00}},
    {0x39, 4, {0xb0, 0x00, 0x21, 0xbd}},
    {0x39, 15, {0xbd, 0x03, 0x00, 0x06, 0x00, 0x09, 0x00, 0x0c, 0x00, 0x0f, 0x00, 0x15, 0x00, 0x21, 0x00}},
    {0x39, 4, {0xb0, 0x00, 0x61, 0xbd}},
    {0x39, 10, {0xbd, 0x04, 0x00, 0x08, 0x00, 0x0c, 0x00, 0x10, 0x00, 0x74}},
    {0x39, 4, {0xb0, 0x00, 0x12, 0xbd}},
    {0x39, 2, {0xbd, 0x01}},
    {0x39, 4, {0xb0, 0x00, 0x16, 0xbd}},
    {0x39, 3, {0xbd, 0x00, 0x00}},
    {0x39, 2, {0xbd, 0x21}},
    {0x39, 2, {0x60, 0x00}},
    {0x39, 2, {0xf7, 0x0f}},
    {0x39, 3, {0xf0, 0xa5, 0xa5}},
};
constexpr unsigned kPackets = sizeof(kSequence) / sizeof(kSequence[0]);
// The short way: unlock, rate, apply, lock.
constexpr uint8_t kShort[] = {11, 26, 27, 28};

// One packet in the controller's embedded form, marked last: header (length or the two bytes, type << 16, long | last << 24), then the
// bytes of a long write padded with ff. The rate byte is filled in here. Returns the words used.
constexpr unsigned kMaxWords = 6;
inline unsigned encode(const Packet &p, unsigned hz, uint32_t (&words)[kMaxWords]) {
    uint8_t bytes[16];
    for (unsigned i = 0; i < 16; ++i) bytes[i] = i < p.length ? p.bytes[i] : 0xff;
    if (bytes[0] == 0x60 && p.length == 2) bytes[1] = hz == 120 ? 0x00 : 0x01;
    if (p.type == 0x15) {words[0] = 0x80150000u | bytes[0] | uint32_t(bytes[1]) << 8; return 1;}
    words[0] = 0xc0390000u | p.length;
    const unsigned data = (p.length + 3u) / 4u;
    for (unsigned w = 0; w < data; ++w)
        words[1 + w] = bytes[4 * w] | uint32_t(bytes[4 * w + 1]) << 8 | uint32_t(bytes[4 * w + 2]) << 16 | uint32_t(bytes[4 * w + 3]) << 24;
    return 1 + data;
}

class Switch {
    Io io_;
    Result &r_;
    uint32_t dsi(uint32_t at) {return io_.dsiRead(io_.context, at);}
    void dsi(uint32_t at, uint32_t value) {io_.dsiWrite(io_.context, at, value);}
    uint32_t intf(uint32_t at) {return io_.intfRead(io_.context, at);}
    void intf(uint32_t at, uint32_t value) {io_.intfWrite(io_.context, at, value);}
    uint64_t now() {return io_.nowNs(io_.context);}

    // The interface's frame counter per second, x1000, over at least 16 frames. 0: too few within 0.6 s.
    uint32_t counter() {
        const uint64_t limit = now() + 600000000ull;
        const uint32_t idle = intf(kFrameCount);
        uint32_t first = idle;
        while (first == idle) {
            if (now() > limit) return 0;
            io_.sleepMs(io_.context, 1); first = intf(kFrameCount);
        }
        const uint64_t began = now();
        for (;;) {
            io_.sleepMs(io_.context, 1);
            const uint32_t count = intf(kFrameCount);
            const uint64_t at = now();
            if (count - first >= 16) return uint32_t(uint64_t(count - first) * 1000000000000ull / (at - began));
            if (at > limit) return 0;
        }
    }
    // Signals per second, x1000, from the rising edges seen in 150 ms. 0: fewer than three.
    template <class Level> uint32_t rate(Level level, uint32_t *pulseUs = nullptr) {
        const uint64_t limit = now() + 150000000ull;
        uint64_t first = 0, last = 0;
        unsigned edges = 0;
        bool previous = true;
        for (uint64_t at = now(); at < limit; at = now()) {
            const bool high = level();
            if (high && !previous) {if (!edges++) first = at; last = at;}
            if (!high && previous && edges == 1 && pulseUs) *pulseUs = uint32_t((at - first) / 1000);
            previous = high;
            io_.delayUs(io_.context, 3);
        }
        return edges < 3 ? 0 : uint32_t(uint64_t(edges - 1) * 1000000000000ull / (last - first));
    }
    // The panel's tear signals, and the frames the link sends: each is one stretch of the controller being busy with display data.
    uint32_t tears(uint32_t *pulseUs = nullptr) {return rate([this] {return io_.tearPin(io_.context);}, pulseUs);}
    uint32_t frames() {return rate([this] {return (dsi(kDsiStatus) & kMdpBusy) != 0;});}
    // The link's shortest busy stretch over the next frames, in us: how long one frame takes to send. 0: not seen.
    uint32_t busyTime() {
        const uint64_t limit = now() + 80000000ull;
        uint32_t best = 0;
        uint64_t rose = 0;
        bool previous = true;
        for (unsigned seen = 0; seen < 3 && now() < limit;) {
            const bool busy = (dsi(kDsiStatus) & kMdpBusy) != 0;
            if (busy && !previous) rose = now();
            if (!busy && previous && rose) {
                const uint32_t us = uint32_t((now() - rose) / 1000);
                if (!best || us < best) best = us;
                ++seen;
            }
            previous = busy;
            io_.delayUs(io_.context, 10);
        }
        return best;
    }
    void trace(Trace &t) {
        const uint64_t began = now();
        uint32_t previous = 4;
        t.count = 0;
        for (uint64_t us = 0; us < 30000 && t.count < kEvents; us = (now() - began) / 1000) {
            const uint32_t state = uint32_t(io_.tearPin(io_.context)) << 1 | ((dsi(kDsiStatus) & kMdpBusy) ? 1u : 0u);
            if (state != previous) t.at[t.count++] = uint32_t(us) << 2 | state;
            previous = state;
            io_.delayUs(io_.context, 2);
        }
    }
    void clearDone() {dsi(kDsiInterrupt, (dsi(kDsiInterrupt) & kInterruptMasks) | kDmaDone);}
    void snapshot() {r_.dsiStatus = dsi(kDsiStatus); r_.dsiInterrupt = dsi(kDsiInterrupt); r_.dsiAck = dsi(kDsiAck);}
    bool idle() {
        return !(dsi(kDsiStatus) & (kDmaBusy | kMdpBusy)) && !(dsi(kDsiPattern) & 7u) && (dsi(kDsiControl) & 1u) &&
               !(dsi(kDsiInterrupt) & kErrorPending) && !(dsi(kDsiAck) & kAckErrors);
    }
    uint32_t sendPacket(const Packet &packet, unsigned hz, bool lowPower) {
        uint32_t words[kMaxWords] = {};
        const unsigned count = encode(packet, hz, words);
        if (!idle()) return kLinkBusy;
        const uint32_t dma = dsi(kDsiDmaControl), length = dsi(kDsiDmaLength), trigger = dsi(kDsiTrigger), pattern = dsi(kDsiPattern),
                       control = dsi(kDsiControl);
        if (!(control & kCommandEnable)) dsi(kDsiControl, control | kCommandEnable);
        clearDone();
        dsi(kDsiTrigger, (trigger & ~kTriggerMask) | 4u);         // software trigger
        dsi(kDsiPattern, pattern | kPatternMask);                 // commands come from the FIFO
        for (unsigned i = 0; i < count; ++i) dsi(kDsiPatternData, words[i]);
        if (count & 1u) dsi(kDsiPatternData, 0);                  // the FIFO takes pairs
        dsi(kDsiDmaControl, (dma & ~kDmaMask) | kEmbedded | (lowPower ? kLowPower : 0));
        dsi(kDsiDmaLength, count * 4);
        dsi(kDsiDmaTrigger, 1);
        const uint64_t limit = now() + 50000000ull;
        while (!(dsi(kDsiInterrupt) & kDmaDone) || (dsi(kDsiStatus) & kDmaBusy)) {
            if (now() > limit) return kSendTimeout;               // the engine still owns the FIFO: leave its registers alone
            io_.delayUs(io_.context, 5);
        }
        const uint32_t ack = dsi(kDsiAck) & kAckErrors, bad = (dsi(kDsiInterrupt) & kErrorPending) | ack;
        if (bad) {                                                // reported once, then cleared, or no later command could go out
            snapshot();
            dsi(kDsiAck, ack); dsi(kDsiAck, 0);
            dsi(kDsiInterrupt, (dsi(kDsiInterrupt) & kInterruptMasks) | kErrorPending);
        }
        clearDone();
        dsi(kDsiPattern, dsi(kDsiPattern) & ~kPatternMask);
        dsi(kDsiFifoReset, 1); io_.delayUs(io_.context, 1); dsi(kDsiFifoReset, 0);
        dsi(kDsiDmaControl, (dsi(kDsiDmaControl) & ~kDmaMask) | (dma & kDmaMask));
        dsi(kDsiDmaLength, length);
        dsi(kDsiTrigger, (dsi(kDsiTrigger) & ~kTriggerMask) | (trigger & kTriggerMask));
        dsi(kDsiPattern, (dsi(kDsiPattern) & ~kPatternMask) | (pattern & kPatternMask));
        if (!(control & kCommandEnable)) dsi(kDsiControl, dsi(kDsiControl) & ~kCommandEnable);
        return bad ? kSendError : kOk;
    }
    // A sequence with the automatic refresh stopped. A reported link error does not end it (what the panel then does decides); a transfer
    // that never ends does.
    uint32_t send(unsigned hz, bool whole, bool lowPower, uint32_t *sent) {
        uint32_t worst = kOk;
        *sent = 0;
        intf(kAutorefresh, r_.autorefresh & ~kRefreshOn);
        io_.sleepMs(io_.context, 40);                             // the frame on its way ends
        for (unsigned i = 0; i < (whole ? kPackets : sizeof(kShort)); ++i) {
            const uint32_t error = sendPacket(kSequence[whole ? i : kShort[i]], hz, lowPower);
            if (error) worst = error;
            if (error == kSendTimeout || error == kLinkBusy) break;
            ++*sent;
        }
        intf(kAutorefresh, r_.autorefresh);
        io_.sleepMs(io_.context, 40);
        return worst;
    }
    // The tear check's line rate. Changed with the pin off and no frame on its way.
    void setTear(uint32_t count) {
        const uint32_t before = intf(kTearCount0);
        intf(kTearCount0, before & ~kTearPin);
        for (unsigned i = 0; i < 400; ++i) {
            io_.delayUs(io_.context, 50);
            const uint32_t line = intf(kTearLine) & 0xffffu;
            if (!line || line >= kHeight) break;
        }
        intf(kTearCount0, count & ~kTearPin);
        intf(kTearCount0, count);
    }
    uint32_t fail(uint32_t error) {r_.error = error; return r_.hz;}
    uint32_t done(unsigned way, uint32_t rate, uint32_t tear) {
        r_.way = way; r_.frameAfter = rate; r_.tearAfter = tear; r_.hz = 120; r_.error = kOk;
        return r_.hz;
    }

public:
    Switch(const Io &io, Result &result) : io_(io), r_(result) {}
    static bool near(uint32_t milliHz, unsigned hz) {return milliHz > hz * 920u && milliHz < hz * 1080u;}
    // Puts the panel at 120 Hz and returns the rate it then runs at. Reads only, until every check has passed; undone if the panel does
    // not take 120 frames a second afterwards.
    uint32_t run(unsigned hz) {
        r_ = {};
        r_.hz = 60;
        if (hz != 120) return fail(kBadRate);
        r_.autorefresh = intf(kAutorefresh);
        for (unsigned i = 0; i < kTearWords; ++i) r_.tear[i] = intf(kTearBase + 4 * i);
        const uint32_t slow = intf(kTearCount0);
        if (dsi(kDsiVersionReg) != kDsiVersion26) return fail(kDsiVersion);
        snapshot();
        r_.dsiDma = dsi(kDsiDmaControl); r_.dsiTrigger = dsi(kDsiTrigger);
        if (r_.dsiStatus == 0xffffffffu || !(dsi(kDsiControl) & 1u) || (r_.dsiAck & kAckErrors) || (r_.dsiInterrupt & kErrorPending))
            return fail(kDsiState);
        if (r_.autorefresh != (kRefreshOn | 1u)) return fail(kNoAutorefresh);
        r_.counterBefore = counter();
        r_.frameBefore = frames();
        if (!r_.frameBefore) return fail(kNoFrames);
        r_.busyUs = busyTime();
        r_.tearBefore = tears(&r_.pulseUs);
        if (near(r_.frameBefore, 120) && (!r_.tearBefore || near(r_.tearBefore, 120))) return done(0, r_.frameBefore, r_.tearBefore);   // already there
        if (!(slow & kTearPin)) return fail(kNoTearPin);
        const uint32_t count = slow & kTearCountMask;                                   // 19.2 MHz / (lines x 60): 100 for 3200 lines
        if (count < 88 || count > 110) return fail(kTearCount);
        if (!r_.busyUs || r_.busyUs > kMaxBusyUs) return fail(kLinkTooSlow);
        const uint32_t fast = (slow & ~kTearCountMask) | count / 2;
        trace(r_.slow);

        uint32_t error = kPanelStayed;
        for (unsigned n = 0; n < kWays; ++n) {
            Way &w = r_.ways[n];
            w.error = send(120, n > 0, n == 2, &w.sent);
            if (w.error == kSendTimeout) {error = kSendTimeout; break;}
            w.tearMilliHz = tears();
            // A readable pin that still says 60: the panel did not take it. No signal on the pin before either: the frames decide.
            if (r_.tearBefore && !near(w.tearMilliHz, 120)) continue;
            setTear(fast);
            io_.sleepMs(io_.context, 20);
            w.frameMilliHz = frames();
            if (!r_.fast.count) trace(r_.fast);
            if (near(w.frameMilliHz, 120)) {
                r_.counterAfter = counter();
                return done(n + 1, w.frameMilliHz, w.tearMilliHz);
            }
            setTear(slow);
            if (r_.tearBefore) {error = kFramesStayed; break;}                          // the panel is there: no other command helps
        }
        if (error != kSendTimeout) {
            uint32_t sent = 0;
            const uint32_t undone = send(60, true, false, &sent);
            r_.tearAfter = tears();
            r_.frameAfter = frames();
            r_.restored = !undone && near(r_.frameAfter, 60) && (!r_.tearBefore || near(r_.tearAfter, 60));
        }
        snapshot();
        return fail(error);
    }
};
}  // namespace zeus_panel
