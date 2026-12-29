// SPDX-License-Identifier: BSD-2-Clause-Patent
// zeus (Xiaomi 12 Pro) touch bring-up, stage by stage (docs/TOUCH-PLAN.md). Boot argument sheng-touch=<n>, as aston's TouchProbe:
//   1  read only: the GCC votes and clock branch of QUP0 SE4 (the touch SPI), the TLMM state of GPIO 16-21 (SPI lines, reset,
//      interrupt) and PM8350C LDO2 (the touch vdd, 1.8 V) through the SPMI observer channel. Nothing is written to any device.
// The STM FTS controller sits on spi@990000 (QUP0 SE4, wrapper 0x9c0000); vdd is pm8350c_l2 (RPMh), avdd pm8008j_l3 on the PM8008
// at I2C 0xd over QUP0 SE5. TWRP on zeus runs both rails (pm8008j_l3 3.304 V, pm8350c_l2 1.8 V). GCC offsets: Linux gcc-waipio.c
// as zhouzhoublm/hakios-unicorn drivers/input/hakios.stfts.c (same SoC family, same SE and pins) quotes them. The GENI engine's own
// registers are not read in stage 1: its bus clocks may be gated, and an unclocked read can stall the interconnect.
//   2  stage 1, then: vote the clocks of QUP0 SE4 and SE5 (lowest DFS preset of at least 4 MHz, root enable), mux GPIO 16-19 to qup4
//      (6 mA, no pull) and GPIO 206-207 to qup5 (2 mA, pull-up), and once a branch reads on, read that engine's identity
//      (GENI_FW_REVISION_RO protocol: 1 SPI, 3 I2C; GENI_IF_DISABLE_RO; FIFO depth). Reset (GPIO 20) and the interrupt (21) are left
//      alone, so the controller stays in reset. Offsets: Linux gcc-sm8450.c (SE4 0x274dc/0x274e4 bit 14, SE5 0x27610/0x27618 bit 15)
//      and pinctrl-sm8450.c (qup4 and qup5 are function 1 on these pins).
//   3  stage 2, then piece 3a: RPMh requests for the touch vdd (ldoc2, 1800 mV, high-power mode) and for bobc1 at 3600 mV, the
//      input of pm8008j_l3 (3304 mV plus its 224 mV dropout). Piece 3b: GPIO 7 high (the PM8008's enable line), SE5 as a GENI
//      I2C master (FIFO, 100 kHz), then PM8008 registers read only: REVID at 0xc, MISC_CHIP_ENABLE (0x950), L3's STATUS1, EN_CTL
//      and VSET at 0xd. Piece 3c: pm8008j_l3 to 3304 mV and on (EN_CTL bit 7), wait for VREG_READY. Piece 3d: SPI mode 0
//      bit-banged on GPIO 16-19, reset (GPIO 20) low 10 ms then high, wait for 'controller ready' (event 0x03; else four-wire SPI
//      and retry, up to 3 times), then the chip ID (0x20000000, 36 40 expected) and firmware bytes (0x20000004).
//   4  stage 3, then piece 4a once the controller answered: sensing on (0xa0 00 01) and a kernel thread that drains the event
//      FIFO while the interrupt line (GPIO 21) is low, every 8 ms; contacts are counted into the '#touch s4' row only.
//      Before sensing goes on, THP (touch host processing, raw frames for Xiaomi's HAL) is switched off as Xiaomi's
//      fts_enable_thp_onoff(0) does: A0 00 00, C0 21 01, A0 00 01.
#include <IOKit/IOLib.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <mach/mach_time.h>
#include <pexpert/pexpert.h>
#include <string.h>
#include "BootResetCore.h"

extern "C" vm_offset_t ml_io_map_unmappable(vm_offset_t phys_addr, vm_size_t size, uint32_t flags);
extern "C" void ml_io_unmap(vm_offset_t addr, vm_size_t sz);

extern "C" {
// Rows for the boot log ('#touch' lines, BootLog.c), filled once by the stage that ran.
char zeus_touch_rows[12][200];
volatile uint32_t zeus_touch_stage = 0;
// The contact set NativeHidInput (ShengHidInput) reads: seq is odd while being written, then xs/ys in the touch core's own units
// (0..30480 long, 0..20320 short) for up to 12 fingers. 4c fills these from the FTS; zeroed here so the HID device has no fingers.
volatile uint32_t native_touch_seq = 0, native_touch_count = 0, native_touch_hid_reports = 0;
volatile int native_touch_xs[12] = {0}, native_touch_ys[12] = {0}, native_touch_ids[12] = {0};
// NativeHidInput registers a sink here (an arm64e static link needs these defined, not just weak-imported); the FTS report loop
// calls it after each contact update (4c). The buttons sink lives in ZeusButtonProbe.cpp.
static void (*gTouchSink)(void *) = nullptr;
static void *gTouchSinkContext = nullptr;
void native_touch_set_sink(void (*fn)(void *), void *context) { gTouchSink = fn; gTouchSinkContext = context; }
}

extern "C" int armcpu_spi_share(uint32_t, void (*)(void *), void *);
extern "C" int armcpu_spi_mask(uint32_t, bool);
extern "C" volatile uint32_t native_legacy_panel_off;                  // GopFramebuffer
extern "C" int zeus_touch_irq; int zeus_touch_irq = 1;                 // kern.zeus_touch_irq (ZeusUsbEth.c); on since gpum111, the owner tested it on gpum110

