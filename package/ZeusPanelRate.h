// SPDX-License-Identifier: BSD-2-Clause-Patent
// Panel refresh rate for zeus (SM8450, DPU 8.1, DSI0 v2.6, panel l2_38_0c_0a: 1440x3200, DSC, command mode). Pure logic over callbacks,
// so tests/zeus_panel_rate_host.cpp runs it against a simulated controller; DisplayTimingProbe.cpp supplies the registers.
//
// The live device tree (qcom,mdss_dsi_l2_38_0c_0a_dsc_cmd) gives every rate the same clock, PHY timings and transfer time. Its 60 and
// 120 Hz sequences, both the power-on and the timing-switch one, differ in one byte: DCS 0x60 = 01 (60 Hz) or 00 (120 Hz), inside
// F0 5A 5A (unlock) ... F7 0F (apply), F0 A5 A5 (lock). Everything else in the switch sequence is already in the panel, so only those four
// packets are sent. They fit the controller's 64-byte command FIFO: no memory, no display SMMU.
//
// The command FIFO sequence and the tear-check update follow UniXNU's Xiaomi 12T Pro port (diting, SM8475, the same DSI v2.6 block:
// drivers/DitingPower/DitingBacklightProtocol.h and DitingPanelTear.h, BSD-2-Clause-Patent), which reached 121.04 Hz this way.
#pragma once
#include <stdint.h>

namespace zeus_panel {

struct Io {
    void *context;
    uint32_t (*dsiRead)(void *, uint32_t);
    void (*dsiWrite)(void *, uint32_t, uint32_t);
    uint32_t (*intfRead)(void *, uint32_t);              // interface 1 (DSI0)
    void (*intfWrite)(void *, uint32_t, uint32_t);
    void (*delayUs)(void *, unsigned);
    void (*sleepMs)(void *, unsigned);
    uint64_t (*nowNs)(void *);
};

enum Error : uint32_t {
    kOk = 0, kBadRate = 1, kDsiVersion = 2, kDsiState = 3, kNoAutorefresh = 4, kNoTearPin = 5, kTearCount = 6, kLinkTooSlow = 7,
    kNoGap = 8, kSendTimeout = 9, kSendError = 10, kTearWrite = 11, kRateNotReached = 12, kNoFrames = 13,
};

struct Result {
    uint32_t error, sendError, hz;                       // hz: what the panel runs at afterwards (60 or 120)
    uint32_t milliHzBefore, milliHzAfter, busyUs;        // frames sent per second (x1000); time the link needs for one frame
    uint32_t tearBefore, tearAfter, autorefresh, dsiStatus, dsiInterrupt, dsiAck;
    uint32_t restored;                                   // 1: the switch was undone and 60 Hz confirmed again
};

// INTF registers (from the interface's base).
constexpr uint32_t kFrameCount = 0xac, kTearCount0 = 0x288, kTearLine = 0x2b0, kAutorefresh = 0x2b4;
constexpr uint32_t kTearPin = 1u << 20, kTearCountMask = 0x7ffffu;
constexpr uint32_t kHeight = 3200, kTotalLines = 3200 + 24 + 24 + 8;
constexpr uint32_t kXoHz = 19200000u;
// The link needs up to 7300 us a frame (qcom,mdss-mdp-transfer-time-us); a frame period at 120 Hz is 8333 us.
constexpr uint32_t kMaxBusyUs = 8100;

// DSI controller registers.
constexpr uint32_t kDsiVersionReg = 0x000, kDsiControl = 0x004, kDsiStatus = 0x008, kDsiDmaControl = 0x03c, kDsiDmaLength = 0x04c,
                   kDsiAck = 0x068, kDsiTrigger = 0x084, kDsiDmaTrigger = 0x090, kDsiInterrupt = 0x110, kDsiPattern = 0x15c,
                   kDsiPatternData = 0x17c, kDsiFifoReset = 0x1ec;
constexpr uint32_t kDsiVersion26 = 0x20060000u, kDmaBusy = 1u << 1, kMdpBusy = 1u << 2, kDmaDone = 1u << 0, kErrorPending = 1u << 24;
constexpr uint32_t kCommandEnable = 1u << 2, kAckErrors = 0x1193bfffu;
// The interrupt register's mask bits; the others are status bits, cleared by writing one.
constexpr uint32_t kInterruptMasks = (1u << 1) | (1u << 9) | (1u << 11) | (1u << 13) | (1u << 15) | (1u << 17) | (1u << 21) | (1u << 25) |
                                     (1u << 29) | (1u << 31);
constexpr uint32_t kTriggerMask = (1u << 16) | 0xfu, kPatternMask = (3u << 16) | 6u;
constexpr uint32_t kDmaMask = (3u << 30) | (1u << 29) | (1u << 28) | (1u << 26) | (1u << 24);

inline uint32_t tearCount(unsigned hz) {return hz ? kXoHz / (kTotalLines * hz) : 0;}

// Four DCS long writes in the controller's embedded form: header (length | type 0x39 << 16 | long, last << 24), then the bytes padded with ff.
constexpr unsigned kWords = 8;
inline void encode(unsigned hz, uint32_t (&words)[kWords]) {
    const uint32_t more = 0x40390000u, last = 0xc0390000u;
    words[0] = more | 3; words[1] = 0xff5a5af0u;
    words[2] = more | 2; words[3] = hz == 120 ? 0xffff0060u : 0xffff0160u;
    words[4] = more | 2; words[5] = 0xffff0ff7u;
    words[6] = last | 3; words[7] = 0xffa5a5f0u;
}

class Switch {
    Io io_;
    Result &r_;
    uint32_t dsi(uint32_t at) {return io_.dsiRead(io_.context, at);}
    void dsi(uint32_t at, uint32_t value) {io_.dsiWrite(io_.context, at, value);}
    uint32_t intf(uint32_t at) {return io_.intfRead(io_.context, at);}
    void intf(uint32_t at, uint32_t value) {io_.intfWrite(io_.context, at, value);}
    uint64_t now() {return io_.nowNs(io_.context);}

