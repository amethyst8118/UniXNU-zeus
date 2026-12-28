// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host test for package/ZeusPanelRate.h: a simulated DSI v2.6 controller, tear check and command-mode panel on a virtual clock.
#include "../package/ZeusPanelRate.h"
#include <cstdio>
#include <cstring>
#include <map>
#include <vector>
using namespace zeus_panel;
struct Sim {
    uint64_t ns = 0, epoch = 0; uint32_t base = 0; unsigned panelHz = 60; uint32_t busyUs = 7074;
    std::map<uint32_t, uint32_t> dsi, intf; std::vector<uint32_t> fifo; unsigned sends = 0, dsiWrites = 0, intfWrites = 0, bad = 0;
    // What this panel needs: 0 the short way, 1 the whole sequence, 2 low-power signalling, 9 nothing works.
    unsigned needs = 0; bool stuck = false, ack = false, dead = false, unlocked = false, noPin = false;
    uint32_t lateLines = 0;                                                  // the frame is ready this many lines after the tear signal
    uint8_t staged = 0xff; unsigned seen = 0;
    Sim() {
        dsi[kDsiVersionReg] = kDsiVersion26; dsi[kDsiControl] = 0x1f5; dsi[kDsiDmaControl] = 0x14000000; dsi[kDsiTrigger] = 0x80000004;
        dsi[kDsiInterrupt] = 0x02000502; dsi[kDsiDmaLength] = 0x24; dsi[kDsiPattern] = 0;
        intf[kTearCount0] = 0x180064; intf[kAutorefresh] = 0x80000001; intf[kTearStart] = 3200; intf[kTearWrCount] = 3205; intf[kTearThreshold] = 0x40004;
    }
    bool on() {return intf[kAutorefresh] >> 31;}
    uint64_t panel() const {return 1000000000ull / panelHz;}
    uint64_t period() {return panel() * (panelHz == 120 && lateLines > (intf[kTearThreshold] & 0xffff) ? 2 : 1);}
    uint32_t frames() {return dead ? 7 : base + (on() ? uint32_t((ns - epoch) / period()) : 0);}
    bool busy() {return !dead && on() && (ns - epoch) % period() < busyUs * 1000ull;}
    void fold() {base = frames(); epoch = ns;}
    void trigger() {
        ++sends; if (busy() || on()) ++bad;                                  // commands only while no frame can start
        if (stuck) {dsi[kDsiStatus] |= kDmaBusy; return;}
        dsi[kDsiInterrupt] |= kDmaDone; if (ack) {dsi[kDsiAck] |= 1; dsi[kDsiInterrupt] |= kErrorPending;}
        if (fifo.size() % 2 || fifo.empty()) {++bad; return;}
        const uint32_t h = fifo[0]; std::vector<uint8_t> b; const uint32_t type = (h >> 16) & 0xff; size_t used = 1;
        if (!(h >> 31)) ++bad;
        if (type == 0x15) b = {uint8_t(h), uint8_t(h >> 8)};
        else if (type == 0x39 && (h & 0x40000000)) {const uint32_t n = h & 0xffff; for (uint32_t i = 0; i < n; ++i) b.push_back(uint8_t(fifo[1 + i / 4] >> (8 * (i % 4)))); used += (n + 3) / 4;}
        else ++bad;
        if (dsi[kDsiDmaLength] != used * 4) ++bad;
        fifo.clear();
        const unsigned way = dsi[kDsiDmaControl] & kLowPower ? 2 : 1;
        // Byte for byte the device tree's packet at this place, apart from the rate.
        if (b.size() == 2 && b[0] == 0x60) staged = b[1];
        if (b == std::vector<uint8_t>{0xf0, 0x5a, 0x5a}) unlocked = true;
        if (b == std::vector<uint8_t>{0xf0, 0xa5, 0xa5}) unlocked = false;
        if (seen < kPackets && b.size() == kSequence[seen].length && (b[0] == 0x60 || !memcmp(b.data(), kSequence[seen].bytes, b.size()))) ++seen; else seen = b[0] == 0x2a;
        const bool whole = seen == 28;                                        // everything up to the last apply
        if (b == std::vector<uint8_t>{0xf7, 0x0f} && unlocked && staged != 0xff && (staged == 1 || needs == 0 || (whole && needs == 1) || (whole && needs == 2 && way == 2))) {fold(); panelHz = staged == 0 ? 120 : 60;}
    }
};
static Sim *S(void *c) {return static_cast<Sim *>(c);}
static Io io(Sim &s) {
    return {&s,
        [](void *c, uint32_t r) -> uint32_t {S(c)->ns += 200; uint32_t v = S(c)->dsi[r]; if (r == kDsiStatus && S(c)->busy()) v |= kMdpBusy; return v;},
        [](void *c, uint32_t r, uint32_t v) {
            Sim &s = *S(c); s.ns += 100; ++s.dsiWrites;
            if (r == kDsiInterrupt) {uint32_t &i = s.dsi[r]; i = (v & kInterruptMasks) | (i & ~kInterruptMasks & ~v); return;}
            if (r == kDsiPatternData) {s.fifo.push_back(v); return;}
            if (r == kDsiAck) {s.dsi[r] &= ~v; return;}
            if (r == kDsiFifoReset) {if (v) s.fifo.clear(); return;}
            if (r == kDsiDmaTrigger) {s.trigger(); return;}
            s.dsi[r] = v;},
        [](void *c, uint32_t r) -> uint32_t {Sim &s = *S(c); s.ns += 200; if (r == kFrameCount) return s.frames();
            if (r == kTearLine) return s.busy() ? uint32_t((s.ns - s.epoch) % s.period() * kHeight / (s.busyUs * 1000ull)) + 1 : kHeight + 5; return s.intf[r];},
        [](void *c, uint32_t r, uint32_t v) {Sim &s = *S(c); ++s.intfWrites; s.fold(); s.intf[r] = v;},
        [](void *c) -> bool {Sim &s = *S(c); s.ns += 200; return !s.noPin && s.ns % s.panel() < 150000;},
        [](void *c, unsigned us) {S(c)->ns += us * 1000ull;}, [](void *c, unsigned ms) {S(c)->ns += ms * 1100000ull;},
        [](void *c) -> uint64_t {return S(c)->ns;}};
}
static int failures;
#define CHECK(x) do {if (!(x)) {printf("FAIL %s:%d %s\n", name, __LINE__, #x); ++failures;}} while (0)
template <class F, class G> static void test(const char *name, F prepare, G check) {
    Sim s; prepare(s); const auto dsi = s.dsi, intf = s.intf; Result r; Switch(io(s), r).run(120);
    printf("%-22s error=%u way=%u hz=%u frames %u>%u tear %u>%u pulse=%u busy=%u restored=%u sends=%u %llums\n", name, r.error, r.way, r.hz,
           r.frameBefore, r.frameAfter, r.tearBefore, r.tearAfter, r.pulseUs, r.busyUs, r.restored, s.sends, (unsigned long long)(s.ns / 1000000));
    CHECK(!s.bad); CHECK(r.hz == s.panelHz);                                  // iOS is told what the panel does, in every case
    CHECK(s.intf[kAutorefresh] == intf.at(kAutorefresh));
    if (!s.stuck) for (uint32_t at : {kDsiControl, kDsiDmaControl, kDsiDmaLength, kDsiTrigger, kDsiPattern}) CHECK(s.dsi[at] == dsi.at(at));
    if (r.hz == 60) for (auto &x : intf) CHECK(s.intf[x.first] == x.second);  // everything put back
    else if (r.way) CHECK(s.intf[kTearCount0] == 0x180032 && s.intf[kTearThreshold] == (0x40000 | r.window) && s.intf[kTearWrCount] == 3200 + r.window + 1);
    check(s, r, name);
}
#define CASE [](Sim &s, Result &r, const char *name)
int main() {
    auto untouched = [](Sim &s, const char *name) {CHECK(!s.dsiWrites && !s.intfWrites && !s.sends && s.panelHz == 60);};
    test("short way", [](Sim &) {}, CASE {CHECK(!r.error && r.way == 1 && s.sends == 4);});
    test("whole sequence", [](Sim &s) {s.needs = 1;}, CASE {CHECK(!r.error && r.way == 2 && s.sends == 33);});
    test("low power", [](Sim &s) {s.needs = 2;}, CASE {CHECK(!r.error && r.way == 3);});
    test("panel never", [](Sim &s) {s.needs = 9;}, CASE {CHECK(r.error == kPanelStayed && r.restored);});
    test("no pin, whole", [](Sim &s) {s.needs = 1; s.noPin = true;}, CASE {CHECK(!r.error && r.way == 2);});
    test("no pin, never", [](Sim &s) {s.needs = 9; s.noPin = true;}, CASE {CHECK(r.error == kPanelStayed && r.restored);});
    test("late 50 lines", [](Sim &s) {s.lateLines = 50;}, CASE {CHECK(!r.error && r.way == 1 && r.window == 128 && s.sends == 4 && r.fast.count > 6 && r.final.count > 6);});
    test("late 900 lines", [](Sim &s) {s.lateLines = 900;}, CASE {CHECK(!r.error && r.window == 1024);});
    test("always late", [](Sim &s) {s.lateLines = 5000;}, CASE {CHECK(r.error == kFramesStayed && r.restored && Switch::near(r.ways[0].tearMilliHz, 120) && Switch::near(r.ways[0].frameMilliHz[4], 60));});
    test("odd window", [](Sim &s) {s.intf[kTearThreshold] = 0x40010;}, [&](Sim &s, Result &r, const char *name) {CHECK(r.error == kTearCount); untouched(s, name);});
    test("already 120", [](Sim &s) {s.panelHz = 120;}, CASE {CHECK(!r.error && r.way == 0 && !s.dsiWrites && !s.intfWrites);});
    test("link errors", [](Sim &s) {s.ack = true;}, CASE {CHECK(!r.error && r.ways[0].error == kSendError && !(s.dsi[kDsiInterrupt] & kErrorPending));});
    test("engine stuck", [](Sim &s) {s.stuck = true;}, CASE {CHECK(r.error == kSendTimeout && s.sends == 1);});
    test("link too slow", [](Sim &s) {s.busyUs = 8250;}, [&](Sim &s, Result &r, const char *name) {CHECK(r.error == kLinkTooSlow); untouched(s, name);});
    test("other DSI version", [](Sim &s) {s.dsi[kDsiVersionReg] = 0x20070000;}, [&](Sim &s, Result &r, const char *name) {CHECK(r.error == kDsiVersion); untouched(s, name);});
    test("no tear pin", [](Sim &s) {s.intf[kTearCount0] = 0x80064;}, [&](Sim &s, Result &r, const char *name) {CHECK(r.error == kNoTearPin); untouched(s, name);});
    test("unknown tear count", [](Sim &s) {s.intf[kTearCount0] = 0x18012c;}, [&](Sim &s, Result &r, const char *name) {CHECK(r.error == kTearCount); untouched(s, name);});
    test("autorefresh off", [](Sim &s) {s.intf[kAutorefresh] = 0;}, [&](Sim &s, Result &r, const char *name) {CHECK(r.error == kNoAutorefresh); untouched(s, name);});
    test("no frames", [](Sim &s) {s.dead = true;}, [&](Sim &s, Result &r, const char *name) {CHECK(r.error == kNoFrames); untouched(s, name);});
    printf(failures ? "PANEL_RATE_FAILED %d\n" : "PANEL_RATE_OK\n", failures); return failures != 0;
}