namespace {
enum : uint64_t {
  GccBase = 0x100000, GccQup = GccBase + 0x27000, GccVotePage = GccBase + 0x62000,
  TlmmBase = 0x0f100000, TlmmStride = 0x1000,
  SpmiCore = 0xc400000, SpmiCoreSize = 0x3000, SpmiObsrvr = 0xc440000, SpmiCnfg = 0xc42d000, SpmiCnfgSize = 0x4000,
};
enum : uint32_t {
  VoteOffset = 0x008,                         // GCC + 0x62008: the application processor's branch votes
  QupMAhb = 0x004, QupSAhb = 0x008,           // GCC + 0x27004 / 0x27008 (CBCR; bit 31 = off)
  Se4Cbcr = 0x4dc, Se4Cmd = 0x4e4, Se4Cfg = 0x4e8, Se4Dfsr = 0x4f8, Se4PerfCfg = 0x500,
  Ldo2Ppid = 0x241,                           // PM8350C (SID 2), LDO2 = peripheral 0x41
};

volatile uint32_t *map(uint64_t phys, uint64_t size) {
  return reinterpret_cast<volatile uint32_t *>(ml_io_map_unmappable(static_cast<vm_offset_t>(phys), static_cast<vm_size_t>(size), 7));
}
void unmap(volatile uint32_t *va, uint64_t size) {
  if (va) ml_io_unmap(reinterpret_cast<vm_offset_t>(va), static_cast<vm_size_t>(size));
}

// The APID that serves PPID for this EE (as br_find does for the SDAM), or -1.
int findApid(const br_arbiter &a, uint32_t ppid, int *owner) {
  const uint32_t apids = a.core[BR_FEATURES / 4] & BR_FEATURES_APIDS_MASK;
  int found = -1;
  for (uint32_t i = 0; i < apids && i < 1024; ++i) {
    const uint32_t m = a.core[(BR_APID_MAP + 4 * i) / 4];
    if (!m || ((m >> 8) & 0xfff) != ppid) continue;
    const int o = static_cast<int>(a.cnfg[(BR_CNFG_OWNER + 4 * i) / 4] & 7u);
    if (found < 0 || o == a.ee) {found = static_cast<int>(i); *owner = o;}
  }
  return found;
}

void stage1(void) {
  // Clocks.
  volatile uint32_t *qup = map(GccQup, 0x1000), *vote = map(GccVotePage, 0x1000);
  if (qup && vote) {
    const uint32_t v = vote[VoteOffset / 4];
    char dfs[96] = "";
    unsigned k = 0;
    for (unsigned l = 0; l < 8 && k < sizeof dfs - 12; ++l) k += snprintf(dfs + k, sizeof dfs - k, " %x", qup[(Se4PerfCfg + 4 * l) / 4]);
    snprintf(zeus_touch_rows[0], sizeof zeus_touch_rows[0],
             "#touch s1 gcc vote %08x (qup0 m_ahb %u s_ahb %u core %u core2x %u se4 %u) cbcr m_ahb %08x s_ahb %08x se4 %08x",
             v, v >> 6 & 1, v >> 7 & 1, v >> 8 & 1, v >> 9 & 1, v >> 14 & 1, qup[QupMAhb / 4], qup[QupSAhb / 4], qup[Se4Cbcr / 4]);
    snprintf(zeus_touch_rows[1], sizeof zeus_touch_rows[1], "#touch s1 se4 cmd %08x cfg %08x dfsr %08x perf%s",
             qup[Se4Cmd / 4], qup[Se4Cfg / 4], qup[Se4Dfsr / 4], dfs);
  } else {
    snprintf(zeus_touch_rows[0], sizeof zeus_touch_rows[0], "#touch s1 gcc not mapped");
  }
  unmap(qup, 0x1000);
  unmap(vote, 0x1000);

  // Pins: CFG ([1:0] pull, [5:2] function, [8:6] drive, [9] output enable) and IO (bit 0 in, bit 1 out) of GPIO 16..21.
  char pins[200] = "#touch s1 tlmm";
  unsigned k = (unsigned)strlen(pins);
  for (unsigned pin = 16; pin <= 21 && k < sizeof pins - 32; ++pin) {
    volatile uint32_t *p = map(TlmmBase + TlmmStride * pin, 0x1000);
    if (!p) {k += snprintf(pins + k, sizeof pins - k, " %u:?", pin); continue;}
    const uint32_t cfg = p[0], io = p[1];
    k += snprintf(pins + k, sizeof pins - k, " %u:f%u/p%u/oe%u/in%u/out%u", pin, cfg >> 2 & 0xf, cfg & 3, cfg >> 9 & 1, io & 1, io >> 1 & 1);
    unmap(p, 0x1000);
  }
  strlcpy(zeus_touch_rows[2], pins, sizeof zeus_touch_rows[2]);

  // PM8350C LDO2 through this EE's observer channel: STATUS1 (bit 7 VREG_READY), VSET_LB/UB (mV), MODE_CTL, EN_CTL (bit 7 enable).
  br_arbiter a = {};
  a.ee = 0;
  a.core = map(SpmiCore, SpmiCoreSize);
  a.cnfg = map(SpmiCnfg, SpmiCnfgSize);
  int owner = -1, apid = -1;
  volatile uint32_t *obs = nullptr;
  uint64_t obsSize = 0;
  if (a.core && a.cnfg) apid = findApid(a, Ldo2Ppid, &owner);
  if (apid >= 0) {
    obsSize = ((uint64_t)BR_OBS_APID_STRIDE * ((uint64_t)apid + 1) + 0xfff) & ~0xfffull;
    obs = map(SpmiObsrvr, obsSize);
  }
  if (obs) {
    uint8_t st = 0xff, lb = 0xff, ub = 0xff, mode = 0xff, en = 0xff;
    const int rc = br_read8(obs, &a, apid, 0x08, &st) | br_read8(obs, &a, apid, 0x40, &lb) << 4 | br_read8(obs, &a, apid, 0x41, &ub) << 8 |
                   br_read8(obs, &a, apid, 0x45, &mode) << 12 | br_read8(obs, &a, apid, 0x46, &en) << 16;
    snprintf(zeus_touch_rows[3], sizeof zeus_touch_rows[3],
             "#touch s1 pm8350c_l2 apid %d owner %d rc %x status1 %02x (ready %u) vset %u mV mode %02x en_ctl %02x (en %u)", apid, owner, rc,
             st, st >> 7 & 1, (unsigned)lb | (unsigned)ub << 8, mode, en, en >> 7 & 1);
  } else {
    snprintf(zeus_touch_rows[3], sizeof zeus_touch_rows[3], "#touch s1 pm8350c_l2 not reachable (core %d cnfg %d apid %d)", a.core != nullptr,
             a.cnfg != nullptr, apid);
  }
  unmap(obs, obsSize);
  unmap(a.core, SpmiCoreSize);
  unmap(a.cnfg, SpmiCnfgSize);
  for (unsigned i = 0; i < 4; ++i) IOLog("%s\n", zeus_touch_rows[i]);
}

// XO 19.2 MHz, GPLL0 600 MHz, GPLL0 even 300 MHz (gcc_parent_map_0); CFG [4:0] 2*div-1, [10:8] source, [13:12] mode.
uint32_t rcgRate(uint32_t cfg, uint32_t m, uint32_t notNMinusM) {
  static const uint32_t parent[8] = {19200000, 600000000, 0, 0, 0, 0, 300000000, 0};
  uint64_t hz = parent[cfg >> 8 & 7];
  const uint32_t div = cfg & 0x1f;
  if (div) hz = hz * 2 / (div + 1);
  if (cfg >> 12 & 3) {
    const uint32_t n = (~notNMinusM & 0xffff) + (m & 0xffff);
    if (n) hz = hz * (m & 0xffff) / n;
  }
  return static_cast<uint32_t>(hz);
}

// One engine: vote its branch, pick a DFS preset, enable the root, wait for the branch. Fills row; returns true when it reads on.
bool engineClock(volatile uint32_t *qup, volatile uint32_t *vote, uint32_t cbcr, uint32_t cmd, uint32_t bit, const char *name, char *row,
                 unsigned cap, uint32_t *hzOut) {
  const uint32_t dfsr = cmd + 0x14, perfCfg = cmd + 0x1c, perfM = cmd + 0x5c, perfN = cmd + 0x9c;
  uint32_t hz = 0, level = 0;
  if (qup[dfsr / 4] & 1) {
    for (uint32_t l = 0; l < 8; ++l) {
      const uint32_t r = rcgRate(qup[(perfCfg + 4 * l) / 4], qup[(perfM + 4 * l) / 4], qup[(perfN + 4 * l) / 4]);
      if (r >= 4000000 && (hz == 0 || r < hz)) {hz = r; level = l;}
    }
  }
  vote[VoteOffset / 4] = vote[VoteOffset / 4] | (1u << bit);
  qup[cmd / 4] = qup[cmd / 4] | 2;            // CMD_RCGR.ROOT_EN
  bool on = false;
  for (unsigned i = 0; i < 1000 && !on; ++i) {
    on = !(qup[cbcr / 4] & 0x80000000u);
    if (!on) IODelay(10);
  }
  snprintf(row, cap, "%s clock %s cbcr %08x root %08x dfs %u preset %u = %u Hz", name, on ? "on" : "OFF", qup[cbcr / 4], qup[cmd / 4],
           qup[dfsr / 4] & 1, level, hz);
  *hzOut = hz;
  return on;
}

// The config word for a pin: pull [1:0], function [5:2], drive [8:6], output enable [9]. eGPIO-capable pins (bit 11 present,
// e.g. GPIO 206/207 on SM8450) are claimed for this TLMM with bit 12, as msm_pinmux_set_mux() does for every non-egpio function;
// without it the pin belongs to the other TLMM and the engine never reaches the bus.
uint32_t pinConfig(uint32_t current, unsigned function, unsigned pull, unsigned ma, bool output) {
  uint32_t value = pull | function << 2 | (ma / 2 - 1) << 6 | (output ? 1u << 9 : 0);
  if (current & (1u << 11)) value |= (1u << 11) | (1u << 12);
  return value;
}

void muxPin(unsigned pin, unsigned function, unsigned pull, unsigned ma) {
  volatile uint32_t *p = map(TlmmBase + TlmmStride * pin, 0x1000);
  if (!p) return;
  p[0] = pinConfig(p[0], function, pull, ma, false);   // input direction; the engine drives its own lines
  unmap(p, 0x1000);
}

// A plain GPIO output (function 0, no pull, 2 mA): the level is set first, so the pin never drives the wrong one.
void gpioOutputSimple(unsigned pin, bool high) {
  volatile uint32_t *p = map(TlmmBase + TlmmStride * pin, 0x1000);
  if (!p) return;
  p[1] = high ? 2 : 0;
  p[0] = pinConfig(p[0], 0, 0, 2, true);
  unmap(p, 0x1000);
}

// GENI identity of the engine at phys (read only after its clock is on).
void engineIdentity(uint64_t phys, char *row, unsigned cap, const char *name) {
  volatile uint32_t *se = map(phys, 0x4000);
  if (!se) {snprintf(row, cap, "%s not mapped", name); return;}
  const uint32_t fw = se[0x068 / 4], ifd = se[0x064 / 4], hw0 = se[0xe24 / 4], st = se[0x040 / 4], dma = se[0x258 / 4];
  snprintf(row, cap, "%s fw %08x (protocol %u) if_disable %u fifo %u words hw0 %08x status %08x dma_mode %u", name, fw, fw >> 8 & 0xff, ifd & 1,
           hw0 >> 16 & 0x3f, hw0, st, dma & 1);
  unmap(se, 0x4000);
}

void stage2(void) {
  volatile uint32_t *qup = map(GccQup, 0x1000), *vote = map(GccVotePage, 0x1000);
  if (!qup || !vote) {
    snprintf(zeus_touch_rows[4], sizeof zeus_touch_rows[4], "#touch s2 gcc not mapped");
    unmap(qup, 0x1000);
    unmap(vote, 0x1000);
    return;
  }
  char a[100], b[100], c[110], d[110];
  uint32_t hz4 = 0, hz5 = 0;
  const bool on4 = engineClock(qup, vote, Se4Cbcr, 0x4e4, 14, "se4", a, sizeof a, &hz4);
  const bool on5 = engineClock(qup, vote, 0x610, 0x618, 15, "se5", b, sizeof b, &hz5);
  unmap(qup, 0x1000);
  unmap(vote, 0x1000);
  for (unsigned pin = 16; pin <= 19; ++pin) muxPin(pin, 1, 0, 6);
  muxPin(206, 1, 3, 2);
  muxPin(207, 1, 3, 2);
  if (on4) engineIdentity(0x990000, c, sizeof c, "se4"); else snprintf(c, sizeof c, "se4 identity skipped (clock off)");
  if (on5) engineIdentity(0x994000, d, sizeof d, "se5"); else snprintf(d, sizeof d, "se5 identity skipped (clock off)");
  snprintf(zeus_touch_rows[4], sizeof zeus_touch_rows[4], "#touch s2 %s | %s", a, b);
  snprintf(zeus_touch_rows[5], sizeof zeus_touch_rows[5], "#touch s2 %s | %s", c, d);
  IOLog("%s\n%s\n", zeus_touch_rows[4], zeus_touch_rows[5]);
}

// ---- stage 3a: RPMh requests for the touch supplies -------------------------------------------------------------------------
// The command DB (0x80860000, aop_cmd_db_region) names each RPMh resource; the apps RSC's DRV2 (0x17a20000) sends requests
// through command slot set 0 at +0xd00 (qcom,tcs-offset; an active set per qcom,tcs-config). Sequence as hakios-unicorn stfts.c.
enum : uint64_t {CmdDbPhys = 0x80860000, CmdDbSize = 0x20000, RscDrv2 = 0x17a20000, RscSize = 0x10000};
enum : uint32_t {
  TcsBase = 0xd00, TcsIrqEnable = 0x00, TcsIrqStatus = 0x04, TcsIrqClear = 0x08, TcsWaitForCompletion = 0x10, TcsControl = 0x14,
  TcsStatus = 0x18, TcsCmdEnable = 0x1c, TcsCtlEnable = 1u << 16, TcsCtlTrigger = 1u << 24, MsgIdWrite = 0x10008, MsgIdResponse = 0x100,
};

volatile uint8_t *gCmdDb;
volatile uint32_t *gRsc;

uint32_t dbRead(uint32_t at, unsigned bytes) {
  uint32_t value = 0;
  for (unsigned i = 0; i < bytes; ++i) value |= static_cast<uint32_t>(gCmdDb[at + i]) << (8 * i);
  return value;
}

// The RPMh address of the named resource, or 0.
uint32_t rpmhAddress(const char *name) {
  if (!gCmdDb || dbRead(4, 4) != 0x0c0330dbu) return 0;
  char id[8] = {0};
  strlcpy(id, name, sizeof id);
  const uint32_t data = 8 + 16 * 8 + 8;   // version, magic, eight 16-byte slave headers, checksum, reserved
  for (unsigned sl = 0; sl < 8; ++sl) {
    const uint32_t at = 8 + 16 * sl;
    const uint32_t slaveId = dbRead(at, 2), headerOffset = dbRead(at + 2, 2), count = dbRead(at + 6, 2);
    if (!slaveId || headerOffset >= CmdDbSize - 0x1000 || count > 512) continue;
    for (uint32_t i = 0; i < count; ++i) {
      const uint32_t entry = data + headerOffset + 24 * i;   // id[8], priority[2], address, length, offset
      bool same = true;
      for (unsigned c = 0; c < 8 && same; ++c) same = gCmdDb[entry + c] == static_cast<uint8_t>(id[c]);
      if (same) return dbRead(entry + 16, 4);
    }
  }
  return 0;
}

uint32_t tcs(uint32_t reg) {return gRsc[(TcsBase + reg) / 4];}
void tcsWrite(uint32_t reg, uint32_t value) {gRsc[(TcsBase + reg) / 4] = value;}

// Up to three register writes through slot set 0; true once RPMh reports them done.
bool rpmhWrite(const uint32_t *address, const uint32_t *data, unsigned count) {
  for (unsigned i = 0; tcs(TcsStatus) == 0; ++i) {
    if (i > 2000) return false;
    IODelay(100);
  }
  const uint32_t irqEnable = tcs(TcsIrqEnable);
  tcsWrite(TcsControl, tcs(TcsControl) & ~TcsCtlTrigger);
  tcsWrite(TcsControl, tcs(TcsControl) & ~TcsCtlEnable);
  tcsWrite(TcsIrqClear, 1);
  for (unsigned i = 0; i < count; ++i) {
    tcsWrite(0x30 + 20 * i, MsgIdWrite | MsgIdResponse);
    tcsWrite(0x34 + 20 * i, address[i]);
    tcsWrite(0x38 + 20 * i, data[i]);
  }
  tcsWrite(TcsWaitForCompletion, (1u << count) - 1);
  tcsWrite(TcsCmdEnable, (1u << count) - 1);
  tcsWrite(TcsIrqEnable, irqEnable | 1);
  tcsWrite(TcsControl, TcsCtlEnable);
  tcsWrite(TcsControl, TcsCtlEnable | TcsCtlTrigger);
  bool done = false;
  for (unsigned i = 0; i < 2000 && !done; ++i) {
    done = tcs(TcsIrqStatus) & 1;
    if (!done) IODelay(100);
  }
  tcsWrite(TcsControl, tcs(TcsControl) & ~TcsCtlTrigger);
  tcsWrite(TcsControl, tcs(TcsControl) & ~TcsCtlEnable);
  tcsWrite(TcsCmdEnable, 0);
  tcsWrite(TcsWaitForCompletion, 0);
  tcsWrite(TcsIrqClear, 1);
  tcsWrite(TcsIrqEnable, irqEnable);
  return done;
}

// A regulator (VRM: voltage at +0, enable at +4, mode at +8) on at mv; mode is written when nonzero.
const char *vregOn(const char *name, uint32_t mv, uint32_t mode, uint32_t *addressOut) {
  const uint32_t base = rpmhAddress(name);
  *addressOut = base;
  if (!base) return "not in the command DB";
  if ((base >> 16 & 0xf) != 4) return "not a regulator address";
  const uint32_t address[3] = {base, base + 4, base + 8}, data[3] = {mv, 1, mode};
  return rpmhWrite(address, data, mode ? 3 : 2) ? nullptr : "RPMh did not complete";
}

void stage3a(void) {
  gCmdDb = reinterpret_cast<volatile uint8_t *>(map(CmdDbPhys, CmdDbSize));
  gRsc = map(RscDrv2, RscSize);
  if (!gCmdDb || !gRsc) {
    snprintf(zeus_touch_rows[6], sizeof zeus_touch_rows[6], "#touch s3a cmd-db or RSC not mapped");
    return;
  }
  uint32_t ldo = 0, bob = 0;
  const char *ldoWhy = vregOn("ldoc2", 1800, 7, &ldo);   // 7 = LDO high-power mode
  const char *bobWhy = vregOn("bobc1", 3600, 0, &bob);
  snprintf(zeus_touch_rows[6], sizeof zeus_touch_rows[6], "#touch s3a cmd-db magic %08x | ldoc2 @%05x 1800 mV: %s | bobc1 @%05x 3600 mV: %s",
           dbRead(4, 4), ldo, ldoWhy ? ldoWhy : "done", bob, bobWhy ? bobWhy : "done");
  IOLog("%s\n", zeus_touch_rows[6]);
}

// ---- stage 3b: SE5 as a GENI I2C master (FIFO mode), PM8008 registers read only ---------------------------------------------
// Register offsets and command format: Linux i2c-qcom-geni.c and geni-se.h. 100 kHz from 19.2 MHz: divider 7, t_high 10,
// t_low 12, t_cycle 26. Bytes pack low byte first into FIFO words (geni_se_config_packing 8 bits, 4 per word, MSB first bits).
enum : uint32_t {
  GeniForceDefault = 0x020, GeniOutputCtrl = 0x024, GeniCgcCtrl = 0x028, GeniStatus = 0x040, GeniSerMClkCfg = 0x048, GeniClkSel = 0x07c,
  GeniByteGran = 0x254, GeniDmaModeEn = 0x258, GeniTxPack0 = 0x260, GeniTxPack1 = 0x264, I2cTxLen = 0x26c, I2cRxLen = 0x270,
  I2cSclCounters = 0x278, GeniRxPack0 = 0x284, GeniRxPack1 = 0x288, GeniMCmd0 = 0x600, GeniMCmdCtrl = 0x604, GeniMIrqStatus = 0x610,
  GeniMIrqEn = 0x614, GeniMIrqClear = 0x618, GeniSIrqClear = 0x648, GeniTxFifo = 0x700, GeniRxFifo = 0x780, GeniTxFifoStatus = 0x800,
  GeniRxFifoStatus = 0x804, GeniTxWatermark = 0x80c, GeniRxWatermark = 0x810, GeniRxRfrWatermark = 0x814, SeDmaTxIrqClr = 0xc44,
  SeDmaRxIrqClr = 0xd44, SeGsiEventEn = 0xe18, SeIrqEn = 0xe1c, SeDmaGeneralCfg = 0xe30,
  MCmdDone = 1u << 0, MCmdCancel = 1u << 4, I2cErrors = (1u << 1) | (1u << 2) | (1u << 3) | (1u << 10) | (1u << 12) | (1u << 13),
  I2cOpWrite = 1, I2cOpRead = 2, StopStretch = 1u << 2,
};

volatile uint32_t *gI2c;
uint32_t i2c(uint32_t reg) {return gI2c[reg / 4];}
void i2cWrite(uint32_t reg, uint32_t value) {gI2c[reg / 4] = value;}

void i2cInit(void) {
  i2cWrite(SeGsiEventEn, 0);
  i2cWrite(GeniMIrqClear, 0xffffffff);
  i2cWrite(GeniSIrqClear, 0xffffffff);
  i2cWrite(SeDmaTxIrqClr, 0xffffffff);
  i2cWrite(SeDmaRxIrqClr, 0xffffffff);
  i2cWrite(GeniCgcCtrl, i2c(GeniCgcCtrl) | 0x7f);
  i2cWrite(SeDmaGeneralCfg, i2c(SeDmaGeneralCfg) | 0xf);
  i2cWrite(GeniOutputCtrl, 0x7f);
  i2cWrite(GeniForceDefault, 1);
  i2cWrite(GeniDmaModeEn, i2c(GeniDmaModeEn) & ~1u);
  i2cWrite(GeniRxWatermark, 15);
  i2cWrite(GeniRxRfrWatermark, 16);
  i2cWrite(GeniTxWatermark, 0);
  i2cWrite(SeIrqEn, i2c(SeIrqEn) | 0xf);
  i2cWrite(GeniMIrqEn, 0xffffffff);
  i2cWrite(GeniTxPack0, 0x0007f8fe);
  i2cWrite(GeniTxPack1, 0x000ffefe);
  i2cWrite(GeniRxPack0, 0x0007f8fe);
  i2cWrite(GeniRxPack1, 0x000ffefe);
  i2cWrite(GeniByteGran, 0);
  i2cWrite(GeniClkSel, 0);                                   // DFS preset 0: 19.2 MHz (stage 2)
  i2cWrite(GeniSerMClkCfg, 7u << 4 | 1);
  i2cWrite(I2cSclCounters, 10u << 20 | 12u << 10 | 26);
}

// Cancel a command that did not finish and empty the FIFOs.
void i2cRecover(void) {
  i2cWrite(GeniMCmdCtrl, 1u << 2);
  for (unsigned i = 0; i < 2000 && !(i2c(GeniMIrqStatus) & MCmdCancel); ++i) IODelay(10);
  for (unsigned i = 0; i < 64 && (i2c(GeniRxFifoStatus) & 0x01ffffff); ++i) (void)i2c(GeniRxFifo);
  i2cWrite(GeniMIrqClear, 0xffffffff);
}

// One I2C command to the 7-bit address: write `length` bytes from tx, or read them into rx. stretch keeps the bus for a
// repeated start. Returns the M_IRQ status on failure (nonzero), 0 on success.
uint32_t i2cCommand(uint8_t address, bool read, const uint8_t *tx, uint8_t *rx, uint32_t length, bool stretch) {
  for (unsigned i = 0; (i2c(GeniStatus) & 1) && i < 2000; ++i) IODelay(10);
  i2cWrite(GeniMIrqClear, 0xffffffff);
  i2cWrite(read ? I2cRxLen : I2cTxLen, length);
  i2cWrite(GeniMCmd0, (read ? I2cOpRead : I2cOpWrite) << 27 | static_cast<uint32_t>(address) << 9 | (stretch ? StopStretch : 0));
  uint32_t sent = 0, received = 0, status = 0;
  for (unsigned spin = 0; spin < 20000; ++spin) {
    while (!read && sent < length && (i2c(GeniTxFifoStatus) & 0x0fffffff) < 15) {
      uint32_t word = 0;
      for (unsigned j = 0; j < 4 && sent < length; ++j, ++sent) word |= static_cast<uint32_t>(tx[sent]) << (8 * j);
      i2cWrite(GeniTxFifo, word);
    }
    if (read) {
      const uint32_t words = i2c(GeniRxFifoStatus) & 0x01ffffff;
      for (uint32_t w = 0; w < words; ++w) {
        const uint32_t word = i2c(GeniRxFifo);
        for (unsigned j = 0; j < 4 && received < length; ++j) rx[received++] = static_cast<uint8_t>(word >> (8 * j));
      }
    }
    status = i2c(GeniMIrqStatus);
    if (status & I2cErrors) break;
    if ((status & MCmdDone) && (!read || received == length)) {
      i2cWrite(GeniMIrqClear, status);
      return 0;
    }
    IODelay(5);
  }
  i2cRecover();
  return status ? status : 0x80000000u;
}

// A PM8008 register (16-bit address, i2c-pmic): write the address with a repeated start, then read one byte.
uint32_t pmRead(uint8_t address, uint16_t reg, uint8_t *value) {
  const uint8_t where[2] = {static_cast<uint8_t>(reg >> 8), static_cast<uint8_t>(reg)};
  const uint32_t rc = i2cCommand(address, false, where, nullptr, 2, true);
  return rc ? rc : i2cCommand(address, true, nullptr, value, 1, false);
}

// A PM8008 register write: the 16-bit address, then the value, in one write command.
uint32_t pmWrite(uint8_t address, uint16_t reg, uint8_t value) {
  const uint8_t bytes[3] = {static_cast<uint8_t>(reg >> 8), static_cast<uint8_t>(reg), value};
  return i2cCommand(address, false, bytes, nullptr, 3, false);
}

// ---- stage 3c: pm8008j_l3 (touch avdd) on ------------------------------------------------------------------------------------
// As Linux pm8008_regulator_set_voltage/_enable: VSET in mV, a multiple of 8 (3304 = 0x0ce8), little-endian at +0x40/+0x41;
// EN_CTL (+0x46) bit 7; then STATUS1 (+0x08) bit 7 VREG_READY, bit 5 OCP. The chip enable (0x950 bit 0) already reads 1.
void stage3c(void) {
  const uint16_t base = 0x4200;
  uint32_t rc = pmWrite(0xd, base + 0x40, 0xe8);
  if (!rc) rc = pmWrite(0xd, base + 0x41, 0x0c);
  uint8_t en = 0, st = 0, lb = 0, ub = 0;
  if (!rc) rc = pmRead(0xd, base + 0x46, &en);
  if (!rc) rc = pmWrite(0xd, base + 0x46, static_cast<uint8_t>(en | 0x80));
  unsigned waited = 0;
  while (!rc && waited < 50) {
    IOSleep(1);
    ++waited;
    rc = pmRead(0xd, base + 0x08, &st);
    if (st & 0x80) break;
  }
  if (!rc) rc = pmRead(0xd, base + 0x46, &en) | pmRead(0xd, base + 0x40, &lb) | pmRead(0xd, base + 0x41, &ub);
  snprintf(zeus_touch_rows[9], sizeof zeus_touch_rows[9],
           "#touch s3c l3 rc %08x | status %02x (ready %u ocp %u) after %u ms | en %02x (on %u) | vset %u mV", rc, st, st >> 7 & 1, st >> 5 & 1,
           waited, en, en >> 7 & 1, static_cast<unsigned>(lb) | static_cast<unsigned>(ub) << 8);
  IOLog("%s\n", zeus_touch_rows[9]);
}

// ---- stage 3d: bit-banged SPI to the FTS ---------------------------------------------------------------------------------------
// SE4's FIFO interface is disabled (stage 2), so SPI mode 0 is driven by hand: MISO 16, MOSI 17, CLK 18, CS 19 (the engine's
// lines 0-3), 1 us per half clock. Pins stay mapped.
enum : unsigned {PinMiso = 16, PinMosi = 17, PinClk = 18, PinCs = 19, PinReset = 20, PinInt = 21};
volatile uint32_t *gPin[22];

volatile uint32_t *pinRegs(unsigned n) {
  if (!gPin[n]) gPin[n] = map(TlmmBase + TlmmStride * n, 0x1000);
  return gPin[n];
}
bool pinsReady(void) {
  for (unsigned n = PinMiso; n <= PinInt; ++n) if (!pinRegs(n)) return false;
  return true;
}
void pinOut(unsigned n, bool high, unsigned pull, unsigned ma) {
  volatile uint32_t *p = pinRegs(n);
  p[1] = high ? 2 : 0;
  p[0] = pinConfig(p[0], 0, pull, ma, true);
}
void pinIn(unsigned n, unsigned pull, unsigned ma) {
  volatile uint32_t *p = pinRegs(n);
  p[0] = pinConfig(p[0], 0, pull, ma, false);
}
void pinSet(unsigned n, bool high) {pinRegs(n)[1] = high ? 2 : 0;}
bool pinGet(unsigned n) {return pinRegs(n)[1] & 1;}

// A wait of a few hundred nanoseconds on the counter. IODelay blocks the thread even for 1 us (assert_wait_deadline and thread_block: a
// timer interrupt and two context switches; sheng TouchProbe.cpp, int-182), and a transfer waits twice per bit: 160 blocks for one 8-byte
// event, 1-2 ms. While a finger moved (230-260 events/s) the report loop took 12-70 ms instead of 8, so iOS got 14-80 touch updates per
// second (gpum81/82 '#touch s4').
uint64_t spinCounter(void) {
  uint64_t v;
  __asm__ volatile("isb" ::: "memory");
  __asm__ volatile("mrs %0, cntvct_el0" : "=r"(v));
  return v;
}
void spinNs(uint32_t ns) {
  static uint64_t ticksPerUs;
  if (!ticksPerUs) {
    uint64_t f;
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(f));
    ticksPerUs = f >= 1000000 ? f / 1000000 : 19;
  }
  const uint64_t start = spinCounter(), ticks = (ns * ticksPerUs + 999) / 1000;
  while (spinCounter() - start < ticks) {}
}

