// SPDX-License-Identifier: BSD-2-Clause-Patent
// Display controller state (boot argument dpu=1..3), from sheng's package/DisplayTimingProbe.cpp (refs/UniXNU_UniXNU-sheng 762e796),
// unchanged but for this comment and zeus's pipe list (8 pipes). A read-only look at what the boot loader left running (dpu=3 also re-latches the VIG pipes on CTL 0).
// zeus facts (device/dt/live-merged.dts, qcom,sde-kms at 0xae00000, qcom,sde-off 0x1000): the MDP block is at 0xae01000 as on sheng; the
// DSI interfaces sit at mdp_phys + 0x36000 / 0x37000 (sde-intf-off, types dp/dsi/dsi/dp) = MDP + 0x35000 / 0x36000, CTL 0..5 at
// mdp_phys + 0x16000 + 0x1000 * n = MDP + 0x15000 + ..., so sheng's offsets name the same blocks. The panel (l2_38_0c_0a) is DSI command
// mode with DSC, so the tear-check and autorefresh words (dpu=2) say how often the hardware sends the framebuffer to it.
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>
#include "ZeusPanelRate.h"

// [0] stage (1 mapped, 2 first sample, 3 second sample; negative: the step that failed), [1] MDP hardware version,
// per interface i (0, 1) at [2 + 8 * i]: timing engine enable, config, frame/line counter enable, frame count at the first sample,
// frame count one second later, line count, vsync period (lines), status; [18] microseconds between the two samples; [19] the frame period
// in microseconds, timed on the line counter of interface 1 (0: the counter does not move). The panel's refresh rate is that period's
// inverse, or the frames counted in [18]; the display driver's own refresh tick (boot argument vsync) is a timer and says nothing about it.
extern "C" {volatile uint32_t native_dpu_stats[20];}
// Per pipe (VIG 0..3, DMA 0..5): source size, source address 0, stride 0, source format; [40] the boot framebuffer's physical address
// (low 32 bits), [41] its high bits; per CTL 0..3 at [42 + 3 * n]: layer mixer 0 setting, flush, interface active.
extern "C" {volatile uint32_t native_dpu_pipes[54];}
// dpu=2: VIG 0 and 1 at [10 * k]: source x/y, output size, output x/y, source address 1, unpack pattern, operation mode, UBWC control,
// fetch configuration, address status; CTL 0 at [20]: top, start, fetch pipes active, interface flush, pipes active, layers active, interface
// master; interfaces 1 and 2 at [27 + 2 * i]: tear check enable, autorefresh configuration.
// dpu=3 also writes each VIG pipe's current address back and flushes the two pipes on CTL 0 (the picture cannot change), to time the
// latch: [31] flush before, [32] right after the write, [33] microseconds until the pipe bits clear (all ones: still set after 100 ms),
// [34] flush at the end, [35] interface 1 frame count before, [36] after. Every level: [37] and [38] the horizontal sync control of interfaces
// 1 and 2 (pulse width, period << 16), which with the vsync period names the panel mode the boot loader set.
extern "C" {volatile uint32_t native_dpu_more[40];}

