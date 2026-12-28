// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host test for package/ZeusPanelRate.h: a simulated DSI v2.6 controller, tear check and command-mode panel on a virtual clock.
#include "../package/ZeusPanelRate.h"
#include <cstdio>
#include <cstring>
#include <map>
#include <vector>
using namespace zeus_panel;
struct Sim {
    uint64_t ns = 0, epoch = 0; uint32_t base = 0; unsigned panelHz = 60; uint32_t busyUs = 6900;
    std::map<uint32_t, uint32_t> dsi, intf; std::vector<uint32_t> fifo; unsigned sends = 0, dsiWrites = 0, intfWrites = 0, overlap = 0;
    bool ignore = false, stuck = false, ack = false, dead = false, unlocked = false; uint8_t staged = 0xff;
    Sim() {
        dsi[kDsiVersionReg] = kDsiVersion26; dsi[kDsiControl] = 0x1f5; dsi[kDsiDmaControl] = 0x14000000; dsi[kDsiTrigger] = 0x80000004;
        dsi[kDsiInterrupt] = 0x02000002; dsi[kDsiDmaLength] = 0x24; dsi[kDsiPattern] = 0;
        intf[kTearCount0] = (1u << 20) | (1u << 19) | 98; intf[kAutorefresh] = 0x80000001;
    }
    uint64_t period() const {return 1000000000ull / panelHz;}
    uint32_t frames() const {return dead ? 7 : base + uint32_t((ns - epoch) / period());}
    bool busy() const {return !dead && (ns - epoch) % period() < busyUs * 1000ull;}
    void rate(unsigned hz) {base = frames(); epoch = ns - (ns - epoch) % period(); panelHz = hz;}
    void trigger() {
        ++sends; if (busy()) ++overlap;
        if (stuck) {dsi[kDsiStatus] |= kDmaBusy; return;}
        dsi[kDsiInterrupt] |= kDmaDone; if (ack) {dsi[kDsiAck] |= 1; dsi[kDsiInterrupt] |= kErrorPending;}
        // The panel: parse the packets exactly as they go out.
        std::vector<uint8_t> bytes; size_t at = 0; bool last = false;
        while (at < fifo.size() && !last) {
            const uint32_t h = fifo[at++], n = h & 0xffff; last = h >> 31;
            if (((h >> 16) & 0xff) != 0x39 || !(h & 0x40000000)) {printf("bad header %08x\n", h); return;}
            bytes.clear(); for (uint32_t i = 0; i < n; ++i) bytes.push_back(uint8_t(fifo[at + i / 4] >> (8 * (i % 4))));
            at += (n + 3) / 4;
            if (bytes == std::vector<uint8_t>{0xf0, 0x5a, 0x5a}) unlocked = true;
            else if (bytes == std::vector<uint8_t>{0xf0, 0xa5, 0xa5}) unlocked = false;
            else if (bytes.size() == 2 && bytes[0] == 0x60 && unlocked) staged = bytes[1];
            else if (bytes == std::vector<uint8_t>{0xf7, 0x0f} && unlocked && !ignore) rate(staged == 0 ? 120 : staged == 1 ? 60 : 30);
        }
        if (at != fifo.size() || !last || unlocked || at * 4 != dsi[kDsiDmaLength]) {printf("bad stream\n"); panelHz = 1;}
        fifo.clear();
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
        [](void *c, uint32_t r, uint32_t v) {++S(c)->intfWrites; S(c)->intf[r] = v;},
        [](void *c, unsigned us) {S(c)->ns += us * 1000ull;}, [](void *c, unsigned ms) {S(c)->ns += ms * 1100000ull;},
        [](void *c) -> uint64_t {return S(c)->ns;}};
}
static int failures;
#define CHECK(x) do {if (!(x)) {printf("FAIL %s:%d %s\n", name, __LINE__, #x); ++failures;}} while (0)
template <class F, class G> static void test(const char *name, F prepare, G check) {
    Sim s; prepare(s); const auto dsi = s.dsi, intf = s.intf; Result r; Switch(io(s), r).run(120);
    printf("%-22s error=%u send=%u hz=%u before=%u after=%u busy=%u tear=%08x restored=%u sends=%u time=%llums\n", name, r.error, r.sendError, r.hz,
           r.milliHzBefore, r.milliHzAfter, r.busyUs, r.tearAfter, r.restored, s.sends, (unsigned long long)(s.ns / 1000000));
    CHECK(!s.overlap); CHECK(r.hz == s.panelHz);   // iOS is told what the panel does, in every case

    if (!s.stuck) for (uint32_t at : {kDsiControl, kDsiDmaControl, kDsiDmaLength, kDsiTrigger, kDsiPattern}) CHECK(s.dsi[at] == dsi.at(at));
    check(s, r, name);
}
int main() {
    { const char *name = "encode"; uint32_t w[kWords]; encode(120, w); CHECK(w[0] == 0x40390003 && w[1] == 0xff5a5af0 && w[3] == 0xffff0060 && w[6] == 0xc0390003);
      encode(60, w); CHECK(w[3] == 0xffff0160); CHECK(tearCount(60) == 98 && tearCount(120) == 49); }
    auto untouched = [](Sim &s, const char *name) {CHECK(!s.dsiWrites && !s.intfWrites && !s.sends && s.panelHz == 60);};
    test("switch", [](Sim &) {}, [](Sim &s, Result &r, const char *name) {CHECK(!r.error && r.hz == 120 && s.panelHz == 120 && s.sends == 1); CHECK((s.intf[kTearCount0]) == ((3u << 19) | 49));});
    test("slow but fits", [](Sim &s) {s.busyUs = 7300;}, [](Sim &s, Result &r, const char *name) {CHECK(r.hz == 120 && s.panelHz == 120);});
    test("already 120", [](Sim &s) {s.panelHz = 120;}, [&](Sim &s, Result &r, const char *name) {CHECK(!r.error && r.hz == 120 && !s.dsiWrites && !s.intfWrites);});
    test("panel ignores it", [](Sim &s) {s.ignore = true;}, [](Sim &s, Result &r, const char *name) {CHECK(r.error == kRateNotReached && r.hz == 60 && r.restored && s.sends == 2 && s.intf[kTearCount0] == ((3u << 19) | 98));});
    test("panel error", [](Sim &s) {s.ack = true;}, [](Sim &s, Result &r, const char *name) {CHECK(!r.error && r.sendError == kSendError && r.hz == 120 && !(s.dsi[kDsiInterrupt] & kErrorPending));});
    test("error and ignored", [](Sim &s) {s.ack = s.ignore = true;}, [](Sim &s, Result &r, const char *name) {CHECK(r.error == kSendError && r.hz == 60 && s.intf[kTearCount0] == ((3u << 19) | 98));});
    test("engine stuck", [](Sim &s) {s.stuck = true;}, [](Sim &s, Result &r, const char *name) {CHECK(r.error == kSendTimeout && r.hz == 60 && s.sends == 1 && s.panelHz == 60);});
    test("link too slow", [](Sim &s) {s.busyUs = 8250;}, [&](Sim &s, Result &r, const char *name) {CHECK(r.error == kLinkTooSlow); untouched(s, name);});
    test("other DSI version", [](Sim &s) {s.dsi[kDsiVersionReg] = 0x20070000;}, [&](Sim &s, Result &r, const char *name) {CHECK(r.error == kDsiVersion); untouched(s, name);});
    test("no tear pin", [](Sim &s) {s.intf[kTearCount0] = (1u << 19) | 98;}, [&](Sim &s, Result &r, const char *name) {CHECK(r.error == kNoTearPin); untouched(s, name);});
    test("unknown tear count", [](Sim &s) {s.intf[kTearCount0] = (3u << 19) | 300;}, [&](Sim &s, Result &r, const char *name) {CHECK(r.error == kTearCount); untouched(s, name);});
    test("autorefresh off", [](Sim &s) {s.intf[kAutorefresh] = 0;}, [&](Sim &s, Result &r, const char *name) {CHECK(r.error == kNoAutorefresh); untouched(s, name);});
    test("no frames", [](Sim &s) {s.dead = true;}, [&](Sim &s, Result &r, const char *name) {CHECK(r.error == kNoFrames); untouched(s, name);});
    printf(failures ? "PANEL_RATE_FAILED %d\n" : "PANEL_RATE_OK\n", failures); return failures != 0;
}