// One transfer with CS low throughout: length bytes out (zeros without tx), as many in. 500 ns per half clock.
void spiTransfer(const uint8_t *tx, uint8_t *rx, uint32_t length) {
  pinSet(PinCs, false);
  spinNs(1000);
  for (uint32_t i = 0; i < length; ++i) {
    const uint8_t out = tx ? tx[i] : 0;
    uint8_t in = 0;
    for (int bit = 7; bit >= 0; --bit) {
      pinSet(PinMosi, out >> bit & 1);
      spinNs(500);
      pinSet(PinClk, true);
      spinNs(500);
      in = static_cast<uint8_t>(in << 1 | (pinGet(PinMiso) ? 1 : 0));
      pinSet(PinClk, false);
    }
    if (rx) rx[i] = in;
  }
  spinNs(1000);
  pinSet(PinCs, true);
  spinNs(10000);
}

// FTS framing (ST FTS v5.2.1 ftsIO.c / ftsHardware.h, SPI4 mode; as hakios-unicorn stfts.c).
enum : uint8_t {FtsRegRead = 0xfb, FtsRegWrite = 0xfa, FtsReadOne = 0x87, EventReady = 0x03, EventError = 0xf3};

// Register read: op, 32-bit address, one dummy byte, then the data.
void ftsRegRead(uint32_t address, uint8_t *data, uint32_t length) {
  uint8_t tx[32] = {FtsRegRead, static_cast<uint8_t>(address >> 24), static_cast<uint8_t>(address >> 16), static_cast<uint8_t>(address >> 8),
                    static_cast<uint8_t>(address)};
  uint8_t rx[32] = {0};
  if (length > 26) length = 26;
  spiTransfer(tx, rx, 6 + length);
  memcpy(data, rx + 6, length);
}