namespace {
constexpr uint64_t kMdp = 0xae01000, kMdpBytes = 0x8f000;
constexpr uint32_t kIntf[2] = {0x35000, 0x36000};
constexpr uint32_t kTimingEnable = 0x6c, kConfig = 0x04, kCountEnable = 0xa8, kFrameCount = 0xac, kLineCount = 0xb0,
                   kVsyncPeriod = 0x0c, kStatus = 0x26c, kHsyncControl = 0x08;
// zeus (SM8450, DPU 8.1) has 4 VIG and 4 DMA pipes (live DT qcom,sde-sspp-off 0x5000..0xb000, 0x25000..0x2b000 from mdp_phys);
// sheng's DMA 4 and 5 (0x2c000, 0x2e000) do not exist here and reading them stalled the phone (2026-11-19), so slots 8 and 9 stay 0.
constexpr uint32_t kPipes[10] = {0x4000, 0x6000, 0x8000, 0xa000, 0x24000, 0x26000, 0x28000, 0x2a000, 0, 0};
constexpr unsigned kPipeCount = 8;
constexpr uint32_t kSrcSize = 0x00, kSrc0 = 0x14, kStride0 = 0x24, kFormat = 0x30;
constexpr uint32_t kCtl = 0x15000, kCtlStride = 0x1000, kCtlLayer0 = 0x00, kCtlFlush = 0x18, kCtlIntfActive = 0xf4;
constexpr uint32_t kPipeMore[9] = {0x08, 0x0c, 0x10, 0x18, 0x34, 0x38, 0x44, 0x48, 0x70};
constexpr uint32_t kCtlMore[7] = {0x14, 0x1c, 0xfc, 0x110, 0x12c, 0x130, 0x134};
constexpr uint32_t kTearCheck = 0x284, kAutorefresh = 0x2b4;
unsigned gLevel;
// dpu-autorefresh=N (zeus): the boot loader leaves interface 1's autorefresh on with a frame count of 60 (INTF_TEAR_AUTOREFRESH_CONFIG
// 0x8000003c), so the command-mode panel gets the framebuffer once per 60 tear pulses: 1 Hz measured (2026-11-19) while the render server
// swaps at 60 Hz. N (1..255) replaces the count, only on an interface whose autorefresh is already enabled. native_dpu_autorefresh:
// [0] interface 1 before, [1] after, [2] interface 2 before, [3] after, [4] frames counted in one second after the change.
unsigned gAutorefresh;
}  // namespace
extern "C" {volatile uint32_t native_dpu_autorefresh[5];}
// The '#panel' row (BootLog.c): the rate the panel runs at, the way that set it, the error, 60 Hz restored, frames and tear signals a second
// after the switch (x1000); then the later checks: how many, the last and the lowest frames a second (x1000).
extern "C" {volatile uint32_t native_zeus_panel[9];}
extern "C" unsigned native_legacy_refresh_hz(void);
namespace {

// The frame period in microseconds on an interface's line counter: the shortest time between two wraps seen within 100 ms. A wrap is a count
// that fell below half the one before it; one missed while the thread was off the CPU only makes an interval longer, so the shortest
// is the period. 0 when the counter does not move.
uint32_t framePeriodUs(volatile uint32_t *mdp, uint32_t intf) {
    const uint64_t began = mach_absolute_time();
    uint64_t lastWrap = 0;
    uint32_t best = 0, previous = mdp[(intf + kLineCount) / 4];
    for (;;) {
        const uint32_t line = mdp[(intf + kLineCount) / 4];
        const uint64_t now = mach_absolute_time();
        uint64_t ns = 0;
        absolutetime_to_nanoseconds(now - began, &ns);
        if (ns > 100000000ull) break;
        if (line < previous / 2) {
            if (lastWrap) {
                uint64_t gap = 0;
                absolutetime_to_nanoseconds(now - lastWrap, &gap);
                const uint32_t us = uint32_t(gap / 1000);
                if (us && (!best || us < best)) best = us;
            }
            lastWrap = now;
        }
        previous = line;
        IODelay(10);
    }
    return best;
}

// panel-hz=120 (zeus): puts the panel at 120 Hz with its own device-tree sequence (ZeusPanelRate.h). Off, or if any check fails, the panel
// stays at the boot loader's 60 Hz. native_zeus_panel: the zeus_panel::Result words.
uint32_t dsiRead(void *c, uint32_t at) {const uint32_t v = static_cast<volatile uint32_t **>(c)[0][at / 4]; __asm__ volatile("dmb oshld" ::: "memory"); return v;}
void dsiWrite(void *c, uint32_t at, uint32_t v) {static_cast<volatile uint32_t **>(c)[0][at / 4] = v; __asm__ volatile("dsb oshst" ::: "memory");}
uint32_t intfRead(void *c, uint32_t at) {const uint32_t v = static_cast<volatile uint32_t **>(c)[1][at / 4]; __asm__ volatile("dmb oshld" ::: "memory"); return v;}
void intfWrite(void *c, uint32_t at, uint32_t v) {static_cast<volatile uint32_t **>(c)[1][at / 4] = v; __asm__ volatile("dsb oshst" ::: "memory");}
// GPIO 86, the panel's tear signal (device tree: qcom,platform-te-gpio, function mdp_vsync): bit 0 of its input register is the pin's level.
constexpr uint64_t kTearGpio = 0xf100000 + 0x1000 * 86;
bool tearPin(void *c) {const uint32_t v = static_cast<volatile uint32_t **>(c)[2][1]; __asm__ volatile("dmb oshld" ::: "memory"); return v & 1;}
void delayUs(void *, unsigned us) {IODelay(us);}
void sleepMs(void *, unsigned ms) {IOSleep(ms);}
uint64_t nowNs(void *) {uint64_t ns = 0; absolutetime_to_nanoseconds(mach_absolute_time(), &ns); return ns;}

zeus_panel::Result gPanel;
// us:TB per change, T the tear pin and B the link busy.
void logTrace(const char *name, const zeus_panel::Trace &t) {
    char line[24 * 10 + 8];
    int at = 0;
    line[0] = 0;
    for (uint32_t i = 0; i < t.count && i < zeus_panel::kEvents; ++i)
        at += snprintf(line + at, sizeof line - at, " %u:%u%u", t.at[i] >> 2, t.at[i] >> 1 & 1, t.at[i] & 1);
    if (t.count) IOLog("zeus-panel: trace %s:%s\n", name, line);
}
unsigned setUpPanel() {
    unsigned hz = 60, wanted = 0;
    IODeviceMemory *mdpMemory = IODeviceMemory::withRange(kMdp, kMdpBytes), *dsiMemory = IODeviceMemory::withRange(0xae94000, 0x400),
                   *pinMemory = IODeviceMemory::withRange(kTearGpio, 0x1000);
    IOMemoryMap *mdpMap = mdpMemory ? mdpMemory->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
    IOMemoryMap *dsiMap = dsiMemory ? dsiMemory->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
    if (mdpMemory) mdpMemory->release();
    IOMemoryMap *pinMap = pinMemory ? pinMemory->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
    if (dsiMemory) dsiMemory->release();
    if (pinMemory) pinMemory->release();
    if (mdpMap) {
        volatile uint32_t *m = reinterpret_cast<volatile uint32_t *>(mdpMap->getVirtualAddress());
        for (unsigned i = 0; i < 2; ++i) {
            volatile uint32_t *reg = &m[(kIntf[i] + kAutorefresh) / 4];
            const uint32_t before = *reg;
            native_dpu_autorefresh[2 * i] = before;
            if (before & 0x80000000u) {*reg = 0x80000000u | gAutorefresh; __asm__ volatile("dsb sy" ::: "memory");}
            native_dpu_autorefresh[2 * i + 1] = *reg;
        }
        if (PE_parse_boot_argn("panel-hz", &wanted, sizeof wanted) && wanted && dsiMap && pinMap) {
            volatile uint32_t *blocks[3] = {reinterpret_cast<volatile uint32_t *>(dsiMap->getVirtualAddress()), m + kIntf[0] / 4,
                                            reinterpret_cast<volatile uint32_t *>(pinMap->getVirtualAddress())};
            const zeus_panel::Io io = {blocks, dsiRead, dsiWrite, intfRead, intfWrite, tearPin, delayUs, sleepMs, nowNs};
            const uint64_t began = nowNs(nullptr);
            hz = zeus_panel::Switch(io, gPanel).run(wanted);
            const zeus_panel::Result &p = gPanel;
            IOLog("zeus-panel: asked %u Hz, runs at %u Hz (way %u, error %u, restored %u, %llu ms); mHz: frames %u -> %u, tear pin %u -> %u\n",
                  wanted, hz, p.way, p.error, p.restored, (unsigned long long)((nowNs(nullptr) - began) / 1000000), p.frameBefore, p.frameAfter,
                  p.tearBefore, p.tearAfter);
            for (unsigned n = 0; n < zeus_panel::kWays; ++n)
                if (const zeus_panel::Way &w = p.ways[n]; w.sent || w.error)
                    IOLog("zeus-panel: way %u: sent %u error %u; mHz: tear pin %u, frames on the link %u\n", n + 1, w.sent, w.error, w.tearMilliHz, w.frameMilliHz);
            logTrace("60 Hz", p.slow);
            logTrace("after the switch", p.fast);
            IOLog("zeus-panel: the interface's frame counter says %u -> %u mHz\n", p.counterBefore, p.counterAfter);
            IOLog("zeus-panel: link busy %u us a frame, tear pulse %u us, refresh %#x; dsi status %#x interrupt %#x ack %#x dma %#x trigger %#x\n",
                  p.busyUs, p.pulseUs, p.autorefresh, p.dsiStatus, p.dsiInterrupt, p.dsiAck, p.dsiDma, p.dsiTrigger);
            native_zeus_panel[0] = hz; native_zeus_panel[1] = p.way; native_zeus_panel[2] = p.error; native_zeus_panel[3] = p.restored;
            native_zeus_panel[4] = p.frameAfter; native_zeus_panel[5] = p.tearAfter;
            const uint32_t *t = p.tear;
            IOLog("zeus-panel: tear 280: %x %x %x %x | 290: %x %x %x %x | 2a0: %x %x %x %x | 2b0: %x %x %x\n", t[0], t[1], t[2], t[3], t[4], t[5],
                  t[6], t[7], t[8], t[9], t[10], t[11], t[12], t[13], t[14]);
        }
    }
    OSSafeReleaseNULL(mdpMap);
    OSSafeReleaseNULL(dsiMap);
    OSSafeReleaseNULL(pinMap);
    return hz;
}
unsigned gPanelState, gPanelHz;   // state: 0 not asked, 1 being set up, 2 known
}  // namespace

