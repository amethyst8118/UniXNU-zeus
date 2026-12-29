// SPDX-License-Identifier: BSD-2-Clause-Patent
// Xiaomi 12 Pro (zeus) Wi-Fi, first part: power and PCIe link of the QCA6490 (WCN6855, ath11k family) on SM8450 PCIe0. Port of
// Jakjjeong/UniXNU-gts8wifi package/Gts8WifiProbe.cpp (Galaxy Tab S8, same SoC and chip) up to its M1; Gts8WifiPcie.h is its file unchanged.
// Checked against zeus's own device tree (qcom,pcie@1c00000, qcom,cnss-qca6490): the PHY sequence, pins, windows and supplies are the same.
//
//   zeus-wifi=1  look only: GDSC, clocks and pins as the boot loader left them (the controller is read only when it is clocked).
//   zeus-wifi=2  the six WLAN supplies, WLAN_EN, the PCIe0 controller and PHY, the link, and the endpoint's ID (expected 17cb:1103).
//   zeus-wifi=3  also BAR0 and a look at the chip's MHI registers. The chip gets no firmware and no access to our memory.
// zeus-wifi-delay=<s> after the late probe, default 120: the home screen is up by then, so a stop is not mistaken for a boot problem.
//
// Supplies: the Tab S8 stopped when WLAN_EN rose with only smpe2 asked for, and ran on with all six (its v70, v77, v175a). They are asked for at
// the voltages Android's cnss asks for (qcom,vdd-wlan-*-config), each inside that regulator's limits in zeus's device tree; RPMh applies the
// highest vote of all its clients, so this cannot lower a supply. TCS 1 of the apps RSC: the touch start uses 0, QcomDwc3 its own.
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <IOKit/IOLib.h>
#include <pexpert/pexpert.h>
#include <kern/thread.h>
#include <kern/clock.h>
#include <mach/mach_time.h>
// A private copy of the RPMh helpers: QcomDwc3 brings its own.
#define qcom_cmd_db_find zeus_wifi_cmd_db_find
#define qcom_rpmh_level_index zeus_wifi_rpmh_level_index
#define qcom_rsc_layout zeus_wifi_rsc_layout
#define qcom_rpmh_active_request zeus_wifi_rpmh_active_request
#define qcom_rpmh_finish zeus_wifi_rpmh_finish
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wmissing-field-initializers"   // QcomRpmh.c is C
#include "QcomRpmh.h"
#include "QcomRpmh.c"
#pragma clang diagnostic pop
#include "Gts8WifiPcie.h"

extern "C" vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);
extern "C" void thread_set_thread_name(thread_t, const char *);

#define LOG(fmt, ...) printf("zeus-wifi: " fmt "\n", ##__VA_ARGS__)

// The '#wifi' row (BootLog.c). [0] step (enum Step; negative: the step that failed), [1] GDSC and [2] branch-off bits and [3] pins at the look,
// [4] supplies taken (bit i: kRails[i]), [5] link training ms, [6]/[7] port debug, [8] link control/status, [9] endpoint vendor | device << 16,
// [10] BAR0, [11] its size, [12] MHI version, [13] MHISTATUS, [14] BHI execution environment, [15] BHI status, [22] PCS_STATUS1 | polls << 16,
// [23] GDSC | branch-off bits << 8 after the clocks, [31] link speed | width << 4, [35] the step about to be done (see mark).
extern "C" {volatile uint32_t zeus_wifi_stats[40];}