void ftsRegWrite(uint32_t address, uint8_t value) {
  const uint8_t tx[6] = {FtsRegWrite, static_cast<uint8_t>(address >> 24), static_cast<uint8_t>(address >> 16), static_cast<uint8_t>(address >> 8),
                         static_cast<uint8_t>(address), value};
  spiTransfer(tx, nullptr, sizeof tx);
}

// The oldest 8-byte event in the controller's FIFO (all zeros when none): op, two dummy bytes' worth of lead, then the event.
void ftsReadEvent(uint8_t event[8]) {
  uint8_t tx[10] = {FtsReadOne};
  uint8_t rx[10] = {0};
  spiTransfer(tx, rx, sizeof rx);
  memcpy(event, rx + 2, 8);
}

// fts_spi4_mode_set() of the vendor driver: four-wire SPI on the controller's own pins.
void ftsSpi4Mode(void) {
  ftsRegWrite(0x20000032, 0x10);   // GPIO direction
  ftsRegWrite(0x20000034, 0x02);   // GPIO pull-up
  ftsRegWrite(0x2000003e, 0x07);   // GPIO config 3
  ftsRegWrite(0x2000003d, 0x30);   // GPIO config 0
  ftsRegWrite(0x2000002d, 0x02);   // ICR: four-wire SPI
}