// The display driver's rate (GopFramebuffer declares it weak: "a platform may answer otherwise"): what the panel really runs at, so iOS
// never paces frames for a rate the panel did not take. The first caller sets the panel up; the driver asks while it starts, before its
// first frame. Without panel-hz the answer is the boot argument vsync, as before.
extern "C" unsigned native_legacy_refresh_hz(void) {
    if (__atomic_load_n(&gPanelState, __ATOMIC_ACQUIRE) == 2) return gPanelHz;
    unsigned vsync = 120, panel = 0;
    PE_parse_boot_argn("vsync", &vsync, sizeof vsync);
    PE_parse_boot_argn("panel-hz", &panel, sizeof panel);
    if (!gAutorefresh) return panel && vsync > 60 ? 60 : vsync;
    unsigned idle = 0;
    if (!__atomic_compare_exchange_n(&gPanelState, &idle, 1u, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        while (__atomic_load_n(&gPanelState, __ATOMIC_ACQUIRE) != 2) IOSleep(5);
        return gPanelHz;
    }
    const unsigned hz = setUpPanel();
    gPanelHz = panel ? hz : vsync;
    __atomic_store_n(&gPanelState, 2u, __ATOMIC_RELEASE);
    return gPanelHz;
}

namespace {
void dpuThread(void *, wait_result_t) {
    thread_set_thread_name(current_thread(), "dpu");
    if (gAutorefresh) {
        native_legacy_refresh_hz();
        IODeviceMemory *early = IODeviceMemory::withRange(kMdp, kMdpBytes);
        IOMemoryMap *emap = early ? early->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
        if (early) early->release();
        if (emap) {
            volatile uint32_t *m = reinterpret_cast<volatile uint32_t *>(emap->getVirtualAddress());
            const uint32_t f0 = m[(kIntf[0] + kFrameCount) / 4];
            IOSleep(1000);
            native_dpu_autorefresh[4] = m[(kIntf[0] + kFrameCount) / 4] - f0;
            IOLog("zeus-dpu: autorefresh i1 %#x -> %#x, i2 %#x -> %#x, interface 1 sent %u frames in 1 s\n", native_dpu_autorefresh[0],
                  native_dpu_autorefresh[1], native_dpu_autorefresh[2], native_dpu_autorefresh[3], native_dpu_autorefresh[4]);
            // Does the rate hold once iOS draws? Frames on the link in 50 ms, every 5 s for ten minutes: gpum97 sent every second
            // frame from minute 3 to 7 while iOS drew 20 frames/s and the GPU idled. To compare with the #zgpu rows (level, busy, swaps).
            IODeviceMemory *link = gPanelHz == 120 ? IODeviceMemory::withRange(0xae94000, 0x400) : nullptr;
            IOMemoryMap *lmap = link ? link->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
            OSSafeReleaseNULL(link);
            IODeviceMemory *tear = lmap ? IODeviceMemory::withRange(kTearGpio, 0x1000) : nullptr;
            IOMemoryMap *tmap = tear ? tear->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
            OSSafeReleaseNULL(tear);
            volatile uint32_t *tearIo = tmap ? reinterpret_cast<volatile uint32_t *>(tmap->getVirtualAddress()) : nullptr;
            for (unsigned i = 0; lmap && i < 120; ++i) {
                IOSleep(5000);
                volatile uint32_t *status = reinterpret_cast<volatile uint32_t *>(lmap->getVirtualAddress()) + zeus_panel::kDsiStatus / 4;
                uint64_t first = 0, last = 0;
                unsigned edges = 0, pulses = 0;   // pulses: is it the panel that slowed down, or the controller (gpum96: 60.6 at minute 5)?
                bool previous = true, tearBefore = true;
                for (const uint64_t limit = nowNs(nullptr) + 50000000ull; nowNs(nullptr) < limit; IODelay(5)) {
                    const bool busy = *status & zeus_panel::kMdpBusy;
                    if (busy && !previous) {last = nowNs(nullptr); if (!edges++) first = last;}
                    previous = busy;
                    const bool high = tearIo && (tearIo[1] & 1);
                    if (high && !tearBefore) ++pulses;
                    tearBefore = high;
                }
                const uint32_t rate = edges < 3 ? 0 : uint32_t(uint64_t(edges - 1) * 1000000000000ull / (last - first));
                native_zeus_panel[7] = rate;
                if (!i || rate < native_zeus_panel[8]) native_zeus_panel[8] = rate;
                native_zeus_panel[6] = i + 1;
                IOLog("zeus-panel: later %u: %u.%03u frames/s on the link, %u frames and %u panel signals in 50 ms, refresh %#x\n", i + 1, rate / 1000, rate % 1000,
                      edges, pulses, m[(kIntf[0] + zeus_panel::kAutorefresh) / 4]);
            }
            OSSafeReleaseNULL(tmap);
            OSSafeReleaseNULL(lmap);
            emap->release();
        }
        if (!gLevel) return;
    }
    // After the render server has taken the display (the first desktop frame comes at about two minutes).
    IOSleep(150000);
    IODeviceMemory *memory = IODeviceMemory::withRange(kMdp, kMdpBytes);
    IOMemoryMap *map = memory ? memory->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
    if (memory) memory->release();
    if (!map) {native_dpu_stats[0] = uint32_t(-1); return;}
    volatile uint32_t *mdp = reinterpret_cast<volatile uint32_t *>(map->getVirtualAddress());
    auto rd = [&](uint32_t offset) {return mdp[offset / 4];};
    native_dpu_stats[0] = 1;
    native_dpu_stats[1] = rd(0);
    for (unsigned i = 0; i < 2; ++i) {
        const uint32_t b = kIntf[i];
        volatile uint32_t *s = &native_dpu_stats[2 + 8 * i];
        s[0] = rd(b + kTimingEnable); s[1] = rd(b + kConfig); s[2] = rd(b + kCountEnable); s[3] = rd(b + kFrameCount);
        s[5] = rd(b + kLineCount); s[6] = rd(b + kVsyncPeriod); s[7] = rd(b + kStatus);
    }
    native_dpu_stats[0] = 2;
    const uint64_t began = mach_absolute_time();
    IOSleep(1000);
    uint64_t elapsed = 0;
    for (unsigned i = 0; i < 2; ++i) native_dpu_stats[2 + 8 * i + 4] = rd(kIntf[i] + kFrameCount);
    absolutetime_to_nanoseconds(mach_absolute_time() - began, &elapsed);
    native_dpu_stats[18] = uint32_t(elapsed / 1000);
    native_dpu_stats[19] = framePeriodUs(mdp, kIntf[0]);
    for (unsigned i = 0; i < 2; ++i) native_dpu_more[37 + i] = rd(kIntf[i] + kHsyncControl);
    {
        // One line for the system log, which keeps it without the display log group: the rate by both measurements, in thousandths of a hertz.
        const uint32_t frames = native_dpu_stats[6] - native_dpu_stats[5], us = native_dpu_stats[18], period = native_dpu_stats[19];
        const uint32_t counted = us ? uint32_t(uint64_t(frames) * 1000000000ull / us) : 0, timed = period ? 1000000000u / period : 0;
        IOLog("sheng-dpu: interface 1 counted %u frames in %u us (%u.%03u Hz), frame period %u us (%u.%03u Hz), hsync %#x vsync period %u, "
              "timing %u counters %u\n", frames, us, counted / 1000, counted % 1000, period, timed / 1000, timed % 1000, native_dpu_more[37],
              native_dpu_stats[8], native_dpu_stats[2], native_dpu_stats[4]);
    }
    for (unsigned p = 0; p < kPipeCount; ++p) {
        native_dpu_pipes[4 * p] = rd(kPipes[p] + kSrcSize); native_dpu_pipes[4 * p + 1] = rd(kPipes[p] + kSrc0);
        native_dpu_pipes[4 * p + 2] = rd(kPipes[p] + kStride0); native_dpu_pipes[4 * p + 3] = rd(kPipes[p] + kFormat);
    }
    PE_Video video = {};
    if (!PE_current_console(&video)) {native_dpu_pipes[40] = uint32_t(video.v_baseAddr); native_dpu_pipes[41] = uint32_t(uint64_t(video.v_baseAddr) >> 32);}
    for (unsigned c = 0; c < 4; ++c) {
        const uint32_t b = kCtl + c * kCtlStride;
        native_dpu_pipes[42 + 3 * c] = rd(b + kCtlLayer0); native_dpu_pipes[43 + 3 * c] = rd(b + kCtlFlush);
        native_dpu_pipes[44 + 3 * c] = rd(b + kCtlIntfActive);
    }
    if (gLevel >= 2) {
        for (unsigned k = 0; k < 2; ++k)
            for (unsigned f = 0; f < 9; ++f) native_dpu_more[10 * k + f] = rd(kPipes[k] + kPipeMore[f]);
        for (unsigned f = 0; f < 7; ++f) native_dpu_more[20 + f] = rd(kCtl + kCtlMore[f]);
        for (unsigned i = 0; i < 2; ++i) {
            native_dpu_more[27 + 2 * i] = rd(kIntf[i] + kTearCheck); native_dpu_more[28 + 2 * i] = rd(kIntf[i] + kAutorefresh);
        }
    }
    if (gLevel >= 3) {
        native_dpu_more[35] = rd(kIntf[0] + kFrameCount);
        native_dpu_more[31] = rd(kCtl + kCtlFlush);
        for (unsigned k = 0; k < 2; ++k) mdp[(kPipes[k] + kSrc0) / 4] = rd(kPipes[k] + kSrc0);
        __asm__ volatile("dsb sy" ::: "memory");
        mdp[(kCtl + kCtlFlush) / 4] = 0x3;
        __asm__ volatile("dsb sy" ::: "memory");
        const uint64_t start = mach_absolute_time();
        native_dpu_more[32] = rd(kCtl + kCtlFlush);
        uint32_t waited = 0xffffffffU;
        for (unsigned spin = 0; spin < 2000; ++spin) {
            if (!(rd(kCtl + kCtlFlush) & 0x3)) {
                uint64_t ns = 0;
                absolutetime_to_nanoseconds(mach_absolute_time() - start, &ns);
                waited = uint32_t(ns / 1000);
                break;
            }
            IODelay(50);
        }
        native_dpu_more[33] = waited;
        native_dpu_more[34] = rd(kCtl + kCtlFlush);
        native_dpu_more[36] = rd(kIntf[0] + kFrameCount);
    }
    native_dpu_stats[0] = 3;
    map->release();
}
}  // namespace

extern "C" void sheng_dpu_probe(void) {
    unsigned enabled = 0, autorefresh = 0;
    if (!PE_parse_boot_argn("dpu", &enabled, sizeof enabled) || enabled > 3) enabled = 0;
    if (!PE_parse_boot_argn("dpu-autorefresh", &autorefresh, sizeof autorefresh) || autorefresh > 255) autorefresh = 0;
    if ((!enabled && !autorefresh) || native_dpu_stats[0]) return;
    gLevel = enabled;
    gAutorefresh = autorefresh;
    thread_t thread = nullptr;
    if (kernel_thread_start(dpuThread, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
    else native_dpu_stats[0] = uint32_t(-7);
}
