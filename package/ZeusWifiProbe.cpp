// SPDX-License-Identifier: BSD-2-Clause-Patent
// Xiaomi 12 Pro (zeus) Wi-Fi, first part: power and PCIe link of the QCA6490 (WCN6855, ath11k family) on SM8450 PCIe0. Port of
// Jakjjeong/UniXNU-gts8wifi package/Gts8WifiProbe.cpp (Galaxy Tab S8, same SoC and chip) up to its M1; Gts8WifiPcie.h is its file unchanged.
// Checked against zeus's own device tree (qcom,pcie@1c00000, qcom,cnss-qca6490): the PHY sequence, pins, windows and supplies are the same.
//
//   zeus-wifi=1  look only: GDSC, clocks and pins as the boot loader left them (the controller is read only when it is clocked).
//   zeus-wifi=2  the six WLAN supplies, WLAN_EN, the PCIe0 controller and PHY, the link, and the endpoint's ID (expected 17cb:1103).
//   zeus-wifi=3  also BAR0 and a look at the chip's MHI registers. The chip gets no firmware and no access to our memory. (works: gpum97)
//   zeus-wifi=4  its M2: the chip reset, its two SMMU streams, the PCIe NoC vote, the firmware through BHI and BHIe (MhiBoot.c), mission mode.
//                Firmware: the phone's own amss20.bin (modem_a /image; chip major version 2), installed by the GPU add-on in
//                /private/var/ngpu/firmware/qca6490 (ZeusWifiFirmware.c). amss.bin is the first chip version's and is never offered. (works: gpum98)
//   zeus-wifi=5  after BAR0, the driver instead of step 4 (ZeusWifiStack.cpp): it boots the chip itself and scans. (works: gpum99)
//   zeus-wifi=6  the same driver with en0 and iOS's Wi-Fi requests (WifiNet.cpp). The steps are known to work: no pauses, delay 60 s.
// zeus-wifi-delay=<s> after the late probe, default 120: the home screen is up by then, so a stop is not mistaken for a boot problem.
//
// Supplies: the Tab S8 stopped when WLAN_EN rose with only smpe2 asked for, and ran on with all six (its v70, v77, v175a). They are asked for at
// the voltages Android's cnss asks for (qcom,vdd-wlan-*-config), each inside that regulator's limits in zeus's device tree; RPMh applies the
// highest vote of all its clients, so this cannot lower a supply. TCS 1 of the apps RSC: the touch start uses 0, QcomDwc3 its own.
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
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
#include "MhiBoot.h"
#include "SmmuBypass.h"

extern "C" vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);
extern "C" void thread_set_thread_name(thread_t, const char *);
extern "C" int pmap_valid_address(uint64_t physical);   // osfmk/arm/pmap.h: the kernel manages this page
extern "C" bool zeus_gpu_start_over(void);   // ZeusGpuProbe.cpp
extern "C" volatile int native_gpu_addon_stage;   // 1 and up: the add-on's files are on Data
extern "C" int zeus_wifi_firmware_read(const char *name, uint8_t **data, size_t *size);   // ZeusWifiFirmware.c
extern "C" void zeus_wifi_stack_run(vm_offset_t bar, uint32_t barBytes, vm_offset_t cfg, uint8_t *window, uint64_t windowPa, uint32_t windowBytes, unsigned mode);

#define LOG(fmt, ...) printf("zeus-wifi: " fmt "\n", ##__VA_ARGS__)

// The '#wifi' row (BootLog.c). [0] step (enum Step; negative: the step that failed), [1] GDSC and [2] branch-off bits and [3] pins at the look,
// [4] supplies taken (bit i: kRails[i]), [5] link training ms, [6]/[7] port debug, [8] link control/status, [9] endpoint vendor | device << 16,
// [10] BAR0, [11] its size, [12] MHI version, [13] MHISTATUS, [14] BHI execution environment, [15] BHI status, [22] PCS_STATUS1 | polls << 16,
// [16] firmware source (1 file), [17] its bytes, [18] MhiBoot phase | error << 8 | failed phase << 16, [19] execution environment and [20] MHI state
// at the end, [21] SMMU slot | bank << 16 | 1 << 31, [24] SoC version, [25] BHI error, [26] ms from the doorbell to the end, [27] SN7 vote,
// [28] MSI writes seen, [29] global reset before | after << 16, [30] events acknowledged,
// [23] GDSC | branch-off bits << 8 after the clocks, [31] link speed | width << 4, [35] the step about to be done (see mark).
extern "C" {volatile uint32_t zeus_wifi_stats[40];}