// Reset by the pin, then wait up to 1 s for 'controller ready'. Keeps the first other events it saw.
bool ftsReset(uint8_t seen[4], unsigned *nSeen) {
  pinSet(PinReset, false);
  IOSleep(10);
  pinSet(PinReset, true);
  uint8_t event[8];
  for (unsigned waited = 0; waited < 1000; waited += 2) {
    ftsReadEvent(event);
    if (event[0] == EventReady) return true;
    if (event[0] && *nSeen < 4) seen[(*nSeen)++] = event[0];
    IOSleep(2);
  }
  return false;
}

// ---- stage 4a: sensing on, raw contacts into the boot log ----------------------------------------------------------------------
// Event layout (ST fts_enter/leave_pointer_event_handler, super-resolution): byte 1 = id << 4 | type, x = e[3] << 8 | e[2],
// y = e[5] << 8 | e[4] (0..14400 x 0..32000 on zeus). 0xb5 in byte 1 of a leave is Xiaomi's fingerprint-area report.
enum : uint8_t {EventEnter = 0x13, EventMotion = 0x23, EventLeave = 0x33};
struct TouchStats {
  uint32_t polls, events, downs, moves, ups, readies, errors, lastId, lastX, lastY, minX, maxX, minY, maxY, intLow, forced;
  uint32_t drainMax, drainSum, drains;   // microseconds of a drain with its report: longest, sum, count (since the last row)
  uint8_t lastRaw[8];
};
TouchStats gTouch = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xffffffffu, 0, 0xffffffffu, 0, 0, 0, 0, 0, 0, {0}};
uint8_t gFirstEvents[8][8];
volatile uint32_t gTouchIrqs, gTouchIrqEmpty;   // pin interrupts, interrupts of the shared line that were not ours
unsigned gFirstCount;