    // Frames sent per second, x1000, over at least 16 frames: from one change of the frame count to a later one. 0: no frames.
    uint32_t measure() {
        const uint64_t limit = now() + 1000000000ull;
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
    // Waits for the end of a frame, so the commands go into the gap before the next one.
    bool waitGap() {
        const uint64_t limit = now() + 60000000ull;
        bool busy = false;
        while (now() < limit) {
            const bool current = (dsi(kDsiStatus) & kMdpBusy) != 0;
            if (busy && !current) return true;
            busy = current;
            io_.delayUs(io_.context, 5);
        }
        return false;
    }
    void clearDone() {dsi(kDsiInterrupt, (dsi(kDsiInterrupt) & kInterruptMasks) | kDmaDone);}
    bool idle() {
        return !(dsi(kDsiStatus) & (kDmaBusy | kMdpBusy)) && !(dsi(kDsiPattern) & 7u) && (dsi(kDsiControl) & 1u) &&
               !(dsi(kDsiInterrupt) & kErrorPending) && !(dsi(kDsiAck) & kAckErrors);
    }
    uint32_t send(unsigned hz) {
        uint32_t words[kWords];
        encode(hz, words);
        if (!waitGap() || !idle()) return kNoGap;
        const uint32_t dma = dsi(kDsiDmaControl), length = dsi(kDsiDmaLength), trigger = dsi(kDsiTrigger), pattern = dsi(kDsiPattern),
                       control = dsi(kDsiControl);
        if (!(control & kCommandEnable)) dsi(kDsiControl, control | kCommandEnable);
        clearDone();
        dsi(kDsiTrigger, (trigger & ~kTriggerMask) | 4u);         // software trigger
        dsi(kDsiPattern, pattern | kPatternMask);                 // commands come from the FIFO
        for (uint32_t word : words) dsi(kDsiPatternData, word);
        dsi(kDsiDmaControl, (dma & ~kDmaMask) | (1u << 28));      // embedded packet headers, high speed as the device tree asks
        dsi(kDsiDmaLength, kWords * 4);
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
        if (!(control & kCommandEnable) && !(dsi(kDsiStatus) & kMdpBusy)) dsi(kDsiControl, dsi(kDsiControl) & ~kCommandEnable);
        return bad ? kSendError : kOk;
    }
    // The tear check's line rate: XO / (total lines x rate). Changed with the tear pin off and no frame on its way.
    bool setTear(uint32_t wanted) {
        const uint32_t before = intf(kTearCount0);
        if (before == wanted) return true;
        intf(kTearCount0, before & ~kTearPin);
        bool drained = false;
        for (unsigned i = 0; i < 400 && !drained; ++i) {
            io_.delayUs(io_.context, 50);
            const uint32_t line = intf(kTearLine) & 0xffffu;
            drained = !line || line >= kHeight;
        }
        if (!drained) {intf(kTearCount0, before); return false;}
        intf(kTearCount0, wanted & ~kTearPin);
        intf(kTearCount0, wanted);
        return intf(kTearCount0) == wanted;
    }
    uint32_t fail(uint32_t error) {r_.error = error; return r_.hz;}
    static bool near(uint32_t milliHz, unsigned hz) {return milliHz > hz * 920u && milliHz < hz * 1080u;}
    void snapshot() {r_.dsiStatus = dsi(kDsiStatus); r_.dsiInterrupt = dsi(kDsiInterrupt); r_.dsiAck = dsi(kDsiAck);}

public:
    Switch(const Io &io, Result &result) : io_(io), r_(result) {}
    // Puts the panel at 120 Hz and returns the rate it then runs at. Reads only, until every check has passed; undone if the panel does
    // not take 120 frames a second afterwards.
    uint32_t run(unsigned hz) {
        r_ = {};
        r_.hz = 60;
        if (hz != 120) return fail(kBadRate);
        r_.autorefresh = intf(kAutorefresh);
        r_.tearBefore = r_.tearAfter = intf(kTearCount0);
        if (dsi(kDsiVersionReg) != kDsiVersion26) return fail(kDsiVersion);
        snapshot();
        if (!(r_.dsiStatus != 0xffffffffu && (dsi(kDsiControl) & 1u) && !(r_.dsiAck & kAckErrors) && !(r_.dsiInterrupt & kErrorPending)))
            return fail(kDsiState);
        if (r_.autorefresh != 0x80000001u) return fail(kNoAutorefresh);
        r_.milliHzBefore = measure();
        if (!r_.milliHzBefore) return fail(kNoFrames);
        r_.busyUs = busyTime();
        if (near(r_.milliHzBefore, 120)) {r_.milliHzAfter = r_.milliHzBefore; r_.hz = 120; return r_.hz;}   // already there
        if (!(r_.tearBefore & kTearPin)) return fail(kNoTearPin);
        const uint32_t count = r_.tearBefore & kTearCountMask;
        if (count < tearCount(60) * 9 / 10 || count > tearCount(60) * 11 / 10) return fail(kTearCount);
        if (!r_.busyUs || r_.busyUs > kMaxBusyUs) return fail(kLinkTooSlow);

        // What the panel then does decides, not what the link reported: a reported error with 120 frames a second is a success.
        const uint32_t fast = (r_.tearBefore & ~kTearCountMask) | tearCount(120);
        r_.sendError = send(120);
        if (r_.sendError != kSendError) snapshot();
        if (r_.sendError == kNoGap) return fail(kNoGap);
        const bool tuned = setTear(fast);
        io_.sleepMs(io_.context, 60);
        r_.milliHzAfter = measure();
        r_.tearAfter = intf(kTearCount0);
        if (tuned && near(r_.milliHzAfter, 120)) {r_.hz = 120; return r_.hz;}
        const uint32_t error = !tuned ? kTearWrite : r_.sendError ? r_.sendError : kRateNotReached;
        if (error == kSendTimeout) {setTear(r_.tearBefore); r_.tearAfter = intf(kTearCount0); return fail(error);}
        const uint32_t undone = send(60);
        const bool tear = setTear(r_.tearBefore);
        io_.sleepMs(io_.context, 60);
        r_.milliHzAfter = measure();
        r_.tearAfter = intf(kTearCount0);
        r_.restored = !undone && tear && near(r_.milliHzAfter, 60);
        if (near(r_.milliHzAfter, 120)) r_.hz = 120;              // could not be undone: report what the panel does
        return fail(error);
    }
};
}  // namespace zeus_panel