namespace {
using namespace gts8_wifi_soc;
namespace chip = gts8_wifi_chip;

enum Step : int {
  kLooked = 1, kRailsOn = 9, kWlanEnHigh = 10, kGdscOn = 11, kClocksOn = 12, kParfReady = 13, kPhyReady = 14, kPerstReleased = 15, kLinkUp = 16,
  kEndpointId = 17, kBarAssigned = 18, kFirmwareFound = 20, kDmaReady = 21, kChipReset = 22, kSblStarted = 23, kContexts = 24, kMission = 25,
};

unsigned gMode, gDelay = 120, gGen = 2, gRetry = 2;
vm_offset_t gcc, parf, phy, dbi, atu, cfg, bar, smmu, tlmmPin[7];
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
  if (gMode < 6) IOSleep(2500);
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

// ---- M2: the chip's reset and the firmware download ----
uint32_t gWindow = 0xffffffffu;
uint32_t chipRead(uint32_t off) {
  if (off < chip::kWindowStart) return rd(bar, off);
  const uint32_t window = (off >> 19) & 0x3fu;
  if (window != gWindow) { wr(bar, chip::kWindowReg, chip::kWindowEnable | window); (void)rd(bar, chip::kWindowReg); gWindow = window; }
  return rd(bar, chip::kWindowStart + (off & chip::kWindowMask));
}
void chipWrite(uint32_t off, uint32_t value) {
  if (off < chip::kWindowStart) { wr(bar, off, value); return; }
  const uint32_t window = (off >> 19) & 0x3fu;
  if (window != gWindow) { wr(bar, chip::kWindowReg, chip::kWindowEnable | window); (void)rd(bar, chip::kWindowReg); gWindow = window; }
  wr(bar, chip::kWindowStart + (off & chip::kWindowMask), value);
}
// ath11k_pci_sw_reset(power_on = true) for WCN6855 (no fix_l1ss).
void chipReset() {
  gWindow = 0xffffffffu;
  IOSleep(100);
  uint32_t v = chipRead(chip::kLtssm);
  for (unsigned i = 0; v != chip::kLtssmValue && i < 5; ++i) {
    if (v == 0xffffffffu) IOSleep(5);
    chipWrite(chip::kLtssm, chip::kLtssmValue);
    v = chipRead(chip::kLtssm);
  }
  const uint32_t ltssm = v;
  chipWrite(chip::kHotReset, chipRead(chip::kHotReset) | chip::kHotResetValue);
  const uint32_t hot = chipRead(chip::kHotReset);
  IOSleep(5);
  chipWrite(chip::kIntClear, 0xffffffffu);
  chipWrite(chip::kQfpromPwrCtrl, chipRead(chip::kQfpromPwrCtrl) & ~0x4u);
  chipWrite(chip::kTxVecDb, 0); chipWrite(chip::kTxVecStatus, 0); chipWrite(chip::kRxVecDb, 0); chipWrite(chip::kRxVecStatus, 0);
  const uint32_t cookie = chipRead(chip::kQ6Cookie), warm = chipRead(chip::kWarmEntry);
  IOSleep(10);
  chipWrite(chip::kWarmEntry, 0);   // keeps the Q6 off the warm boot path
  IOSleep(10);
  const uint32_t cause = chipRead(chip::kResetCause);   // read-clear
  const uint32_t before = chipRead(chip::kGlobalReset);
  chipWrite(chip::kGlobalReset, before | 1u);
  IOSleep(10);
  chipWrite(chip::kGlobalReset, before & ~1u);
  IOSleep(10);
  const uint32_t after = chipRead(chip::kGlobalReset);
  zeus_wifi_stats[29] = (before & 0xffff) | after << 16;
  gWindow = 0xffffffffu;   // the reset clears the window register
  const uint32_t status = rd(bar, chip::kMhiStatus);
  wr(bar, chip::kMhiCtrl, 2u);   // MHICTRL reset: clears a SYSERR left by the global reset
  IOSleep(10);
  zeus_wifi_stats[24] = chipRead(chip::kTcsrSocHwVersion);
  LOG("chip: ltssm %x hot reset %x cookie %08x warm %08x cause %x global reset %08x -> %08x, MHISTATUS %08x -> %08x, SoC version %08x",
      ltssm, hot, cookie, warm, cause, before, after, status, rd(bar, chip::kMhiStatus), zeus_wifi_stats[24]);
}

// The chip's boot loader takes addresses below 4 GiB only, and the Tab S8's TrustZone reset the board when it was offered memory above
// 0x840000000. This piece is Android System RAM on zeus (/proc/iomem: free from bb000000 to d5c00000), "MTE Reserved" in our UEFI's map, so the
// boot loader puts nothing there (the boot image is at a8000000-b8000000), and outside XNU's window. Refused when the kernel manages a page of
// it or when its contents change during a second. Never given back. Write-combined: only aligned words are written or read through it.
constexpr uint64_t kLowPa = 0xd0c00000;
constexpr uint32_t kLowBytes = 80 * 1024 * 1024;
static_assert(kLowPa + kLowBytes <= 0xd5c00000ull, "the low DRAM piece");
struct Dma { uint8_t *va; uint64_t pa; size_t bytes; };
uint8_t *gLow;
uint32_t gLowUsed;
uint32_t getWord(const uint8_t *at) { return *reinterpret_cast<const volatile uint32_t *>(at); }
void putWord(uint8_t *at, uint32_t v) { *reinterpret_cast<volatile uint32_t *>(at) = v; }
uint64_t getWord64(const uint8_t *at) { return getWord(at) | uint64_t(getWord(at + 4)) << 32; }
void putWord64(uint8_t *at, uint64_t v) { putWord(at, uint32_t(v)); putWord(at + 4, uint32_t(v >> 32)); }
bool lowOpen() {
  if (gLow) return true;
  for (uint32_t at = 0; at < kLowBytes; at += 4096)
    if (pmap_valid_address(kLowPa + at)) { LOG("dma: the kernel manages %llx: refused", (unsigned long long)(kLowPa + at)); return false; }
  IODeviceMemory *memory = IODeviceMemory::withRange(kLowPa, kLowBytes);
  IOMemoryMap *map = memory ? memory->map(kIOMapAnywhere | kIOMapWriteCombineCache) : nullptr;   // kept for good
  if (!map) { LOG("dma: the low DRAM is not mapped"); return false; }
  uint8_t *va = reinterpret_cast<uint8_t *>(map->getVirtualAddress());
  uint64_t digest[2];
  for (unsigned pass = 0; pass < 2; ++pass) {
    uint64_t h = 0xcbf29ce484222325ull;
    for (uint32_t at = 0; at < kLowBytes; at += 64) h = (h ^ getWord(va + at)) * 0x100000001b3ull;
    digest[pass] = h;
    if (!pass) IOSleep(1000);
  }
  if (digest[0] != digest[1]) { LOG("dma: something writes to the low DRAM at %llx: refused", (unsigned long long)kLowPa); return false; }
  // lines the firmware may have left in the caches must not land on it later
  for (uint32_t at = 0; at < kLowBytes; at += 64) __asm__ volatile("dc civac, %0" ::"r"(va + at) : "memory");
  barrier();
  gLow = va;
  return true;
}
bool dmaAlloc(Dma &d, size_t bytes) {
  bytes = (bytes + 4095) & ~size_t(4095);
  if (!lowOpen() || bytes > kLowBytes - gLowUsed) return false;
  d.va = gLow + gLowUsed;
  d.pa = kLowPa + gLowUsed;
  d.bytes = bytes;
  gLowUsed += uint32_t(bytes);
  for (size_t at = 0; at < bytes; at += 4) putWord(d.va + at, 0);
  return true;
}
void flush(const Dma &) { barrier(); }   // write-combined: nothing is in the caches

uint32_t barRead(void *, uint32_t reg) { return rd(bar, reg); }
void barWrite(void *, uint32_t reg, uint32_t value) { wr(bar, reg, value); }
void put64(uint32_t low, uint64_t value) { wr(bar, low, uint32_t(value)); wr(bar, low + 4, uint32_t(value >> 32)); }

// The device context arrays and rings (mhi_init_dev_ctxt, ath11k's qca6390 configuration): 128 channel contexts left disabled (the IPCR
// channels 20/21 are M3), two event rings (control 32 elements, irq 1; data 256 elements, irq 2) and the primary command ring; then the
// registers that point the device at them (mhi_init_mmio).
constexpr uint32_t kCtxBytes = 44, kChannels = 128, kEvents = 2, kEl = 16;
constexpr uint32_t kEvOff = kChannels * kCtxBytes, kCmdOff = kEvOff + kEvents * kCtxBytes;
constexpr uint32_t kEvLen[kEvents] = {32 * kEl, 256 * kEl};
void programContexts(Dma &c) {
  uint8_t *va = c.va;
  const uint64_t pa = c.pa;
  auto w32 = [&](uint32_t at, uint32_t v) { putWord(va + at, v); };
  auto w64 = [&](uint32_t at, uint64_t v) { putWord64(va + at, v); };
  for (size_t at = 0; at < c.bytes; at += 4) putWord(va + at, 0);
  uint32_t cur = (kCmdOff + kCtxBytes + 4095) & ~4095u;
  uint64_t evBase[kEvents];
  for (uint32_t i = 0; i < kEvents; ++i) {
    evBase[i] = pa + cur;
    const uint32_t at = kEvOff + i * kCtxBytes;
    w32(at, i == 0 ? 0 : 1u << 16);   // interrupt moderation 0 / 1 ms
    w32(at + 4, 1);                   // MHI_ER_TYPE_VALID
    w32(at + 8, i + 1);               // MSI vector
    w64(at + 12, evBase[i]);
    w64(at + 20, kEvLen[i]);
    w64(at + 28, evBase[i]);                       // read pointer
    w64(at + 36, evBase[i] + kEvLen[i] - kEl);     // write pointer: the whole ring is free for the device
    cur += kEvLen[i];
  }
  const uint64_t cmdBase = pa + cur;
  w64(kCmdOff + 12, cmdBase);
  w64(kCmdOff + 20, 8 * kEl);
  w64(kCmdOff + 28, cmdBase);
  w64(kCmdOff + 36, cmdBase);
  flush(c);
  put64(0x58, pa);              // CCABAP
  put64(0x60, pa + kEvOff);     // ECABAP
  put64(0x68, pa + kCmdOff);    // CRCBAP
  put64(0x80, 0); put64(0x88, 0xffffffffull);   // control base and limit
  put64(0x98, 0); put64(0xa0, 0xffffffffull);   // data base and limit
  wr(bar, chip::kMhiCfg, (rd(bar, chip::kMhiCfg) & ~0xffff0000u) | (kEvents << 16));   // NER = 2, NHWER = 0
  const uint32_t erdb = rd(bar, chip::kErdbOff);
  if (erdb + 8 * kEvents <= gBarBytes)
    for (uint32_t i = 0; i < kEvents; ++i) put64(erdb + 8 * i, evBase[i] + kEvLen[i] - kEl);
}
// The device's events (state and execution environment changes) are consumed by moving each ring's write pointer behind its read pointer.
unsigned eventAck(Dma &c) {
  const uint32_t erdb = rd(bar, chip::kErdbOff);
  static uint64_t acked[kEvents];
  unsigned moved = 0;
  for (unsigned r = 0; r < kEvents; ++r) {
    uint8_t *ctx = c.va + kEvOff + r * kCtxBytes;
    const uint64_t base = getWord64(ctx + 12), len = getWord64(ctx + 20), rp = getWord64(ctx + 28);
    if (rp == acked[r] || rp < base || rp >= base + len) continue;
    acked[r] = rp;
    const uint64_t wp = rp == base ? base + len - kEl : rp - kEl;
    putWord64(ctx + 36, wp);
    barrier();
    if (erdb + 8 * kEvents <= gBarBytes) put64(erdb + 8 * r, wp);
    ++moved;
  }
  return moved;
}

// Without ASPM during the download (ath11k_pci_aspm_disable), and MSI pointed at a sink page (polled: no interrupt route yet).
void endpointLinkSetup(uint64_t sink) {
  if (const uint8_t pcie = findCap(cfg, 0x10)) setClr(cfg, pcie + 0x10, 0, 3u);
  if (const uint8_t msi = findCap(cfg, 0x05)) {
    const uint32_t w = rd(cfg, msi);
    const bool is64 = (w >> 16) & 0x80;
    wr(cfg, msi + 4, uint32_t(sink));
    if (is64) { wr(cfg, msi + 8, uint32_t(sink >> 32)); wr(cfg, msi + 0xc, 0); }
    else wr(cfg, msi + 8, 0);
    wr(cfg, msi, (w & 0xffffu) | ((((w >> 16) & ~0x70u) | 0x20u | 1u) << 16));   // 4 vectors, enabled
  }
}

// One of the chip's streams passes through the apps SMMU to physical memory (SmmuBypass.h, qcom_smmu's bypass bank), on a bank that no other
// device's stream uses: UFS refuses a bank shared with it when it sets itself up again. From the top down, as UFS and Linux do.
const char *bypassStream(uint16_t stream, uint32_t *slotBank) {
  struct smmu_io io = {reinterpret_cast<void *>(smmu), [](void *c, unsigned o) { return rd(reinterpret_cast<vm_offset_t>(c), o); },
                       [](void *c, unsigned o, uint32_t v) { wr(reinterpret_cast<vm_offset_t>(c), o, v); }};
  const char *error = "no bank";
  for (unsigned down = 0; down < 8; ++down) {
    struct smmu_plan plan = smmu_plan_bypass_at(&io, stream, kLowPa, kLowBytes, down, kStreamBase);
    error = smmu_configure_bypass(&io, &plan, stream);
    LOG("dma: SMMU stream %x: slot %u bank %u%s%s: %s", stream, plan.slot, plan.bank, plan.reuse ? " (reused)" : "",
        plan.bank_ready ? " (bank ready)" : "", error ? error : "ok");
    if (!error) { *slotBank = plan.slot | plan.bank << 16 | 0x80000000u; return nullptr; }
    if (strcmp(error, "reserved context bank is not a bypass bank") && strcmp(error, "SMMU bypass bank readback")) return error;
  }
  return error;
}
// The PCIe NoC's bus clock manager (sm8450 interconnect: SN7 = qns_pcie_mem_noc), as the interconnect driver votes it.
bool nocVote() {
  uint8_t *db = static_cast<uint8_t *>(IOMallocData(kCmdDbSize));
  const vm_offset_t dbw = ml_io_map(kCmdDb, kCmdDbSize), rsc = ml_io_map(kRsc, 0x10000);
  QcomRpmhResource res;
  int found = -1;
  if (db && dbw && rsc) {
    for (uint32_t i = 0; i < kCmdDbSize; i += 4) { const uint32_t w = rd(dbw, i); memcpy(db + i, &w, 4); }
    found = qcom_cmd_db_find(db, kCmdDbSize, "SN7", &res);
  }
  if (db) IOFreeData(db, kCmdDbSize);
  if (found) { LOG("noc: SN7 not in the command DB (%d)", found); return false; }
  uint32_t vote = 0x400;
  if (res.level_count >= 3 && (res.levels[0] | uint32_t(res.levels[1]) << 16) && res.levels[2]) {
    const uint64_t unit = res.levels[0] | uint32_t(res.levels[1]) << 16, kBps = 2000000;
    const uint64_t x = (((kBps * res.levels[2] + 15) / 16) * 1000 + unit - 1) / unit;
    vote = x < 1 ? 1 : x > 0x3fff ? 0x3fff : uint32_t(x);
  }
  const QcomRscLayout l = qcom_rsc_layout(rd(rsc, 0));
  const uint32_t base = 0xd00 + l.tcs_stride * kTcs, a = res.address, v = 1u << 30 | 1u << 29 | vote << 14 | vote;
  if (!(rd(rsc, base + l.status) & 1u)) { LOG("noc: TCS %u is busy, nothing sent", kTcs); return false; }
  QcomRpmhWrite writes[16];
  const unsigned n = qcom_rpmh_active_request(&l, kTcs, &a, &v, 1, writes, 16);
  for (unsigned i = 0; i < n; ++i) wr(rsc, 0xd00 + writes[i].offset, writes[i].value);
  IOSleep(2);
  const bool idle = rd(rsc, base + l.status) & 1u;
  const unsigned m = qcom_rpmh_finish(&l, kTcs, writes, 16);
  for (unsigned i = 0; i < m; ++i) wr(rsc, 0xd00 + writes[i].offset, writes[i].value);
  zeus_wifi_stats[27] = vote | 0x80000000u;
  LOG("noc: SN7 voted %u at %05x%s", vote, res.address, idle ? "" : " (TCS not idle)");
  return idle;
}
// The chip's way to the low memory: both streams of the controller (0x1c00 the root port and what the PARF table does not know, 0x1c01 the chip;
// the Tab S8 was reset at the chip's first read with only the second one mapped), then the NoC vote.
bool dmaPath() {
  mark("the chip's SMMU streams (0x1c01, 0x1c00)");
  // No lock: UFS, touch and USB have set up their streams long before zeus-wifi-delay is over, and nothing else writes this SMMU later.
  uint32_t chipSlot = 0, root = 0;
  if (bypassStream(kEndpointStream, &chipSlot) || bypassStream(kStreamBase, &root)) return false;
  zeus_wifi_stats[21] = chipSlot;
  uint32_t table = 0;
  unsigned at = 256;
  for (unsigned i = 0; i < 256; ++i) if (const uint32_t v = rd(parf, kParfBdfToSid + 4 * i)) { table = v; at = i; }
  LOG("dma: requester table entry %u = %08x, config %08x; SMMU GFSR %08x", at, table, rd(parf, kParfBdfToSidCfg), rd(smmu, 0x48));
  mark("the PCIe NoC vote (SN7)");
  return nocVote();
}

constexpr uint32_t kSegment = 512 * 1024, kSbl = 512 * 1024, kMaxSegments = 32;
bool firmwareBoot() {
  // 1. The chip's version, as ath11k reads it (TCSR SoC hardware version, major in bits 11:8), and its image.
  const uint32_t version = chipRead(chip::kTcsrSocHwVersion), major = version >> 8 & 0xf;
  zeus_wifi_stats[24] = version;
  LOG("chip: SoC version %08x, major %u minor %u", version, major, version & 0xf);
  if (version == 0xffffffffu || major != 2) { LOG("stop: amss20.bin is for major version 2"); stage(-kFirmwareFound); return false; }
  const char *const name = "amss20.bin";
  uint8_t *image = nullptr;
  size_t length = 0;
  int error = 0;
  for (unsigned tries = 0; tries < 120; ++tries) {   // the add-on's files need the Data volume
    if (!(error = zeus_wifi_firmware_read(name, &image, &length))) break;
    IOSleep(500);
  }
  const uint32_t size = uint32_t(length);
  zeus_wifi_stats[16] = error ? 0 : 1;
  zeus_wifi_stats[17] = size;
  if (error || size < 4096 || size > kMaxSegments * kSegment) {
    LOG("stop: %s: error %d, %u bytes", name, error, size);
    stage(-kFirmwareFound);
    return false;
  }
  LOG("firmware: %s, %u bytes", name, size);
  stage(kFirmwareFound);

  // 2. DMA memory: the image in 512 KiB segments (the first is the secondary boot loader), the BHIe table, the contexts, the MSI sink.
  static Dma seg[kMaxSegments], table, ctx, sink;
  const uint32_t segments = (size + kSegment - 1) / kSegment;
  for (uint32_t i = 0; i < segments; ++i)
    if (!seg[i].va && !dmaAlloc(seg[i], kSegment)) { LOG("stop: no DMA memory for segment %u", i); stage(-kDmaReady); return false; }
  if ((!table.va && !dmaAlloc(table, 4096)) || (!ctx.va && !dmaAlloc(ctx, 32 * 1024)) || (!sink.va && !dmaAlloc(sink, 4096))) {
    LOG("stop: no DMA memory for the table, contexts or sink");
    stage(-kDmaReady);
    return false;
  }
  uint64_t addresses[kMaxSegments];
  for (uint32_t i = 0; i < segments; ++i) {
    const uint32_t bytes = size - i * kSegment < kSegment ? size - i * kSegment : kSegment;
    const uint8_t *from = image + uint64_t(i) * kSegment;
    uint32_t wrong = 0;
    for (uint32_t at = 0; at < bytes; at += 4) {
      uint32_t w = 0;
      memcpy(&w, from + at, bytes - at < 4 ? bytes - at : 4);
      putWord(seg[i].va + at, w);
    }
    flush(seg[i]);
    for (uint32_t at = 0; at < bytes; at += 4) {
      uint32_t w = 0;
      memcpy(&w, from + at, bytes - at < 4 ? bytes - at : 4);
      wrong += getWord(seg[i].va + at) != w;
    }
    if (wrong) { LOG("stop: segment %u: %u words do not read back", i, wrong); stage(-kDmaReady); return false; }
    addresses[i] = seg[i].pa;
  }
  static MhiBhieEntry list[kMaxSegments];
  const uint32_t entries = mhi_bhie_table(list, kMaxSegments, addresses, size, kSegment);
  static_assert(sizeof list <= 4096 && sizeof(MhiBhieEntry) % 4 == 0, "the BHIe table");
  for (uint32_t at = 0; at < entries * sizeof(MhiBhieEntry); at += 4) {
    uint32_t w;
    memcpy(&w, reinterpret_cast<const uint8_t *>(list) + at, 4);
    putWord(table.va + at, w);
  }
  flush(table);
  if (!entries) { LOG("stop: BHIe table"); stage(-kDmaReady); return false; }

  IOFreeData(image, length);
  if (!dmaPath()) { stage(-kDmaReady); return false; }
  stage(kDmaReady);

  // 4. The chip's reset, then ASPM off and MSI to the sink.
  mark("the chip's own reset through BAR0");
  chipReset();
  mark("ASPM off, interrupts to a spare page, the MHI contexts");
  endpointLinkSetup(sink.pa);
  stage(kChipReset);

  // 5. BHI (secondary boot loader), READY, contexts, M0, BHIe (full image), mission mode. Each phase has 20 s (MHI_TIMEOUT_DEFAULT_MS).
  MhiBoot boot = {};
  const MhiIo mio = {barRead, barWrite, nullptr, gBarBytes < 0x100000 ? gBarBytes : 0x100000u};   // MhiBoot takes at most 1 MiB
  if (mhi_boot_open(&boot, &mio)) { LOG("stop: MHI register layout (bhi %x bhie %x)", boot.bhi, boot.bhie); stage(-kSblStarted); return false; }
  programContexts(ctx);
  mark("the boot loader's address to the chip: it reads our memory for the first time");
  uint32_t phase = mhi_boot_begin(&boot, 0, seg[0].pa, kSbl < size ? kSbl : size, table.pa, entries * uint32_t(sizeof(MhiBhieEntry)), 0x5eed);
  const uint64_t t0 = nowMs();
  LOG("mhi: boot loader offered (%u bytes at %llx), phase %u ee %u state %u", kSbl < size ? kSbl : size, (unsigned long long)seg[0].pa,
      phase, boot.ee, boot.state);
  stage(kSblStarted);
  uint32_t last = phase;
  uint64_t since = nowMs();
  unsigned acked = 0;
  unsigned linkAway = 0;
  while (phase != MhiDone && phase != MhiFailed) {
    // The boot loader may take the link down while it starts. The root port's own register says so; a read of the chip is then an error on
    // the NoC, so the chip is left alone until the link is in L0, L0s or L1 (0x11-0x14) again.
    const uint32_t ltssm = rd(dbi, kPortDebug0) & 0x3f;
    if (ltssm < 0x11 || ltssm > 0x14) {
      if (!linkAway++) LOG("mhi: the link left L0 (LTSSM %02x) in phase %u after %llu ms", ltssm, phase, (unsigned long long)(nowMs() - t0));
      if (nowMs() - since > 20000) { LOG("stop: the link did not come back (LTSSM %02x)", ltssm); stage(-kMission); return false; }
      IOSleep(2);
      continue;
    }
    if (phase == MhiNeedContexts) {
      programContexts(ctx);   // the boot loader resets the MHI registers when it starts: the contexts go in again at READY
      stage(kContexts);
      phase = mhi_boot_contexts_done(&boot);
    } else {
      phase = mhi_boot_step(&boot);
    }
    if (phase != MhiNeedContexts && phase != MhiDone && phase != MhiFailed) acked += eventAck(ctx);
    zeus_wifi_stats[18] = boot.phase | boot.error << 8 | boot.failed_phase << 16;
    zeus_wifi_stats[19] = boot.ee;
    zeus_wifi_stats[20] = boot.state;
    zeus_wifi_stats[30] = acked;
    if (phase != last) {
      LOG("mhi: phase %u -> %u (ee %u state %u, %llu ms)", last, phase, boot.ee, boot.state, (unsigned long long)(nowMs() - t0));
      last = phase;
      since = nowMs();
    } else if (nowMs() - since > 20000) {
      phase = mhi_boot_timeout(&boot);
      last = phase;
    }
    IOSleep(2);
  }
  {
    zeus_wifi_stats[28] = getWord(sink.va);
  }
  zeus_wifi_stats[26] = uint32_t(nowMs() - t0);
  zeus_wifi_stats[19] = mhi_boot_ee(&boot);
  zeus_wifi_stats[20] = mhi_boot_state(&boot);
  zeus_wifi_stats[25] = boot.errcode ? boot.errcode : rd(bar, boot.bhi + MHI_BHI_ERRCODE);
  LOG("mhi: %s after %u ms: phase %u error %u (in phase %u) ee %u state %u, BHI status %08x error %08x, BHIe status %08x, MHISTATUS %08x, "
      "%u events, MSI sink %08x", phase == MhiDone ? "MISSION MODE" : "FAILED", zeus_wifi_stats[26], boot.phase, boot.error, boot.failed_phase,
      zeus_wifi_stats[19], zeus_wifi_stats[20], rd(bar, boot.bhi + MHI_BHI_STATUS), zeus_wifi_stats[25], rd(bar, boot.bhie + MHI_BHIE_TXVECSTATUS),
      rd(bar, chip::kMhiStatus), acked, zeus_wifi_stats[28]);
  if (phase != MhiDone) { stage(-kMission); return false; }
  stage(kMission);
  return true;
}

void wifiThread(void *, wait_result_t) {
  thread_set_thread_name(current_thread(), "zeus-wifi");
  IOSleep(gDelay * 1000);
  // Not before the GPU start has ended (shared GCC votes and SMMU) and the add-on's files are in place (the chip's firmware); after two minutes
  // go on anyway, as the fixed delay did.
  unsigned waited = 0;
  while ((!zeus_gpu_start_over() || native_gpu_addon_stage < 1) && waited < 120000) { IOSleep(100); waited += 100; }
  LOG("%u s delay, then %u ms for the GPU start (%s) and the files (stage %d)", gDelay, waited, zeus_gpu_start_over() ? "over" : "NOT over", native_gpu_addon_stage);
  gcc = ml_io_map(kGcc, 0xa0000);
  parf = ml_io_map(kParf, 0x3000);
  phy = ml_io_map(kPhy, 0x2000);
  dbi = ml_io_map(kDbi, 0x1000);
  atu = ml_io_map(kAtu, 0x1000);
  cfg = ml_io_map(kConfig, 0x1000);
  smmu = ml_io_map(kSmmu, 0xd0000);
  bool mapped = gcc && parf && phy && dbi && atu && cfg && smmu;
  for (unsigned i = 0; i < 7; ++i) { tlmmPin[i] = ml_io_map(kTlmm + kPins[i] * 0x1000ull, 0x1000); mapped = mapped && tlmmPin[i]; }
  if (!mapped) { LOG("stop: registers not mapped"); stage(-kLooked); thread_terminate(current_thread()); }
  LOG("start (zeus-wifi=%u, Gen%u target, %u link attempts)", gMode, gGen, gRetry);
  look();
  stage(kLooked);
  if (gMode >= 2 && powerAndLink() && gMode >= 3 && assignBar() && gMode >= 4) {
    if (gMode == 4) firmwareBoot();
    else if ((chipRead(chip::kTcsrSocHwVersion) >> 8 & 0xf) != 2) LOG("stop: amss20.bin is for major version 2");
    else if (lowOpen() && dmaPath()) zeus_wifi_stack_run(bar, gBarBytes, cfg, gLow, kLowPa, kLowBytes, gMode);   // returns only on an error
  }
  LOG("done at step %d", int(zeus_wifi_stats[0]));
  thread_terminate(current_thread());
}
}  // namespace

// Called by LegacyDisplayProbe.cpp's late probe; the bring-up runs on its own thread.
extern "C" void sheng_wifi_probe(void) {
  unsigned mode = 0, value = 0;
  if (!PE_parse_boot_argn("zeus-wifi", &mode, sizeof(mode)) || !mode || gMode) return;
  gMode = mode;
  if (mode >= 6) gDelay = 3;   // the wait for the GPU start does the rest
  if (PE_parse_boot_argn("zeus-wifi-delay", &value, sizeof(value)) && value <= 600) gDelay = value;
  thread_t thread = THREAD_NULL;
  if (kernel_thread_start(wifiThread, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
  else LOG("no thread");
}