// ---- stage 4c: publish the active contacts to NativeHidInput (ShengHidInput) --------------------------------------------------
// The FTS reports per-finger enter/motion/leave events; this keeps the current set, already scaled to the touch core's axis
// maxima, and publishes it under native_touch_seq after each FIFO drain, then calls the sink NativeHidInput registered.
struct HidContact { bool active; uint32_t x, y; };
HidContact gContacts[10] = {};

// FTS units: x 0..14400 (panel width, the short axis), y 0..32000 (panel height, the long axis), origin top left as iOS's.
// As aston's TouchProbe: HID X is the panel's short axis (the framebuffer width), HID Y the long one, no rotation; each axis is
// normalised to 0..32767, mirrored or swapped by sheng-touch-flip (bit 0 mirror X, bit 1 mirror Y, bit 2 swap), then rescaled to
// the maxima NativeHidInput normalises against (30480 for xs, 20320 for ys; scale constants only, not panel axes).
unsigned gFlip;
inline uint32_t norm(uint32_t v, uint32_t max) { if (v >= max) v = max - 1; return static_cast<uint32_t>(static_cast<uint64_t>(v) * 32767u / (max - 1)); }
void hidPoint(uint32_t ftsX, uint32_t ftsY, uint32_t *hx, uint32_t *hy) {
  uint32_t x = norm(ftsX, 14400), y = norm(ftsY, 32000);
  if (gFlip & 4) {const uint32_t t = x; x = y; y = t;}
  if (gFlip & 1) x = 32767 - x;
  if (gFlip & 2) y = 32767 - y;
  *hx = static_cast<uint32_t>(static_cast<uint64_t>(x) * 30479u / 32767u);
  *hy = static_cast<uint32_t>(static_cast<uint64_t>(y) * 20319u / 32767u);
}

void touchPublishHid(void) {
  native_touch_seq = native_touch_seq + 1;                 // odd: a write is in progress (seqlock)
  __asm__ volatile("dmb ish" ::: "memory");
  unsigned n = 0;
  for (unsigned id = 0; id < 10 && n < 12; ++id)
    if (gContacts[id].active) {
      native_touch_ids[n] = static_cast<int>(id) + 1;   // 1..10, as aston (FTS ids 0..9)
      native_touch_xs[n] = static_cast<int>(gContacts[id].x);
      native_touch_ys[n] = static_cast<int>(gContacts[id].y);
      ++n;
    }
  native_touch_count = n;
  __asm__ volatile("dmb ish" ::: "memory");
  native_touch_seq = native_touch_seq + 1;                 // even: the frame is readable
  if (gTouchSink) gTouchSink(gTouchSinkContext);
}

void ftsSenseOn(void) {
  const uint8_t tx[3] = {0xa0, 0x00, 0x01};   // setScanMode(SCAN_MODE_ACTIVE, 0x01)
  spiTransfer(tx, nullptr, sizeof tx);
}