namespace {
using namespace gts8_wifi_soc;
namespace chip = gts8_wifi_chip;

enum Step : int {
  kLooked = 1, kRailsOn = 9, kWlanEnHigh = 10, kGdscOn = 11, kClocksOn = 12, kParfReady = 13, kPhyReady = 14, kPerstReleased = 15, kLinkUp = 16,
  kEndpointId = 17, kBarAssigned = 18,
};

unsigned gMode, gDelay = 120, gGen = 2, gRetry = 2;
vm_offset_t gcc, parf, phy, dbi, atu, cfg, bar, tlmmPin[7];
uint32_t gBarBytes;
void stage(int s) { zeus_wifi_stats[0] = uint32_t(s); }
void barrier() { __asm__ volatile("dsb sy" ::: "memory"); }
inline uint32_t rd(vm_offset_t base, uint32_t off) { return *reinterpret_cast<volatile uint32_t *>(base + off); }
inline void wr(vm_offset_t base, uint32_t off, uint32_t value) {
  *reinterpret_cast<volatile uint32_t *>(base + off) = value;
  barrier();
}
inline void setClr(vm_offset_t base, uint32_t off, uint32_t set, uint32_t clear) { wr(base, off, (rd(base, off) & ~clear) | set); }
bool waitBits(vm_offset_t base, uint32_t off, uint32_t mask, uint32_t value, unsigned us, unsigned *used = nullptr) {
  unsigned i = 0;
  for (; i < us / 10 && (rd(base, off) & mask) != value; ++i) IODelay(10);
  if (used) *used = i * 10;
  return (rd(base, off) & mask) == value;
}
uint64_t nowMs() {
  uint64_t ns = 0;
  absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
  return ns / 1000000;
}

// ---- TLMM (pinctrl-sm8450.c: 0x1000 per GPIO; CTL: pull 1:0, function 5:2, drive 8:6 (mA / 2 - 1), OE 9; IO: in 0, out 1) ----
constexpr unsigned kPins[7] = {kWlanEn, kPerst, kClkReq, kWake, kXo, kBtEn, kSwCtrl};   // BT_EN and SW_CTRL are only read
vm_offset_t pinBase(unsigned gpio) {
  for (unsigned i = 0; i < 7; ++i)
    if (kPins[i] == gpio) return tlmmPin[i];
  return 0;
}
void setPin(unsigned gpio, uint32_t config, int level) {
  const vm_offset_t p = pinBase(gpio);
  if (level >= 0) wr(p, 4, level ? 2u : 0u);
  wr(p, 0, config);
  if (level >= 0) wr(p, 4, level ? 2u : 0u);
}
uint32_t pinIo(unsigned gpio) { return rd(pinBase(gpio), 4) & 3u; }
uint32_t pinWord() { return pinIo(kWlanEn) | pinIo(kPerst) << 8 | pinIo(kClkReq) << 16 | pinIo(kWake) << 24; }

// cnss-qca6490 vdd-wlan-aon/dig/io/rfa1/rfa2 and wlan-ant-switch, at qcom,vdd-wlan-*-config's lower voltage.
struct Rail { const char *name, *rpmh; uint32_t mv; };
const Rail kRails[6] = {
    {"pmr735a s2 (aon)", "smpe2", 1012},   {"pm8350 s11 (dig)", "smpb11", 966},   {"pm8350 s10 (io)", "smpb10", 1800},
    {"pm8350c s1 (rfa1)", "smpc1", 1900}, {"pm8350 s12 (rfa2)", "smpb12", 1350}, {"pmr735a l7 (antenna)", "ldoe7", 2800},
};
constexpr unsigned kTcs = 1;
constexpr uint32_t kCmdDbSize = 0x20000;
// What comes next is logged and given time to leave over USB: if the board stops, the last line names the step.
void mark(const char *next) {
  zeus_wifi_stats[35] = zeus_wifi_stats[35] + 1;
  LOG("next (%u): %s; if the log ends here, that stopped the board", zeus_wifi_stats[35], next);
  IOSleep(2500);
}

uint32_t branchesOff() {
  uint32_t off = 0;
  for (unsigned i = 0; i < sizeof kBranches / sizeof kBranches[0]; ++i)
    if (rd(gcc, kBranches[i]) & 0x80000000u) off |= 1u << i;
  return off;
}
void look() {
  const uint32_t gdsc = rd(gcc, kGdsc), off = branchesOff();
  zeus_wifi_stats[1] = gdsc;
  zeus_wifi_stats[2] = off;
  zeus_wifi_stats[3] = pinWord();
  LOG("look: GDSC %08x votes %08x/%08x branches off %03x clkref %08x pipe mux %08x; pins WLAN_EN %u PERST# %u CLKREQ# %u WAKE# %u "
      "(ctl %03x %03x %03x %03x), BT_EN/SW_CTRL not read", gdsc, rd(gcc, kVote8), rd(gcc, kVote0), off, rd(gcc, kClkref), rd(gcc, kPipeMux),
      pinIo(kWlanEn), pinIo(kPerst), pinIo(kClkReq), pinIo(kWake), rd(pinBase(kWlanEn), 0) & 0x3ff, rd(pinBase(kPerst), 0) & 0x3ff,
      rd(pinBase(kClkReq), 0) & 0x3ff, rd(pinBase(kWake), 0) & 0x3ff);
  // slv_axi, mstr_axi, cfg_ahb, aux running and the GDSC on: the controller can be read
  if ((gdsc & 0x80000000u) && !(off & 0xf)) {
    LOG("look: PARF LTSSM %08x PHY_CTRL %08x DBI id %08x link %08x debug %08x/%08x", rd(parf, kParfLtssm), rd(parf, kParfPhyCtrl),
        rd(dbi, 0), rd(dbi, kLinkStatus), rd(dbi, kPortDebug0), rd(dbi, kPortDebug1));
  } else {
    LOG("look: controller not read (GDSC %s, bus clocks %s)", gdsc & 0x80000000u ? "on" : "off", off & 0xf ? "off" : "on");
  }
}

bool voteSixRails() {
  uint8_t *db = static_cast<uint8_t *>(IOMallocData(kCmdDbSize));
  const vm_offset_t dbw = ml_io_map(kCmdDb, kCmdDbSize), rsc = ml_io_map(kRsc, 0x10000);
  QcomRpmhResource res[6];
  bool ok = db && dbw && rsc;
  if (ok) {
    for (uint32_t i = 0; i < kCmdDbSize; i += 4) { const uint32_t w = rd(dbw, i); memcpy(db + i, &w, 4); }
    for (unsigned i = 0; i < 6; ++i) {
      const int found = qcom_cmd_db_find(db, kCmdDbSize, kRails[i].rpmh, &res[i]);
      if (found) { LOG("supplies: %s not in cmd-db (%d)", kRails[i].rpmh, found); ok = false; }
    }
  }
  if (db) IOFreeData(db, kCmdDbSize);
  if (!ok) { LOG("supplies: nothing sent"); return false; }
  const QcomRscLayout l = qcom_rsc_layout(rd(rsc, 0));
  const uint32_t base = 0xd00 + l.tcs_stride * kTcs;
  if (!(rd(rsc, base + l.status) & 1u)) { LOG("supplies: TCS %u is busy, nothing sent", kTcs); return false; }
  for (unsigned i = 0; i < 6; ++i) {
    const uint32_t a[3] = {res[i].address, res[i].address + 8, res[i].address + 4}, v[3] = {kRails[i].mv, 7, 1};   // voltage, mode, enable
    LOG("supply %u: %s %s at %05x: %u mV, high power, on", i, kRails[i].rpmh, kRails[i].name, res[i].address, kRails[i].mv);
    mark(kRails[i].rpmh);
    unsigned idle = 0;
    for (unsigned c = 0; c < 3; ++c) {
      QcomRpmhWrite writes[16];
      const unsigned n = qcom_rpmh_active_request(&l, kTcs, &a[c], &v[c], 1, writes, 16);
      for (unsigned k = 0; k < n; ++k) wr(rsc, 0xd00 + writes[k].offset, writes[k].value);
      for (unsigned ms = 0; ms < 20; ++ms) { IOSleep(1); if (rd(rsc, base + l.status) & 1u) { ++idle; break; } }
      const unsigned m = qcom_rpmh_finish(&l, kTcs, writes, 16);
      for (unsigned k = 0; k < m; ++k) wr(rsc, 0xd00 + writes[k].offset, writes[k].value);
    }
    LOG("supplies: %s: %u of 3 requests left the TCS idle", kRails[i].rpmh, idle);
    if (idle != 3) return false;
    zeus_wifi_stats[4] = zeus_wifi_stats[4] | 1u << i;
  }
  return ok;
}
// ---- M1: power and link ----
void pulseReset(uint32_t bcr) {
  setClr(gcc, bcr, 1u, 0);
  IODelay(1000);
  setClr(gcc, bcr, 0, 1u);
  IODelay(1000);
}
uint8_t findCap(vm_offset_t space, uint8_t id) {
  uint8_t cap = uint8_t(rd(space, 0x34) & 0xfc);
  for (unsigned guard = 0; cap >= 0x40 && guard < 48; ++guard) {
    const uint32_t w = rd(space, cap);
    if ((w & 0xff) == id) return cap;
    cap = uint8_t((w >> 8) & 0xfc);
  }
  return 0;
}
bool powerAndLink() {
  // 1. The supplies.
  if (!voteSixRails()) { LOG("stop: not every supply was taken, WLAN_EN stays as it is"); stage(-kRailsOn); return false; }
  stage(kRailsOn);

  // 2. WLAN_EN: PERST# held low, CLKREQ# to its PCIe function, WAKE# an input; WLAN_EN low 150 ms (the chip may still run what an earlier
  // start left), then high with the XO request raised around the edge (cnss: xo-clk-gpio), and the power-up delay.
  setPin(kPerst, 1u | 1u << 9, 0);
  setPin(kClkReq, 3u | 1u << 2, -1);
  setPin(kWake, 3u, -1);
  LOG("power: before: WLAN_EN %u BT_EN %u SW_CTRL %u CLKREQ# %u WAKE# %u", pinIo(kWlanEn), pinIo(kBtEn), pinIo(kSwCtrl), pinIo(kClkReq),
      pinIo(kWake));
  setPin(kWlanEn, 1u | 7u << 6 | 1u << 9, 0);
  IOSleep(150);
  mark("WLAN_EN up");
  // XO request GPIO 204 as mainline's sm8450-hdk xo-clk-state: GPIO function, 16 mA, pull-down, output.
  const uint32_t xoCtl = 1u | 7u << 6;
  setPin(kXo, xoCtl | 1u << 9, 1);
  IODelay(200);
  setPin(kWlanEn, 3u | 7u << 6 | 1u << 9, 1);
  IOSleep(5);
  setPin(kXo, xoCtl | 1u << 9, 0);
  IOSleep(60);
  LOG("power: WLAN_EN %u (ctl %03x) PERST# %u CLKREQ# %u (ctl %03x) WAKE# %u SW_CTRL %u BT_EN %u XO %u (ctl %03x)", pinIo(kWlanEn),
      rd(pinBase(kWlanEn), 0) & 0x3ff, pinIo(kPerst), pinIo(kClkReq), rd(pinBase(kClkReq), 0) & 0x3ff, pinIo(kWake), pinIo(kSwCtrl),
      pinIo(kBtEn), pinIo(kXo), rd(pinBase(kXo), 0) & 0x3ff);
  if (!(pinIo(kWlanEn) & 2u)) { LOG("stop: WLAN_EN does not read back high (pin write dropped?)"); stage(-kWlanEnHigh); return false; }
  stage(kWlanEnHigh);

  // 3. The PCIe0 GDSC (RETAIN_FF on, SW_COLLAPSE off).
  mark("the PCIe power domain, its clocks and resets");
  setClr(gcc, kGdsc, 1u << 11, 1u);
  if (!waitBits(gcc, kGdsc, 0x80000000u, 0x80000000u, 10000)) { LOG("stop: PCIe0 GDSC stays off (%08x)", rd(gcc, kGdsc)); stage(-kGdscOn); return false; }
  stage(kGdscOn);

  // 4. Sources (an RCG takes a new CFG on CMD bit 0), the pipe mux parked on TCXO until the PHY runs, the branch votes, clkref.
  setClr(gcc, kAuxRcg + 4, 0, 0x371fu);
  setClr(gcc, kAuxRcg, 1u, 0);
  setClr(gcc, kRchngRcg + 4, 1u << 8 | 11u, 0x371fu);
  setClr(gcc, kRchngRcg, 1u, 0);
  waitBits(gcc, kAuxRcg, 1u, 0, 1000);
  waitBits(gcc, kRchngRcg, 1u, 0, 1000);
  setClr(gcc, kPipeMux, 2u, 3u);
  setClr(gcc, kVote8, kVote8Bits, 0);
  setClr(gcc, kVote0, kVote0Bits, 0);
  setClr(gcc, kClkref, 1u, 0);
  IODelay(200);
  const uint32_t offAfter = branchesOff();
  zeus_wifi_stats[23] = rd(gcc, kGdsc) >> 24 | offAfter << 8;
  LOG("clocks: votes %08x/%08x branches off %03x (pipe expected until the PHY runs) clkref %08x aux rcg %08x/%08x rchng %08x/%08x",
      rd(gcc, kVote8), rd(gcc, kVote0), offAfter, rd(gcc, kClkref), rd(gcc, kAuxRcg), rd(gcc, kAuxRcg + 4), rd(gcc, kRchngRcg),
      rd(gcc, kRchngRcg + 4));
  // aggre_noc_pcie_0 (6) and ddrss_pcie_sf_tbu (7) have no reliable halt status (BRANCH_HALT_SKIP)
  if (offAfter & ~((1u << kPipeBranch) | (1u << 6) | (1u << 7))) { LOG("stop: PCIe0 clocks stay off"); stage(-kClocksOn); return false; }
  pulseReset(kPcieBcr);
  pulseReset(kPhyBcr);
  IODelay(1000);   // "Wait for reset to complete, required on SM8450" (pcie-qcom.c)
  stage(kClocksOn);

  // 5. qcom_pcie_init_2_7_0 after its resets, before the PHY powers on.
  wr(parf, kParfDeviceType, 4u);                      // root complex
  setClr(parf, kParfPhyCtrl, 0, 1u);                  // PHY_TEST_PWR_DOWN off
  wr(parf, kParfDbiBase, uint32_t(kDbi));             // qcom_pcie_configure_dbi_atu_base
  wr(parf, kParfDbiBaseHi, uint32_t(kDbi >> 32));
  wr(parf, kParfAtuBase, uint32_t(kAtu));
  wr(parf, kParfAtuBaseHi, uint32_t(kAtu >> 32));
  wr(parf, kParfSlvSpace, 0);
  wr(parf, kParfSlvSpaceHi, 0x80000000u);
  setClr(parf, kParfSysCtrl, 0, 1u << 29);            // MAC_PHY_POWERDOWN_IN_P2_D_MUX_EN off
  setClr(parf, kParfMhiClockReset, 1u << 4, 0);       // BYPASS
  setClr(parf, kParfPmCtrl, 0, 1u << 5);              // REQ_NOT_ENTR_L1 off
  setClr(parf, kParfAxiHalt, 1u << 31, 0);            // AXI master write address halt enable
  stage(kParfReady);

  mark("the PCIe PHY");
  // 6. qmp_pcie_power_on: the vendor sequence, the pipe clock from the PHY, out of reset, start, PHYSTATUS low.
  using namespace gts8_wifi_phy;
  for (const Init &e : kSequence) wr(phy, e.offset, e.value);
  setClr(gcc, kPipeMux, 0, 3u);
  wr(phy, kSwReset, 0);
  wr(phy, kStartControl, 3u);
  IODelay(1000);
  unsigned polls = 0;
  const bool ready = waitBits(phy, kPcsStatus1, 1u << 6, 0, 10000, &polls);
  zeus_wifi_stats[22] = (rd(phy, kPcsStatus1) & 0xffffu) | polls << 16;
  LOG("phy: %u writes, PCS_STATUS1 %08x after %u us, pipe branch %08x", unsigned(sizeof kSequence / sizeof kSequence[0]) + 2,
      rd(phy, kPcsStatus1), polls, rd(gcc, kBranches[kPipeBranch]));
  if (!ready) { LOG("stop: PHY not ready (PHYSTATUS stays high)"); stage(-kPhyReady); return false; }

  // 7. qcom_pcie_config_sid_1_9_0: requester 0x100 (bus 1, the endpoint) -> stream offset 1 (0x1c01); requester 0 -> offset 0. The table
  // is hashed by a CRC-8 (polynomial 7, MSB first) of the requester ID's two bytes, high one first.
  for (unsigned i = 0; i < 256; ++i) wr(parf, kParfBdfToSid + 4 * i, 0);
  setClr(parf, kParfBdfToSidCfg, 0, 1u);
  {
    uint8_t crc = 0;
    const uint8_t bytes[2] = {0x01, 0x00};
    for (uint8_t byte : bytes) {
      crc ^= byte;
      for (int bit = 0; bit < 8; ++bit) crc = (crc & 0x80) ? uint8_t((crc << 1) ^ 7) : uint8_t(crc << 1);
    }
    wr(parf, kParfBdfToSid + 4u * crc, 0x100u << 16 | 1u << 8);
  }

  mark("the root port's registers");
  // 8. The root port: bus numbers, memory and bus master, the target speed (dw_pcie_link_set_max_speed, the vendor's Gen2).
  wr(dbi, kBusNumbers, 0x00010100);
  setClr(dbi, kCommand, 0x6u, 0);
  if (const uint8_t pcie = findCap(dbi, 0x10)) {
    setClr(dbi, 0x8bc, 1u, 0);   // DBI_RO_WR_EN
    setClr(dbi, pcie + 0x0c, gGen, 0xfu);
    setClr(dbi, pcie + 0x30, gGen, 0xfu);
    setClr(dbi, 0x8bc, 0, 1u);
  }
  stage(kPhyReady);

  // 9. qcom_ep_reset_deassert: PERST# low for at least 100 ms, then high; the LTSSM (qcom_pcie_2_3_2_ltssm_enable); L0. A failed
  // attempt turns the LTSSM off, holds PERST#, cycles WLAN_EN with the XO request, and tries again for longer.
  mark("PERST# up and link training with the chip");
  IOSleep(100);
  bool up = false;
  for (unsigned attempt = 1; attempt <= gRetry && !up; ++attempt) {
    if (attempt > 1) {
      setClr(parf, kParfLtssm, 0, 1u << 8);
      setPin(kPerst, 1u | 1u << 9, 0);
      setPin(kWlanEn, 1u | 7u << 6 | 1u << 9, 0);
      IOSleep(200);
      const uint32_t xo = 1u | 7u << 6;
      setPin(kXo, xo | 1u << 9, 1);
      IODelay(200);
      setPin(kWlanEn, 3u | 7u << 6 | 1u << 9, 1);
      IOSleep(5);
      setPin(kXo, xo | 1u << 9, 0);
      IOSleep(200);
      LOG("link: attempt %u: WLAN_EN cycled (%u), SW_CTRL %u CLKREQ# %u", attempt, pinIo(kWlanEn), pinIo(kSwCtrl), pinIo(kClkReq));
    }
    const uint32_t clkreqBefore = pinIo(kClkReq);
    setPin(kPerst, 1u | 1u << 9, 1);
    IODelay(1000);
    stage(kPerstReleased);
    setClr(parf, kParfLtssm, 1u << 8, 0);
    // The LTSSM states the port passes through (DETECT_QUIET 0, DETECT_ACT 1, POLL_ACTIVE 2, POLL_COMPLIANCE 3, POLL_CONFIG 4,
    // CFG_* 6-0x10, L0 0x11, RCVRY_* 0x0d-0x10 ...): a port that never leaves 0/1 has seen no receiver on the lane.
    uint8_t states[24];
    uint16_t times[24];
    unsigned changes = 0;
    uint8_t lastState = 0xff;
    const unsigned limit = attempt == 1 ? 1000 : 2000;
    const uint64_t t0 = nowMs();
    unsigned ms = 0;
    for (; ms < limit; ++ms) {
      const uint32_t d0 = rd(dbi, kPortDebug0), d1 = rd(dbi, kPortDebug1);
      const uint8_t state = uint8_t(d0 & 0x3f);
      if (state != lastState && changes < 24) { states[changes] = state; times[changes] = uint16_t(nowMs() - t0); ++changes; lastState = state; }
      if ((d1 & (1u << 4)) && !(d1 & (1u << 29)) && state == 0x11) { up = true; break; }
      // the detect pass is short: look again a few times within this millisecond
      for (unsigned k = 0; k < 4 && changes < 24; ++k) {
        IODelay(200);
        const uint8_t again = uint8_t(rd(dbi, kPortDebug0) & 0x3f);
        if (again != lastState) { states[changes] = again; times[changes] = uint16_t(nowMs() - t0); ++changes; lastState = again; }
      }
    }
    zeus_wifi_stats[5] = uint32_t(nowMs() - t0);
    zeus_wifi_stats[6] = rd(dbi, kPortDebug0);
    zeus_wifi_stats[7] = rd(dbi, kPortDebug1);
    char trail[24 * 10 + 1];
    unsigned at = 0;
    for (unsigned i = 0; i < changes && at + 10 < sizeof trail; ++i) {
      static const char hex[] = "0123456789abcdef";
      trail[at++] = hex[states[i] >> 4]; trail[at++] = hex[states[i] & 15]; trail[at++] = '@';
      unsigned t = times[i], digits = 1;
      for (unsigned v = t; v >= 10; v /= 10) ++digits;
      for (unsigned d = digits; d--;) { trail[at + d] = char('0' + t % 10); t /= 10; }
      at += digits;
      trail[at++] = ' ';
    }
    trail[at] = 0;
    const uint8_t pcie = findCap(dbi, 0x10);
    const uint32_t link = pcie ? rd(dbi, pcie + 0x10) : 0;
    zeus_wifi_stats[8] = link;
    zeus_wifi_stats[31] = (link >> 16 & 0xf) | (link >> 20 & 0x3f) << 4;
    LOG("link: attempt %u %s after %u ms: debug %08x/%08x LTSSM %08x link control/status %08x (Gen%u x%u), PERST# %u, CLKREQ# %u -> %u, "
        "WAKE# %u SW_CTRL %u; states %s", attempt, up ? "up" : "DOWN", zeus_wifi_stats[5], zeus_wifi_stats[6], zeus_wifi_stats[7],
        rd(parf, kParfLtssm), link, link >> 16 & 0xf, link >> 20 & 0x3f, pinIo(kPerst), clkreqBefore, pinIo(kClkReq), pinIo(kWake),
        pinIo(kSwCtrl), trail);
  }
  if (!up) { stage(-kLinkUp); return false; }
  stage(kLinkUp);

  mark("the link is UP; the config window and the chip's ID");
  // 10. Outbound iATU region 0 (unrolled at the ATU base, 0x200 per region): the 1 MiB config window as type 0 accesses to bus 1 device 0.
  wr(atu, 0x08, uint32_t(kConfig));
  wr(atu, 0x0c, uint32_t(kConfig >> 32));
  wr(atu, 0x10, uint32_t(kConfig + 0xfffff));
  wr(atu, 0x20, uint32_t((kConfig + 0xfffff) >> 32));
  wr(atu, 0x14, 1u << 24);
  wr(atu, 0x18, 0);
  wr(atu, 0x00, 0x4);
  wr(atu, 0x04, 1u << 31);
  for (unsigned i = 0; i < 5 && !(rd(atu, 0x04) & (1u << 31)); ++i) IODelay(10);
  const uint32_t id = rd(cfg, 0);
  zeus_wifi_stats[9] = id;
  LOG("endpoint: %04x:%04x class %08x (expected 17cb:1103, WCN6855/QCA6490)", id & 0xffff, id >> 16, rd(cfg, 8));
  if ((id & 0xffff) != 0x17cb) { stage(-kEndpointId); return false; }
  stage(kEndpointId);
  return true;
}

// M1 complete: the MEM window forwarded to bus 1 (root port memory base/limit, outbound iATU region 1), BAR0 sized and placed in it,
// memory decoding and bus mastering on, the MHI registers read.
bool assignBar() {
  mark("the memory window and BAR0");
  const vm_offset_t r1 = atu + 0x200;
  wr(r1, 0x08, uint32_t(kMemBase));
  wr(r1, 0x0c, uint32_t(kMemBase >> 32));
  wr(r1, 0x10, uint32_t(kMemBase + kMemSize - 1));
  wr(r1, 0x20, uint32_t((kMemBase + kMemSize - 1) >> 32));
  wr(r1, 0x14, uint32_t(kMemBase));
  wr(r1, 0x18, uint32_t(kMemBase >> 32));
  wr(r1, 0x00, 0x0);
  wr(r1, 0x04, 1u << 31);
  for (unsigned i = 0; i < 5 && !(rd(r1, 0x04) & (1u << 31)); ++i) IODelay(10);
  wr(dbi, kMemWindow, uint32_t(((kMemBase + kMemSize - 1) & 0xfff00000u) | ((kMemBase >> 16) & 0xfff0u)));
  const uint32_t saved = rd(cfg, 0x10);
  wr(cfg, 0x10, 0xffffffffu);
  const uint32_t mask = rd(cfg, 0x10);
  wr(cfg, 0x10, saved);
  const uint32_t size = ~(mask & ~0xfu) + 1;
  zeus_wifi_stats[11] = size;
  if (!(mask & ~0xfu) || !size || size > kMemSize) { LOG("stop: BAR0 mask %08x", mask); stage(-kBarAssigned); return false; }
  const uint32_t address = uint32_t((kMemBase + size - 1) & ~uint64_t(size - 1));
  wr(cfg, 0x10, address | (mask & 0xfu));
  if ((mask & 6u) == 4u) wr(cfg, 0x14, 0);
  setClr(cfg, 0x04, 0x6u, 0);
  zeus_wifi_stats[10] = rd(cfg, 0x10);
  gBarBytes = size < 0x200000 ? size : 0x200000;
  mark("the chip's own registers through BAR0");
  bar = ml_io_map(address, gBarBytes);
  if (!bar) { LOG("stop: BAR0 not mapped"); stage(-kBarAssigned); return false; }
  const uint32_t bhi = rd(bar, chip::kBhiOff);
  zeus_wifi_stats[12] = rd(bar, chip::kMhiVer);
  zeus_wifi_stats[13] = rd(bar, chip::kMhiStatus);
  if (bhi && bhi + 0x40 < gBarBytes) {
    zeus_wifi_stats[14] = rd(bar, bhi + 0x28);
    zeus_wifi_stats[15] = rd(bar, bhi + 0x2c);
  }
  LOG("bar0: %08x size %x command %08x; MHI reglen %x version %08x cfg %08x bhi %x bhie %x ctrl %08x status %08x; BHI ee %u status %08x",
      zeus_wifi_stats[10], size, rd(cfg, 0x04), rd(bar, chip::kMhiRegLen), zeus_wifi_stats[12], rd(bar, chip::kMhiCfg), bhi,
      rd(bar, chip::kBhieOff), rd(bar, chip::kMhiCtrl), zeus_wifi_stats[13], zeus_wifi_stats[14], zeus_wifi_stats[15]);
  stage(kBarAssigned);
  return true;
}

void wifiThread(void *, wait_result_t) {
  thread_set_thread_name(current_thread(), "zeus-wifi");
  IOSleep(gDelay * 1000);
  gcc = ml_io_map(kGcc, 0xa0000);
  parf = ml_io_map(kParf, 0x3000);
  phy = ml_io_map(kPhy, 0x2000);
  dbi = ml_io_map(kDbi, 0x1000);
  atu = ml_io_map(kAtu, 0x1000);
  cfg = ml_io_map(kConfig, 0x1000);
  bool mapped = gcc && parf && phy && dbi && atu && cfg;
  for (unsigned i = 0; i < 7; ++i) { tlmmPin[i] = ml_io_map(kTlmm + kPins[i] * 0x1000ull, 0x1000); mapped = mapped && tlmmPin[i]; }
  if (!mapped) { LOG("stop: registers not mapped"); stage(-kLooked); thread_terminate(current_thread()); }
  LOG("start (zeus-wifi=%u, Gen%u target, %u link attempts)", gMode, gGen, gRetry);
  look();
  stage(kLooked);
  if (gMode >= 2 && powerAndLink() && gMode >= 3) assignBar();
  LOG("done at step %d", int(zeus_wifi_stats[0]));
  thread_terminate(current_thread());
}
}  // namespace

// Called by LegacyDisplayProbe.cpp's late probe; the bring-up runs on its own thread.
extern "C" void sheng_wifi_probe(void) {
  unsigned mode = 0, value = 0;
  if (!PE_parse_boot_argn("zeus-wifi", &mode, sizeof(mode)) || !mode || gMode) return;
  gMode = mode;
  if (PE_parse_boot_argn("zeus-wifi-delay", &value, sizeof(value)) && value <= 600) gDelay = value;
  thread_t thread = THREAD_NULL;
  if (kernel_thread_start(wifiThread, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
  else LOG("no thread");
}