void touchPublish(void) {
  snprintf(zeus_touch_rows[11], sizeof zeus_touch_rows[11],
           "#touch s4 polls %u int-low %u forced %u events %u down %u move %u up %u ready %u err %u hid %u drain %u/%uus | irq %u/%u | last id %u x %u y %u | x %u..%u y %u..%u",
           gTouch.polls, gTouch.intLow, gTouch.forced, gTouch.events, gTouch.downs, gTouch.moves, gTouch.ups, gTouch.readies, gTouch.errors,
           native_touch_hid_reports, gTouch.drains ? gTouch.drainSum / gTouch.drains : 0, gTouch.drainMax, gTouchIrqs, gTouchIrqEmpty, gTouch.lastId, gTouch.lastX, gTouch.lastY, gTouch.minX == 0xffffffffu ? 0 : gTouch.minX, gTouch.maxX,
           gTouch.minY == 0xffffffffu ? 0 : gTouch.minY, gTouch.maxY);
  gTouch.drainMax = gTouch.drainSum = gTouch.drains = 0;
  // The first non-zero events after sensing went on, as raw bytes (row 8, free after stage 3b's pad row was read).
  char row[200];
  int k = snprintf(row, sizeof row, "#touch s4 first events");
  for (unsigned i = 0; i < gFirstCount && k > 0 && k < static_cast<int>(sizeof row) - 26; ++i)
    k += snprintf(row + k, sizeof row - k, " | %02x %02x %02x %02x %02x %02x %02x %02x", gFirstEvents[i][0], gFirstEvents[i][1],
                  gFirstEvents[i][2], gFirstEvents[i][3], gFirstEvents[i][4], gFirstEvents[i][5], gFirstEvents[i][6], gFirstEvents[i][7]);
  strlcpy(zeus_touch_rows[8], row, sizeof zeus_touch_rows[8]);
}

void touchEvent(const uint8_t e[8]) {
  ++gTouch.events;
  memcpy(gTouch.lastRaw, e, 8);
  if (gFirstCount < 8) memcpy(gFirstEvents[gFirstCount++], e, 8);
  if (e[0] == EventEnter || e[0] == EventMotion) {
    const uint32_t id = e[1] >> 4, x = static_cast<uint32_t>(e[3]) << 8 | e[2], y = static_cast<uint32_t>(e[5]) << 8 | e[4];
    if (e[0] == EventEnter) ++gTouch.downs; else ++gTouch.moves;
    gTouch.lastId = id; gTouch.lastX = x; gTouch.lastY = y;
    if (x < gTouch.minX) gTouch.minX = x;
    if (x > gTouch.maxX) gTouch.maxX = x;
    if (y < gTouch.minY) gTouch.minY = y;
    if (y > gTouch.maxY) gTouch.maxY = y;
    if (id < 10) { gContacts[id].active = true; hidPoint(x, y, &gContacts[id].x, &gContacts[id].y); }
  } else if (e[0] == EventLeave) {
    if (e[1] != 0xb5) { ++gTouch.ups; const uint32_t id = e[1] >> 4; if (id < 10) gContacts[id].active = false; }
  } else if (e[0] == EventReady) {
    ++gTouch.readies;   // the controller reset itself: sensing comes back off, the contact set is stale
    for (unsigned i = 0; i < 10; ++i) gContacts[i].active = false;
    ftsSenseOn();
  } else if (e[0] == EventError) {
    ++gTouch.errors;
  }
}

// The controller's interrupt line as a TLMM pin interrupt (sheng TouchProbe.cpp armTouchIrq; pinctrl-sm8450.c has the same register layout):
// +0x8 INTR_CFG (bit 0 enable, bit 1 polarity, bits 3:2 detection 2 = falling, bit 4 raw status, bits 7:5 target 3 = this processor),
// +0xc INTR_STATUS (bit 0, acknowledged by writing 0), summary SPI 208. zeus's line is low while the FIFO holds events. Other pins of the
// summary line are nobody's here: if one of them keeps it up, the whole line is masked and the thread polls again.
constexpr uint32_t kTlmmIntid = 32 + 208;
volatile uint32_t gTouchWake;
bool gTouchIrqOn;
void touchIrq(void *) {
  volatile uint32_t *p = gPin[PinInt];
  static uint32_t empty;
  if (!(p[3] & 1)) {
    gTouchIrqEmpty = gTouchIrqEmpty + 1;
    if (++empty > 1000) { armcpu_spi_mask(kTlmmIntid, true); empty = 0; zeus_touch_irq = 0; }
    return;
  }
  empty = 0;
  p[3] = 0;
  gTouchIrqs = gTouchIrqs + 1;
  __atomic_store_n(&gTouchWake, 1u, __ATOMIC_RELEASE);
  thread_wakeup(event_t(&gTouchWake));
}
void touchIrqSwitch(bool on) {
  volatile uint32_t *p = gPin[PinInt];
  uint32_t cfg = p[2] & ~(7u << 5 | 3u << 2 | 1u << 1 | 1u);
  cfg |= 3u << 5 | 2u << 2 | 1u << 1 | 1u << 4;
  p[2] = cfg;
  p[3] = 0;
  __asm__ volatile("dsb sy" ::: "memory");
  int rc = 0;
  if (on) {
    rc = armcpu_spi_share(kTlmmIntid, touchIrq, nullptr);
    if (!rc) rc = armcpu_spi_mask(kTlmmIntid, false);
    if (!rc) p[2] = cfg | 1u;   // enable last
  }
  gTouchIrqOn = on && !rc;
  if (rc) zeus_touch_irq = 0;
  IOLog("zeus-touch: interrupt line %s (%d)\n", gTouchIrqOn ? "on, the thread sleeps between events" : "off, looking every 8 ms", rc);
}
// The pause between two looks. While a finger moves it stays 8 ms, so iOS gets the same reports as before; else the thread sleeps until
// the line falls (100 ms at most), or without the interrupt 8 ms, 40 ms with the panel off.
void touchWait(bool moved) {
  if ((zeus_touch_irq > 0) != gTouchIrqOn) touchIrqSwitch(zeus_touch_irq > 0);
  if (!gTouchIrqOn) { IOSleep(!moved && __atomic_load_n(&native_legacy_panel_off, __ATOMIC_ACQUIRE) ? 40 : 8); return; }
  __atomic_store_n(&gTouchWake, 0u, __ATOMIC_RELEASE);
  if (moved || !pinGet(PinInt)) { IOSleep(8); return; }   // low now: no edge would come
  assert_wait_timeout(event_t(&gTouchWake), THREAD_UNINT, 100, NSEC_PER_MSEC);
  if (__atomic_load_n(&gTouchWake, __ATOMIC_ACQUIRE)) clear_wait(current_thread(), THREAD_AWAKENED);
  thread_block(THREAD_CONTINUE_NULL);
}

// The report loop: drain the FIFO when the interrupt line is low, and every tenth look (80 ms) whatever it reads, as hakios does
// in case the line is missed; otherwise look again in 8 ms.
void touchLoop(void *, wait_result_t) {
  for (;;) {
    ++gTouch.polls;
    const bool low = !pinGet(PinInt);
    if (low) ++gTouch.intLow;
    const bool forced = !low && gTouch.polls % 10 == 0;
    if (forced) ++gTouch.forced;
    unsigned processed = 0;
    const uint64_t begun = mach_absolute_time();
    for (unsigned i = 0; i < 32 && (low || forced); ++i) {
      uint8_t event[8];
      ftsReadEvent(event);
      if (!event[0]) break;
      // A finger that goes down or up in the middle of a drain is its own report: what moved before it goes first.
      if (processed && (event[0] == EventEnter || event[0] == EventLeave)) touchPublishHid();
      touchEvent(event);
      ++processed;
    }
    if (processed) {
      touchPublishHid();   // hand the current contact set to NativeHidInput, then wake it through the sink
      uint64_t ns = 0;
      absolutetime_to_nanoseconds(mach_absolute_time() - begun, &ns);
      const uint32_t us = static_cast<uint32_t>(ns / 1000);
      gTouch.drainSum += us; ++gTouch.drains;
      if (us > gTouch.drainMax) gTouch.drainMax = us;
    }
    if ((gTouch.polls & 63) == 0) touchPublish();   // the log row, every 0.5 s while polling
    touchWait(processed != 0);
  }
}

// Xiaomi's fts_enable_thp_onoff(0): sense off (A0 00 00), THP off (C0 21 01), sense on (A0 00 01). zeus's DT sets
// fts,support-thp and fts,support-thp-fw, so the controller runs in touch-host-processing mode (raw frames to Xiaomi's HAL, the
// interrupt line held low, the event FIFO empty) until it is switched back to coordinate events.
void ftsThpOff(void) {
  const uint8_t senseOff[3] = {0xa0, 0x00, 0x00}, thpOff[3] = {0xc0, 0x21, 0x01};
  spiTransfer(senseOff, nullptr, sizeof senseOff);
  IOSleep(10);
  spiTransfer(thpOff, nullptr, sizeof thpOff);
  IOSleep(10);
}

void stage4a(void) {
  PE_parse_boot_argn("sheng-touch-flip", &gFlip, sizeof gFlip);
  ftsThpOff();
  ftsSenseOn();
  touchPublish();
  thread_t thread = nullptr;
  if (kernel_thread_start(&touchLoop, nullptr, &thread) == KERN_SUCCESS) {
    thread_deallocate(thread);
    // The one-time stage rows (s1/s2/s3a/s3c) are already in the kernel log above; free their snapshot slots so BootLog's
    // [hid] attach row fits in each round. Kept live: s3b i2c (7), first events (8), s3d chip id (10), s4 counters (11).
    for (unsigned i = 0; i <= 6; ++i) zeus_touch_rows[i][0] = 0;
    zeus_touch_rows[9][0] = 0;
  } else {
    snprintf(zeus_touch_rows[11], sizeof zeus_touch_rows[11], "#touch s4 no report thread");
  }
}

bool stage3d(void) {
  if (!pinsReady()) {snprintf(zeus_touch_rows[10], sizeof zeus_touch_rows[10], "#touch s3d pins not mapped"); return false;}
  pinOut(PinReset, false, 3, 8);   // held in reset while the SPI lines settle (mi_ts_active: 8 mA, pull-up)
  pinIn(PinInt, 3, 8);
  pinOut(PinCs, true, 0, 8);
  pinOut(PinClk, false, 0, 8);
  pinOut(PinMosi, false, 0, 8);
  pinIn(PinMiso, 0, 2);
  IOSleep(10);
  uint8_t seen[4] = {0};
  unsigned nSeen = 0, attempts = 0;
  bool ready = false;
  while (!ready && attempts < 3) {
    ++attempts;
    ready = ftsReset(seen, &nSeen);
    if (!ready) {ftsSpi4Mode(); IOSleep(1);}
  }
  uint8_t id[2] = {0}, fw[4] = {0};
  ftsRegRead(0x20000000, id, sizeof id);
  ftsRegRead(0x20000004, fw, sizeof fw);
  snprintf(zeus_touch_rows[10], sizeof zeus_touch_rows[10],
           "#touch s3d fts %s after %u reset(s) | other events %02x %02x %02x %02x | chip id %02x %02x (%s) | fw %02x %02x %02x %02x | int %u",
           ready ? "ready" : "NOT ready", attempts, seen[0], seen[1], seen[2], seen[3], id[0], id[1],
           id[0] == 0x36 && id[1] == 0x40 ? "FTM5 as expected" : "not 36 40", fw[0], fw[1], fw[2], fw[3], pinGet(PinInt) ? 1 : 0);
  IOLog("%s\n", zeus_touch_rows[10]);
  return ready && id[0] == 0x36 && id[1] == 0x40;
}

void stage3b(void) {
  gpioOutputSimple(7, true);                                  // pm8008j_active: the PM8008's enable line, output high
  IOSleep(10);
  gI2c = map(0x994000, 0x4000);
  if (!gI2c) {snprintf(zeus_touch_rows[7], sizeof zeus_touch_rows[7], "#touch s3b SE5 not mapped"); return;}
  i2cInit();
  uint32_t padCfg[2] = {0, 0}, padIo[2] = {0, 0};
  for (unsigned i = 0; i < 2; ++i) {
    volatile uint32_t *p = map(TlmmBase + TlmmStride * (206 + i), 0x1000);
    if (p) {padCfg[i] = p[0]; padIo[i] = p[1]; unmap(p, 0x1000);}
  }
  snprintf(zeus_touch_rows[8], sizeof zeus_touch_rows[8], "#touch s3b pads 206 cfg %04x in %u | 207 cfg %04x in %u (bit 11 egpio present, 12 claimed)",
           padCfg[0], padIo[0] & 1, padCfg[1], padIo[1] & 1);
  IOLog("%s\n", zeus_touch_rows[8]);
  uint8_t rev[4] = {0}, st = 0, en = 0, lb = 0, ub = 0, chip = 0;
  uint32_t rc = 0;
  for (unsigned i = 0; i < 4 && !rc; ++i) rc = pmRead(0xc, static_cast<uint16_t>(0x0100 + 2 + i), &rev[i]);   // REVID: DIG_MINOR..ANA/subtype
  const uint32_t rcChip = rc ? rc : pmRead(0xc, 0x0950, &chip);
  const uint32_t rcL3 = rcChip ? rcChip : (pmRead(0xd, 0x4208, &st) | pmRead(0xd, 0x4246, &en) | pmRead(0xd, 0x4240, &lb) |
                                          pmRead(0xd, 0x4241, &ub));
  snprintf(zeus_touch_rows[7], sizeof zeus_touch_rows[7],
           "#touch s3b i2c rc %08x/%08x/%08x | revid %02x %02x %02x %02x | chip_en 0950=%02x | l3 status %02x (ready %u) en %02x (on %u) vset %u mV",
           rc, rcChip, rcL3, rev[0], rev[1], rev[2], rev[3], chip, st, st >> 7 & 1, en, en >> 7 & 1, static_cast<unsigned>(lb) | static_cast<unsigned>(ub) << 8);
  IOLog("%s\n", zeus_touch_rows[7]);
}
}  // namespace

extern "C" void native_touch_probe(void) {
  static uint32_t ran;
  uint32_t stage = 0;
  if (ran || !PE_parse_boot_argn("sheng-touch", &stage, sizeof stage) || stage == 0) return;
  ran = 1;
  zeus_touch_stage = stage;
  stage1();
  if (stage >= 2) stage2();
  if (stage >= 3) stage3a();
  if (stage >= 3) stage3b();
  if (stage >= 3 && gI2c) stage3c();
  if (stage >= 3 && gI2c) {
    const bool ready = stage3d();
    if (stage >= 4 && ready) stage4a();
  }
}
