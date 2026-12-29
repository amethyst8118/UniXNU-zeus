#!/usr/bin/env python3
"""zeus iOS 26.5.2 (23F84): build-zeus-legacy-display-27.py on the iPhone17,2 23F84 fileset (UniXNU-aston/sheng builder lineage;
BSD-2-Clause-Patent). Display, GOP presenter, keystore probe and key events, CPU frequency, display timing, and (2026-11-22) HID with touch and
buttons (hid-device-23F84-d94ap.json, tools/derive-hid-device-fixture.py). USB and GPU still need their own 23F84 class fixtures.

Bind the owned GOP backend to the original IOMobileFramebufferLegacy of the iOS 26.5.2 (23F84) fileset.

The class ABI (vtable targets and diversities, instance size, field offsets, original bindings) comes from the reviewed fixture
legacy-display-23F84-d94ap.json (derived from the 24A446 iPhone fixture, see its 'source'). The kernel is arm64e: every vtable entry of the owned subclass must carry the diversity the original
callers authenticate with, so every original slot is declared under a name whose discriminator is that slot's diversity. Original
code is bound at its fileset address plus the collection slide; no original instruction or vtable is changed.
"""
import hashlib
import json
import os
from pathlib import Path
import struct
import subprocess
import sys
from kernel_target import ARCH, IOS_VERSION, TRIPLE
if ARCH != 'arm64e' or IOS_VERSION.split('.')[0] != '26':
    raise SystemExit('This Legacy display builder only supports arm64e iOS 26 (23F84).')
ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / 'build/native-legacy-display'
OUT.mkdir(parents=True, exist_ok=True)
sys.path.insert(0, str(ROOT / 'kits/XnuPrelink'))
# The fileset the class fixtures belong to, chosen by the root OS volume of the selected profile (UNIXNU_ROOT_OS_UUID): iPad17,3
# (ipados-27.0.1-24A446, the reviewed records) or iPhone17,2 (ios-27.0.1-24A446: the same records ported with
# markakash/UniXNU-ishtar scripts/kc-port.py, every address verified, 0 failures). Each fixture must name that kernelcache.
# Two checks below also need fileset addresses: the IOMobileGraphicsFamily text the owned display's inherited slots must not reach
# (its __TEXT_EXEC + 0x5390 up to the page after it), and the start of the kernel's own __TEXT_EXEC, below which an inherited
# AppleUSBXHCI slot reaches a kext override (on iPad17,3 this selects the same 24 slots as the former 0xfffffe000b000000).
FILESETS = {'1A2E284A-0A7E-40A9-8F5D-35A1C1F44E9E': ('-23F84-d94ap', '2276364d028954a1152e721820f243f9400ce5d4b13c6d57f021f010afd1eabf',
                                                     (0xfffffff009d31470, 0xfffffff009d4e000), 0xfffffff00a644000)}
ROOT_OS = os.environ.get('UNIXNU_ROOT_OS_UUID', '').upper()
if ROOT_OS not in FILESETS:
    raise SystemExit(f'No class fixtures for the root OS volume {ROOT_OS or "(UNIXNU_ROOT_OS_UUID unset)"}')
FIXTURE_SUFFIX, FIXTURE_KERNELCACHE, FAMILY_TEXT, KERNEL_TEXT = FILESETS[ROOT_OS]


def fixture(name):
    path = Path(__file__).resolve().with_name(f'{name}{FIXTURE_SUFFIX}.json')
    record = json.loads(path.read_text())
    if record['kernelcache_sha256'] != FIXTURE_KERNELCACHE:
        raise SystemExit(f'{path.name} names kernelcache {record["kernelcache_sha256"]}, not {FIXTURE_KERNELCACHE}')
    return path, record


ABI_PATH, abi = fixture('legacy-display')
slide = int(abi['collection_slide'], 16)
# Original targets are fixed collection addresses. XnuPrelink recomputes the
# BTI/B adapter displacement after placing native text; no prior build is needed.
slots = [(int(t, 16), int(d, 16)) for t, d in abi['slots']]
D, R = abi['display'], abi['request']


def run(cmd, **kw):
    return subprocess.check_output([str(x) for x in cmd], timeout=300, **kw)


def require(v, why):
    if not v:
        raise SystemExit(why)


def sha(p):
    return hashlib.sha256(Path(p).read_bytes()).hexdigest()


def discriminator(name):
    """clang ptrauth_string_discriminator: SipHash-2-4 with the fixed key, modulo 0xffff, plus one."""
    mask = (1 << 64) - 1
    rotl = lambda x, b: ((x << b) | (x >> (64 - b))) & mask  # noqa: E731
    key = bytes([0xb5, 0xd4, 0xc9, 0xeb, 0x79, 0x10, 0x4a, 0x79, 0x6f, 0xec, 0x8b, 0x1b, 0x42, 0x87, 0x81, 0xd4])
    k0, k1 = struct.unpack('<2Q', key)
    v = [0x736f6d6570736575 ^ k0, 0x646f72616e646f6d ^ k1, 0x6c7967656e657261 ^ k0, 0x7465646279746573 ^ k1]

    def rounds(n):
        for _ in range(n):
            v[0] = (v[0] + v[1]) & mask; v[1] = rotl(v[1], 13) ^ v[0]; v[0] = rotl(v[0], 32)
            v[2] = (v[2] + v[3]) & mask; v[3] = rotl(v[3], 16) ^ v[2]
            v[0] = (v[0] + v[3]) & mask; v[3] = rotl(v[3], 21) ^ v[0]
            v[2] = (v[2] + v[1]) & mask; v[1] = rotl(v[1], 17) ^ v[2]; v[2] = rotl(v[2], 32)
    data = name.encode()
    full = len(data) & ~7
    for i in range(0, full, 8):
        m = struct.unpack_from('<Q', data, i)[0]
        v[3] ^= m; rounds(2); v[0] ^= m
    b = len(data) << 56 & mask
    for i, c in enumerate(data[full:]):
        b |= c << (8 * i)
    v[3] ^= b; rounds(2); v[0] ^= b; v[2] ^= 0xff; rounds(4)
    return (v[0] ^ v[1] ^ v[2] ^ v[3]) % 0xffff + 1


# Prototypes of the original slots the owned backend overrides or calls; every other slot is an opaque dispatch target.
PROTOTYPES = {
    'isMainDisplay': 'bool isMainDisplay()', 'getDotPitch': 'IOReturn getDotPitch(uint32_t *)',
    'supportedFrameInfo': 'IOReturn supportedFrameInfo(uint32_t,uint32_t *,char *,uint32_t *)=0',
    'getDisplayDimensions': 'void getDisplayDimensions(uint32_t *,uint32_t *)', 'startHardware': 'bool startHardware()',
    'kickSwapQueue': 'void kickSwapQueue()', 'completeCurrentSwap': 'void completeCurrentSwap()',
    'validateSwap': 'bool validateSwap(const OriginalLegacySwapRequest *)',
    'getRefreshAttributes': 'bool getRefreshAttributes(uint64_t *,bool)',
    'collectCompletionReports': 'IOReturn collectCompletionReports(uint32_t,void *,uint32_t *,uint32_t)=0',
    'applyStateRequest': 'int applyStateRequest(OriginalLegacyStateRequest *,bool)',
    # (24A446 slot numbers in these two comments; 23F84 slots come from the fixture.) Slot 366: swap_wait_gated calls it (this only, result logged) after a swap waited 5 s, then cancels its own queue (slot 367).
    'cancelSwapsAfterTimeout': 'bool cancelSwapsAfterTimeout()',
    # Slot 316 initializes optional family state and returns void; x0 is not an IOSurface result.
    'create_default_fb_surface': 'void create_default_fb_surface()'}
by_slot = {slot: name for name, slot in abi['methods'].items()}
pure = {i for i, (t, _) in enumerate(slots) if t == slots[abi['leaves'][0]][0]}
renames = []
for base, (name, suffix) in abi['names'].items():
    mangled = f'_ZN25IOMobileFramebufferLegacy{len(name)}{name}{suffix}'
    slot = abi['methods'].get(base) or int(base[len('opaque'):])
    require(discriminator(mangled) == slots[slot][1], f'Reviewed name {name} has the diversity of slot {slot}')
    renames.append(f'#define {base} {name}\n')
leaves = ' '.join(f'LEAF({i})' for i in abi['leaves'])
header = f'''// SPDX-License-Identifier: BSD-2-Clause-Patent
// Opaque ABI storage for the original iOS 26.5.2 (23F84) class, generated from {ABI_PATH.name}. Each original slot is declared
// under a name whose pointer-authentication discriminator is the original slot's diversity (the names below), so original
// callers authenticate the owned subclass's entries. Only qualified base prototypes may be called from source.
#pragma once
#include <IOKit/IOService.h>
#include <libkern/libkern.h>
extern "C" OSObject *native_legacy_default_surface_create(OSObject *,uint32_t,uint32_t);
struct OriginalLegacySwapRequest;
struct OriginalLegacyStateRequest {{uint32_t skipRequested,requested,skipPowered,powered;uint8_t changed;uint8_t pad[11];}};
static constexpr unsigned kLegacyVsyncClients={D['vsync_clients']};
static constexpr unsigned kRequestRect0={R['rect0']},kRequestRect1={R['rect1']},kRequestMasks={R['masks']},kRequestOptions={R['options']},kRequestDims={R['dims']},kRequestSurfaces={R['surfaces']},kRequestNext={R['next']};
#define NATIVE_LEGACY_LEAVES(LEAF) {leaves}
#define NATIVE_LEGACY_DEFAULT_SURFACE 1
#define NATIVE_LEGACY_CANCEL_SWAPS 1
static constexpr unsigned kLegacyDefaultSurface={D['default_surface']};
{''.join(renames)}class IOMobileFramebufferLegacy : public IOService {{
 OSDeclareAbstractStructors(IOMobileFramebufferLegacy)
 unsigned char originalPrivate[{abi['instance_size']}-sizeof(IOService)];
public:
 bool installDefaultSurface(uint32_t width,uint32_t height) {{
  auto self=reinterpret_cast<unsigned char *>(this);
  OSObject *root=nullptr,*surface=nullptr;
  memcpy(&surface,self+kLegacyDefaultSurface,sizeof(surface));
  if(surface)return true;
  memcpy(&root,self+{D['surface_root']},sizeof(root));
  if(!root)return false;
  surface=native_legacy_default_surface_create(root,width,height);
  if(!surface)return false;
  // Transfer the factory reference to the family; its stop path releases this field.
  memcpy(self+kLegacyDefaultSurface,&surface,sizeof(surface));
  return true;
 }}
 void installBootDimensions(uint32_t width,uint32_t height) {{
  memcpy(reinterpret_cast<unsigned char *>(this)+{D['width']},&width,4);memcpy(reinterpret_cast<unsigned char *>(this)+{D['height']},&height,4);
 }}
 const OriginalLegacySwapRequest *pendingSwapRequest() const {{
  const OriginalLegacySwapRequest *request=nullptr;
  memcpy(&request,reinterpret_cast<const unsigned char *>(this)+{D['head']},sizeof(request));return request;
 }}
 const OriginalLegacySwapRequest *queuedAfter(const OriginalLegacySwapRequest *request) const {{
  if(!request)return nullptr;
  const OriginalLegacySwapRequest *next=nullptr;
  memcpy(&next,reinterpret_cast<const unsigned char *>(request)+kRequestNext,sizeof(next));return next;
 }}
 // Tail queue: head {D['head']}, tail pointer {D['tail']}, each request's next {R['next']} and previous-link {R['prev']}; the head moves
 // to the current-swap slot {D['current']} for the original completion body.
 bool activateOnlyPendingSwap(const OriginalLegacySwapRequest *request) {{
  auto self=reinterpret_cast<unsigned char *>(this);
  auto bytes=reinterpret_cast<const unsigned char *>(request);
  const void *current=nullptr,*head=nullptr,*tail=nullptr,*next=nullptr,*previous=nullptr;
  memcpy(&current,self+{D['current']},8);memcpy(&head,self+{D['head']},8);memcpy(&tail,self+{D['tail']},8);
  if(!request || current || head!=request)return false;
  memcpy(&next,bytes+{R['next']},8);memcpy(&previous,bytes+{R['prev']},8);
  if(previous!=self+{D['head']})return false;
  if(next) {{
   const void *link=self+{D['head']};
   memcpy(const_cast<unsigned char *>(reinterpret_cast<const unsigned char *>(next))+{R['prev']},&link,8);
  }} else if(tail!=bytes+{R['next']})return false;
  memcpy(self+{D['current']},&request,8);
  if(next) {{memcpy(self+{D['head']},&next,8);}}
  else {{const void *empty=nullptr,*emptyTail=self+{D['head']};memcpy(self+{D['head']},&empty,8);memcpy(self+{D['tail']},&emptyTail,8);}}
  return true;
 }}
 void free() override;
 bool init(OSDictionary *properties=nullptr) override;
 IOReturn setProperties(OSObject *) override;
 void systemWillShutdown(IOOptionBits) override;
 IOService *probe(IOService *,SInt32 *) override;
 bool start(IOService *) override;
 void stop(IOService *) override;
 IOWorkLoop *getWorkLoop() const override;
 IOReturn newUserClient(task_t,void *,UInt32,IOUserClient **) override;
 IOReturn setPowerState(unsigned long,IOService *) override;
'''
for i in range(168, len(slots)):
    if i in by_slot:
        header += f' virtual {PROTOTYPES[by_slot[i]]};\n'
    elif i in pure:
        header += f' virtual __attribute__((noreturn)) void opaque{i}()=0;\n'
    else:
        header += f' virtual __attribute__((deprecated("Unclassified ABI: never call from source"))) void opaque{i}();\n'
header += f'}};\nstatic_assert(sizeof(IOMobileFramebufferLegacy)=={abi["instance_size"]},"Actual original instance extent");\n'
(OUT / 'OriginalLegacyFramebufferABI.h').write_text(header)
print(run(['python3', ROOT / 'scripts/build-arm-driver.py', 'NativeLegacyDisplay'], text=True), end='')



def macho(data):
    """Load commands, segments and sections of an arm64e relocatable object."""
    magic, cpu, _, _, count = struct.unpack_from('<5I', data)
    require(magic == 0xfeedfacf and cpu == 0x100000c, 'arm64 Mach-O object')
    commands, segments, offset = [], [], 32
    for _ in range(count):
        command, size = struct.unpack_from('<2I', data, offset)
        commands.append((command, offset, size))
        if command == 0x19:
            nsects = struct.unpack_from('<I', data, offset + 64)[0]
            sections = []
            for i in range(nsects):
                at = offset + 72 + 80 * i
                va, length, fileoff = struct.unpack_from('<QQI', data, at + 32)
                sections.append({'name': data[at:at + 16].rstrip(b'\0').decode(), 'va': va, 'size': length,
                                 'fileoff': fileoff, 'command_offset': at})
            segments.append({'sections': sections})
        offset += size
    return {'commands': commands, 'segments': segments}


obj = OUT / 'NativeLegacyDisplay.o'
raw = obj.read_bytes()
image = macho(raw)
st = next(p for c, p, _ in image['commands'] if c == 2)
sy, count, strings, _ = struct.unpack_from('<4I', raw, st + 8)
symbols = []
for i in range(count):
    ix, kind, section, _, va = struct.unpack_from('<IBBHQ', raw, sy + i * 16)
    symbols.append((raw[strings + ix:raw.index(b'\0', strings + ix)].decode(), va, kind))
vtable = next(va for name, va, _ in symbols if name == '__ZTV19NativeLegacyDisplay')
entries = {}
for segment in image['segments']:
    for sec in segment['sections']:
        if sec['va'] <= vtable < sec['va'] + sec['size']:
            ro, rc = struct.unpack_from('<2I', raw, sec['command_offset'] + 56)
            for i in range(rc):
                offset, bits = struct.unpack_from('<2I', raw, ro + i * 8)
                # extern, 8 bytes, ARM64_RELOC_AUTHENTICATED_POINTER
                if bits >> 27 & 1 and bits >> 25 & 3 == 3 and bits >> 28 == 11:
                    word = struct.unpack_from('<Q', raw, sec['fileoff'] + offset)[0]
                    entries[sec['va'] + offset] = (symbols[bits & 0xffffff][0], word)
compiled = [entries.get(vtable + 16 + i * 8) for i in range(len(slots))]
require(all(compiled) and vtable + 16 + len(slots) * 8 not in entries, f'Exact owned {len(slots)}-entry vtable')
for i, (name, word) in enumerate(compiled):
    require(word >> 63 and word >> 48 & 1 and word >> 49 & 3 == 0 and (word >> 32) & 0xffff == slots[i][1],
            f'Slot {i} ({name}) signed with IA, address diversity and the original diversity {slots[i][1]:#x}')
family = range(*FAMILY_TEXT)
bindings = {name: int(va, 16) + slide for name, va in abi['bindings'].items()}
owned, native = [], []
for i, (name, _) in enumerate(compiled):
    if name.startswith(('__ZN19NativeLegacyDisplay', '__ZNK19NativeLegacyDisplay')):
        owned.append(i)
    elif '25IOMobileFramebufferLegacy' in name:
        require(i not in pure, f'No unresolved original abstract target at slot {i}')
        require(bindings.get(name, slots[i][0] + slide) == slots[i][0] + slide, 'One original address per name')
        bindings[name] = slots[i][0] + slide
    else:
        require(i < 168 and slots[i][0] not in family, f'Slot {i} ({name}) is inherited unchanged by the original family')
        native.append(i)
require(pure <= set(owned), 'Every original abstract slot is implemented by the owned backend')
undefined = {n for n, _, k in symbols if k == 1 and 'IOMobileFramebufferLegacy' in n}
require(undefined <= set(bindings), 'Every original-class import is bound: ' + ', '.join(sorted(undefined - set(bindings))))

asm = OUT / 'original-bindings.S'
# Absolute symbols get no fixup: a pointer to one is neither signed nor moved. Every original function is therefore reached through
# an owned stub in kernel text (the vtable signs and moves it like any native code), whose branch lands on the original. Data
# symbols are reached through GOT entries, which keep their absolute value.
DATA = {'__ZN25IOMobileFramebufferLegacy10gMetaClassE', '__ZTV25IOMobileFramebufferLegacy'}
text, addresses = '.text\n.p2align 2\n', ''
for name, va in sorted(bindings.items()):
    target = f'{va:#x}'
    if name in DATA:
        # Reached through GOT entries: plain pointers that the emitter does not move.
        addresses += f'.globl {name}\n.set {name}, {va:#x}\n'
    else:
        # The absolute target lives in the other object, so the branch stays a relocation the linker resolves.
        addresses += f'.globl {name}.original\n.set {name}.original, {target}\n'
        text += f'.globl {name}\n{name}:\n bti c\n b {name}.original\n'
asm.write_text(text)
(OUT / 'original-addresses.S').write_text(addresses)
sdk = run(['xcrun', '--sdk', 'iphoneos', '--show-sdk-path'], text=True).strip()
run(['xcrun', 'clang', '-target', TRIPLE, '-isysroot', sdk, '-c', asm, '-o', OUT / 'original-bindings.o'])
run(['xcrun', 'clang', '-target', TRIPLE, '-isysroot', sdk, '-c', OUT / 'original-addresses.S', '-o', OUT / 'original-addresses.o'])
import shutil
llvm = Path(shutil.which('llvm-objcopy') or '/opt/homebrew/opt/llvm/bin/llvm-objcopy').parent
late = OUT / 'NativeLegacyDisplay.late.o'
run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func', '--globalize-symbol=__GLOBAL__sub_I_NativeLegacyDisplay.cpp', obj, late])

# The board probe and the owned support code, compiled with the kernel's own C++ flags.
r = json.loads((ROOT / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT/IOPlatformExpert.cpo.json').read_text().strip().rstrip(','))
source = ROOT / 'kits/sheng/LegacyDisplayProbe.cpp'


def compile_cpp(src, dst, extra=()):
    cmd, args, i = [], r['arguments'], 0
    while i < len(args):
        value = args[i]
        if value == r['file']:
            cmd.append(str(src))
        elif value == '-o':
            cmd += ['-o', str(dst)]
            i += 1
        elif value in ('-MF', '-MT', '-MJ'):
            i += 1
        elif value == '-Xclang' and args[i + 1].startswith('-W'):
            i += 1
        elif not value.startswith('-W'):
            cmd.append(value)
        i += 1
    cmd += ['-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter', '-Wno-unnecessary-virtual-specifier', '-Wno-c99-designator',
            '-Wno-reorder-init-list', '-Wno-deprecated-enum-enum-conversion', '-I', str(ROOT / '.cache/xnu-work/osfmk'), *extra]
    run(cmd, cwd=r['directory'])


def compile_c(src, dst, recipe='osfmk/DEVELOPMENT/startup.o.json', extra=()):
    """A C board core with the flags of one kernel C file (osfmk for the cores, bsd for the VFS readers)."""
    rc = json.loads((ROOT / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837' / recipe).read_text().strip().rstrip(','))
    cmd, args, i = [], rc['arguments'], 0
    while i < len(args):
        value = args[i]
        if value == rc['file']:
            cmd.append(str(src))
        elif value in ('-o', '-MF', '-MT', '-MJ'):
            if value == '-o':
                cmd += ['-o', str(dst)]
            i += 1
        elif value == '-Xclang' and args[i + 1].startswith('-W'):
            i += 1
        elif not value.startswith('-W'):
            cmd.append(value)
        i += 1
    cmd += ['-Wall', '-Wextra', '-Werror', '-mgeneral-regs-only', '-I', str(ROOT / '.cache/xnu-work/osfmk'), '-I', str(ROOT / 'kits/sheng'), *extra]
    run(cmd, cwd=rc['directory'])


compile_cpp(source, OUT / 'LegacyDisplayProbe.o')
support = OUT / 'LegacyDisplaySupport27.cpp'
support.write_text('''// SPDX-License-Identifier: BSD-2-Clause-Patent
// Generated by build-gop-legacy-display-27.py. The iPadOS 27 IOSurface has no allocation-size getter: bound the copy by the
// surface's memory descriptor instead. Board probes not yet built for iPadOS 27 start nothing.
#include <IOKit/IOMemoryDescriptor.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
extern "C" IOMemoryDescriptor *native_legacy_surface_descriptor(OSObject *);
extern "C" OSObject *native_legacy_surface_create(OSObject *,void *,OSDictionary *);
extern "C" IOReturn native_legacy_surface_allocate(OSObject *);
extern "C" uint64_t native_legacy_surface_width(OSObject *),native_legacy_surface_height(OSObject *);
extern "C" uint64_t native_legacy_surface_stride(OSObject *);
extern "C" uint32_t native_legacy_surface_format(OSObject *),native_legacy_surface_planes(OSObject *);
extern "C" OSObject *native_legacy_default_surface_create(OSObject *root,uint32_t width,uint32_t height) {
    if(!root || !width || !height || width>16384 || height>16384)return nullptr;
    const uint64_t stride=(uint64_t(width)*4+127)&~uint64_t(127);
    const uint64_t bytes=(stride*height+4095)&~uint64_t(4095);
    OSDictionary *properties=OSDictionary::withCapacity(6);
    if(!properties)return nullptr;
    const char *keys[]={"IOSurfaceWidth","IOSurfaceHeight","IOSurfaceBytesPerRow",
                        "IOSurfaceBytesPerElement","IOSurfacePixelFormat","IOSurfaceAllocSize"};
    const uint64_t values[]={width,height,stride,4,0x42475241,bytes};
    bool valid=true;
    for(unsigned i=0;i<6 && valid;++i) {
        OSNumber *number=OSNumber::withNumber(values[i],64);
        valid=number && properties->setObject(keys[i],number);
        if(number)number->release();
    }
    OSObject *surface=valid?native_legacy_surface_create(root,nullptr,properties):nullptr;
    properties->release();
    if(!surface){printf("sheng-fb: default surface factory failed\\n");return nullptr;}
    IOReturn status=native_legacy_surface_allocate(surface);
    IOMemoryDescriptor *memory=native_legacy_surface_descriptor(surface);
    valid=status==kIOReturnSuccess && memory && memory->getLength()>=bytes &&
          native_legacy_surface_width(surface)==width && native_legacy_surface_height(surface)==height &&
          native_legacy_surface_stride(surface)==stride && native_legacy_surface_format(surface)==0x42475241 &&
          native_legacy_surface_planes(surface)==0;
    printf("sheng-fb: default surface %p status 0x%x valid %u %ux%u stride %llu bytes %llu\\n",
           surface,status,valid,width,height,stride,bytes);
    if(!valid){surface->release();return nullptr;}
    return surface;
}
extern "C" uint64_t native_legacy_surface_allocation(OSObject *surface) {
    IOMemoryDescriptor *memory=native_legacy_surface_descriptor(surface);return memory?memory->getLength():0;
}
// The board diagnostic page is not drawn on iPadOS 27: the keystore service's extension rows go nowhere.
extern "C" {char boot_progress_ext[8][48];}
// No boot progress animation runs on iPadOS 27: the scanout is always free and no pulse anchors to the framebuffer.
extern "C" int boot_progress_prepare_scanout(void) {return 1;}
extern "C" void boot_progress_cancel_scanout(void) {}
extern "C" void boot_progress_stage(const char *) {}
extern "C" int boot_progress_pulse_anchor(uintptr_t,uint64_t,unsigned,unsigned,unsigned) {return 0;}
''')
compile_cpp(support, OUT / 'LegacyDisplaySupport27.o')
# The keystore state service (AppleKeyStoreState) and its probe, as aston: KeyStoreProbe.cpp is the board package's (kits/sheng);
# boot-args offline-key-events=1 sheng-aks=1 register the owned AppleKeyStore (no passcode, unlocked) for SpringBoard and keybagd.
keystore_source = ROOT / 'kits/sheng/KeyStoreProbe.cpp'
compile_cpp(keystore_source, OUT / 'KeyStoreProbe.o')
# CPU frequency (sheng CpuFreqProbe, zeus clusters): sheng_cpufreq_probe, cpufreq=<mode>; needs zzye-sheng-cpu-idle.patch.
compile_cpp(ROOT / 'kits/sheng/CpuFreqProbe.cpp', OUT / 'CpuFreqProbe.o')
# Display controller timing (sheng DisplayTimingProbe): sheng_dpu_probe, dpu=<1..3>; [dpu] rows in BootLog with log-display=1.
compile_cpp(ROOT / 'kits/sheng/DisplayTimingProbe.cpp', OUT / 'DisplayTimingProbe.o')
# zeus touch (docs/TOUCH-PLAN.md): native_touch_probe, staged by sheng-touch=<n> (STM FTS over SPI, no Apple classes).
compile_cpp(ROOT / 'kits/sheng/ZeusTouchProbe.cpp', OUT / 'ZeusTouchProbe.o')
# zeus power/volume buttons: sheng_buttons_probe (sheng-buttons=1) polls the PMK8350 PON and PM8350 GPIO 6 over SPMI and owns
# native_buttons_set_sink, NativeHidInput's report-2 sink.
compile_cpp(ROOT / 'kits/sheng/ZeusButtonProbe.cpp', OUT / 'ZeusButtonProbe.o')
# zeus Wi-Fi power and PCIe link (Tab S8 port): sheng_wifi_probe, staged by zeus-wifi=<n>, default off.
compile_cpp(ROOT / 'kits/sheng/ZeusWifiProbe.cpp', OUT / 'ZeusWifiProbe.o')
# The Wi-Fi driver (Linux ath11k on UniXNU's Ath12kWifi module), built once by scripts/build-zeus-wifi-driver.py; the module's headers come with it.
wifi_module = Path(os.environ.get('ZEUS_WIFI_MODULE', Path.home() / 'zeus-next/wifi-module'))
wifi_driver = sorted((wifi_module / 'zeus/driver').glob('*.o'))
assert len(wifi_driver) >= 100, f'no Wi-Fi driver in {wifi_module}: run scripts/build-zeus-wifi-driver.py'
compile_cpp(ROOT / 'kits/sheng/ZeusWifiStack.cpp', OUT / 'ZeusWifiStack.o', extra=['-I', wifi_module / 'ath11k/include', '-mgeneral-regs-only'])
# en0 and iOS's Wi-Fi requests (sheng WifiNet, 23F84 layouts): its classes are registered when the radio is ready (ZeusWifiStack.cpp netStart).
compile_cpp(ROOT / 'kits/sheng/WifiNet.cpp', OUT / 'WifiNet.o', extra=['-I', wifi_module / 'ath11k/include'])
wifi_net_late = OUT / 'WifiNet.late.o'
run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func', '--globalize-symbol=__GLOBAL__sub_I_WifiNet.cpp', OUT / 'WifiNet.o', wifi_net_late])
compile_c(ROOT / 'kits/sheng/MhiBoot.c', OUT / 'MhiBoot.o')
compile_c(ROOT / 'kits/sheng/ZeusWifiFirmware.c', OUT / 'ZeusWifiFirmware.o', recipe='bsd/DEVELOPMENT/dlil.o.json', extra=['-Wno-unknown-warning-option'])
compile_c(ROOT / 'kits/sheng/ZeusLsStore.c', OUT / 'ZeusLsStore.o', recipe='bsd/DEVELOPMENT/dlil.o.json', extra=['-Wno-unknown-warning-option'])
# GPU memory pool outside the kernel's window (sheng GpuMemoryPool, zeus allow-list): sheng_gpu_pool_probe.
compile_cpp(ROOT / 'kits/sheng/GpuMemoryPool.cpp', OUT / 'GpuMemoryPool.o')
# zeus GPU power probe (sheng GpuPowerProbe, SM8450 facts): sheng_gpu_power_probe, staged by gpu-power=<n>, default off.
gpu_includes = [x for d in ('drivers/Adreno740', 'kits/ArmSmmu4K', 'kits/AdrenoFirmware', 'kits/AdrenoPM4') for x in ('-I', str(ROOT / d))]
compile_cpp(ROOT / 'kits/sheng/ZeusGpuProbe.cpp', OUT / 'ZeusGpuProbe.o', gpu_includes)
# The GPU objects keep their data out of the kernel's shared __DATA sections (see build-zeus-adreno.py).
gpu_probe = bytearray((OUT / 'ZeusGpuProbe.o').read_bytes())
for old_name, new_name in ((b'__common', b'__zadr_common'), (b'__bss', b'__zadr_bss'), (b'__data', b'__zadr_data'), (b'__const', b'__zadr_const')):
    name = old_name.ljust(16, b'\0') + b'__DATA'.ljust(16, b'\0')
    at = gpu_probe.find(name)
    while at >= 0:
        gpu_probe[at:at + 16] = new_name.ljust(16, b'\0')
        at = gpu_probe.find(name, at + 32)
(OUT / 'ZeusGpuProbe.o').write_bytes(gpu_probe)
# The GPU firmware is private (never in this repository): embedded from ZEUS_GPU_FIRMWARE or ~/zeus-firmware when present, else empty.
gpu_firmware_dir = Path(os.environ.get('ZEUS_GPU_FIRMWARE', Path.home() / 'zeus-firmware'))
gpu_firmware_source = '#include <stddef.h>\n#include <stdint.h>\n'
for symbol, name in (('zeus_gmu_firmware', 'gmu_gen70000.bin'), ('zeus_gpu_sqe', 'a730_sqe.fw'), ('zeus_gpu_zap_mdt', 'a730_zap.mdt'), ('zeus_gpu_zap_b01', 'a730_zap.b01')):
    data = (gpu_firmware_dir / name).read_bytes() if (gpu_firmware_dir / name).is_file() else b''
    gpu_firmware_source += f'const uint8_t {symbol}[] = {{' + (','.join(map(str, data)) or '0') + f'}};\nconst size_t {symbol}_size = {len(data)};\n'
    print(f'zeus GPU firmware {name}: {len(data)} bytes')
gmu_source = OUT / 'ZeusGpuFirmware.c'
gmu_source.write_text(gpu_firmware_source)
compile_c(gmu_source, OUT / 'ZeusGpuFirmware.o')
# zeus USB debug channel (ZeusUsbEth.c): its own DWC3 gadget, no Apple USB classes, so no 23F84 fixture is needed.
# zeus-usbeth=2 starts it; zeusacm=1 makes it a CDC ACM serial port carrying the kernel log (zeta's USB log idea)
# instead of USB Ethernet + UDP. BSD net recipe for the ifnet/mbuf/socket KPIs.
compile_c(ROOT / 'kits/sheng/ZeusUsbEth.c', OUT / 'ZeusUsbEth.o', recipe='bsd/DEVELOPMENT/dlil.o.json',
          extra=['-Wno-unknown-warning-option'])
print(run(['python3', ROOT / 'scripts/build-arm-driver.py', 'NativeKeyStoreEvents'], text=True), end='')
keyevents = ROOT / 'build/apple-key-store-state'
keyevents_late = keyevents / 'NativeKeyStoreEvents.late.o'
run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func', '--globalize-symbol=__GLOBAL__sub_I_NativeKeyStoreEvents.cpp',
     keyevents / 'NativeKeyStoreEvents.o', keyevents_late])
print(run(['python3', ROOT / 'scripts/build-arm-driver.py', 'NativeGOPPresenter'], text=True), end='')
gop = ROOT / 'build/native-gop-presenter'
gop_late = gop / 'NativeGOPPresenter.late.o'
run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func', '--globalize-symbol=__GLOBAL__sub_I_NativeGOPPresenter.cpp',
     gop / 'NativeGOPPresenter.o', gop_late])

# zeus: the probes of the parts this builder leaves out start nothing. An undefined weak import is a hard link error on
# arm64e, so each one is defined.
stubs = OUT / 'ZeusDisplayStubs.cpp'
stubs.write_text('''// SPDX-License-Identifier: BSD-2-Clause-Patent
// Generated by build-zeus-legacy-display-26.py: board parts zeus does not build yet on iOS 26.
#include <IOKit/IOService.h>
#include <IOKit/IOMemoryDescriptor.h>
extern "C" {
void sheng_bluetooth_probe(void) {}
void sheng_adsp_probe(void) {}
void sheng_battery_probe(void) {}
void sheng_audio_probe(void) {}
void sheng_backlight_probe(void) {}
void aston_boot_screen_probe(void) {}
// While no GPU is published every frame is already written when its swap arrives (submitted == retired).
// iOS 26: Apple USB is not built yet (it needs 23F84 class fixtures): its probe, called by native_legacy_display_late_probe,
// starts nothing. HID (hid-device-23F84-d94ap.json), touch, buttons and the GPU probe/pool/firmware are built here.
void sheng_usb_probe(void) {}
// GPU (2026-11-22, as the 27 builder): the Adreno driver core (CONFIG_XNU_NATIVE_ADRENO, build-zeus-adreno.py) defines the trace and
// the published service; while no GPU is published every frame is already written when its swap arrives (submitted == retired).
// iokit_physical_descriptor_close_notify comes from the kernel (patches/xnu-12377/gpupool-device-pager-close.patch).
// UniXNU 45d3308c hooks of board parts zeus does not have: each answers as if absent (no DPU backend, no UBWC companions, no sleep).
bool native_dpu_ubwc_ready(void) {return false;}
bool native_dpu_retain_ubwc_companion(uint64_t,IOMemoryDescriptor **,uint32_t *,uint32_t *,uint32_t *,uint32_t *) {return false;}
bool native_dpu_query_ubwc_surface(uint64_t,uint32_t *,uint32_t *,uint32_t *,uint32_t *) {return false;}
bool native_dpu_ubwc_companion_matches(uint64_t,const IOMemoryDescriptor *,bool active) {return !active;}
void native_dpu_set_scanout_slot(unsigned,uint64_t) {}
uint64_t native_legacy_surface_plane_offset(OSObject *,uint32_t) {return 0;}
uint64_t native_legacy_surface_plane_stride(OSObject *,uint32_t) {return 0;}
uint64_t native_legacy_surface_plane_width(OSObject *,uint32_t) {return 0;}
uint64_t native_legacy_surface_plane_height(OSObject *,uint32_t) {return 0;}
uint64_t native_legacy_surface_plane_element(OSObject *,uint32_t) {return 0;}
uint64_t native_legacy_surface_plane_size(OSObject *,uint32_t) {return 0;}
OSObject *native_legacy_surface_copy_value(OSObject *,const char *,uint32_t *) {return nullptr;}
IOReturn qcom_dsi_backlight_set_level(int32_t) {return kIOReturnUnsupported;}
IOReturn qcom_dsi_backlight_set_nits(int32_t) {return kIOReturnUnsupported;}
IOReturn sheng_backlight_set_level(int32_t) {return kIOReturnUnsupported;}
void sheng_gpu_note_display_wait(void) {}
void sheng_sched_note_gpu_client_thread(void) {}
bool sheng_sched_has_active_gpu_render(void) {return false;}
volatile uint32_t sheng_system_sleeping=0,native_external_display_active=0;
void native_aks_call_detail(uint32_t,uint32_t,uint64_t,int32_t) {}
int native_aks_per_user_not_found(void) {return -1;}
int native_aks_soft_screen_lock(void) {return -1;}
IOService *native_adreno_published_service();
bool native_adreno_fences_detail_driver(uint32_t *,uint32_t *,uint32_t *);
bool native_adreno_fences_driver(uint32_t *,uint32_t *);
bool native_adreno_fences_detail(uint32_t *submitted,uint32_t *retired,uint32_t *detail) {
    if(native_adreno_published_service())return native_adreno_fences_detail_driver(submitted,retired,detail);
    if(detail){detail[0]=detail[1]=detail[2]=0;}
    if(submitted)*submitted=0;if(retired)*retired=0;return true;
}
bool native_adreno_fences(uint32_t *submitted,uint32_t *retired) {
    if(native_adreno_published_service())return native_adreno_fences_driver(submitted,retired);
    if(submitted)*submitted=0;if(retired)*retired=0;return true;
}
}
''')
compile_cpp(stubs, OUT / 'ZeusDisplayStubs.o')
# The owned IOHIDDevice (ShengHidInput/NativeHidInput.cpp), source-API compiled by build-zeus-hid-source.py, then its IOHIDDevice
# vtable and symbols bound to the fileset's original IOHIDDevice through the hid-device fixture (as aston). HidInputProbe.cpp
# publishes it on IOHIDResource. No touch transport here: ZeusTouchProbe reads the FTS and fills the native_touch_* globals.
DEVICE = Path(os.environ.get('UNIXNU_DEVICE') or ROOT.parents[0] / 'device')
run(['python3', ROOT / 'scripts/build-zeus-hid-source.py', '--tree', ROOT, '--device', DEVICE])
SRC = ROOT / 'build/zeus-hid'
HID_PATH, hid_abi = fixture('hid-device')
hid_slots = [(int(t, 16), int(d, 16)) for t, d in hid_abi['slots']]
# __cxa_pure_virtual: the most common target of the display vtable (23F84 moved it off 24A446's slot 214).
import collections
PURE, pure_count = collections.Counter(t for t, _ in slots).most_common(1)[0]
require(pure_count >= 5, f'pure virtual target {PURE:#x} only {pure_count} times in the display vtable')
hid_pure = {i for i, (t, _) in enumerate(hid_slots) if t == PURE}


def object_symbols(data):
    commands = macho(data)['commands']
    st = next(p for c, p, _ in commands if c == 2)
    sy, count, strings, _ = struct.unpack_from('<4I', data, st + 8)
    found = []
    for i in range(count):
        ix, kind, _, _, va = struct.unpack_from('<IBBHQ', data, sy + i * 16)
        found.append((data[strings + ix:data.index(b'\0', strings + ix)].decode(), va, kind))
    return found


def object_vtable(data, found, name, count):
    """[(symbol, signed word)] of the first count entries of vtable name (authenticated pointer relocations)."""
    va = next(v for n, v, _ in found if n == name)
    entries = {}
    for segment in macho(data)['segments']:
        for sec in segment['sections']:
            if sec['va'] <= va < sec['va'] + sec['size']:
                ro, rc = struct.unpack_from('<2I', data, sec['command_offset'] + 56)
                for i in range(rc):
                    offset, bits = struct.unpack_from('<2I', data, ro + i * 8)
                    if bits >> 27 & 1 and bits >> 25 & 3 == 3 and bits >> 28 == 11:
                        entries[sec['va'] + offset] = (found[bits & 0xffffff][0],
                                                       struct.unpack_from('<Q', data, sec['fileoff'] + offset)[0])
    return [entries.get(va + 16 + i * 8) for i in range(count)]


hid_raw = (SRC / 'NativeHidInput.o').read_bytes()
hid_found = object_symbols(hid_raw)
hid_bindings = {n: int(v, 16) + slide for n, v in hid_abi['bindings'].items()}
by_diversity = {}
for i, (_, d) in enumerate(hid_slots):
    by_diversity.setdefault(d, []).append(i)
hid_vtables = [n for n, _, k in hid_found if n.startswith('__ZTV') and k != 1 and '9MetaClassE' not in n]
slot_of = {}
for vt_name in hid_vtables:
    for i, entry in enumerate(object_vtable(hid_raw, hid_found, vt_name, len(hid_slots))):
        if entry and '11IOHIDDevice' in entry[0]:
            require(slot_of.setdefault(entry[0], i) == i, f'{entry[0]}: one slot in every owned vtable')
for name in sorted({n for n, _, k in hid_found if k == 1 and ('11IOHIDDevice' in n)} - set(hid_bindings)):
    if name in slot_of:
        slot = slot_of[name]
    else:
        matches = by_diversity.get(discriminator(name[1:]), [])
        require(len(matches) == 1, f'{name}: one original IOHIDDevice slot with its discriminator')
        slot = matches[0]
    require(slot not in hid_pure, f'{name}: not an abstract original slot')
    hid_bindings[name] = hid_slots[slot][0] + slide
for vt_name in hid_vtables:
    entries = object_vtable(hid_raw, hid_found, vt_name, len(hid_slots))
    require(all(entries), f'{vt_name}: at least the {len(hid_slots)} IOHIDDevice entries')
    for i, (name, word) in enumerate(entries):
        require(word >> 63 and word >> 48 & 1 and word >> 49 & 3 == 0 and (word >> 32) & 0xffff == hid_slots[i][1],
                f'{vt_name} slot {i} ({name}) signed with the original diversity {hid_slots[i][1]:#x}')
        if '11IOHIDDevice' in name:
            require(hid_bindings.get(name) == hid_slots[i][0] + slide, f'{vt_name} slot {i} ({name}) is the original entry')
HID_DATA = {'__ZN11IOHIDDevice10gMetaClassE', '__ZTV11IOHIDDevice'}
hid_text, hid_addresses = '.text\n.p2align 2\n', ''
for name, va in sorted(hid_bindings.items()):
    if name in HID_DATA:
        hid_addresses += f'.globl {name}\n.set {name}, {va:#x}\n'
    else:
        hid_addresses += f'.globl {name}.original\n.set {name}.original, {va:#x}\n'
        hid_text += f'.globl {name}\n{name}:\n bti c\n b {name}.original\n'
(OUT / 'hid-bindings.S').write_text(hid_text)
(OUT / 'hid-addresses.S').write_text(hid_addresses)
for stem in ('hid-bindings', 'hid-addresses'):
    run(['xcrun', 'clang', '-target', TRIPLE, '-isysroot', sdk, '-c', OUT / (stem + '.S'), '-o', OUT / (stem + '.o')])
hid_late = OUT / 'NativeHidInput.late.o'
run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func', '--globalize-symbol=__GLOBAL__sub_I_NativeHidInput.cpp',
     SRC / 'NativeHidInput.o', hid_late])
compile_cpp(ROOT / 'kits/sheng/HidInputProbe.cpp', OUT / 'HidInputProbe.o')
print(f'HID: {len(hid_bindings)} original IOHIDDevice bindings, vtables {hid_vtables} match the original diversities')
archive = OUT / 'libNativeLegacyDisplay.late.a'
archive.unlink(missing_ok=True)
run(['xcrun', 'ar', 'rcs', archive, late, OUT / 'original-bindings.o', OUT / 'original-addresses.o', OUT / 'LegacyDisplayProbe.o',
     OUT / 'LegacyDisplaySupport27.o', gop_late, OUT / 'ZeusDisplayStubs.o', OUT / 'KeyStoreProbe.o', keyevents_late,
     OUT / 'CpuFreqProbe.o', OUT / 'DisplayTimingProbe.o', OUT / 'ZeusUsbEth.o', OUT / 'ZeusTouchProbe.o',
     OUT / 'ZeusButtonProbe.o', hid_late, OUT / 'hid-bindings.o', OUT / 'hid-addresses.o', OUT / 'HidInputProbe.o',
     OUT / 'GpuMemoryPool.o', OUT / 'ZeusWifiProbe.o', OUT / 'MhiBoot.o', OUT / 'ZeusWifiFirmware.o', OUT / 'ZeusLsStore.o', OUT / 'ZeusWifiStack.o', wifi_net_late, *wifi_driver,
     OUT / 'ZeusGpuProbe.o', OUT / 'ZeusGpuFirmware.o'])
sources = [ROOT / 'drivers/GopFramebuffer/NativeLegacyDisplay.cpp', ROOT / 'drivers/GopFramebuffer/NativeLegacyRequest.h',
           ROOT / 'drivers/GopFramebuffer/NativeGOPPresenter.cpp', ROOT / 'drivers/GopFramebuffer/NativeGOPWire.h',
           ROOT / 'drivers/GopFramebuffer/NativeHalfCodes.h', source, ABI_PATH, keystore_source]


def source_name(path):
    try:
        return str(path.relative_to(ROOT))
    except ValueError:
        return str(path)


(OUT / 'build-report.json').write_text(json.dumps(dict(
    source_sha256={source_name(p): sha(p) for p in sources}, generated_abi_sha256=sha(OUT / 'OriginalLegacyFramebufferABI.h'),
    kernelcache_sha256=abi['kernelcache_sha256'], compiled_object_sha256=sha(obj), archive_sha256=sha(archive),
    bindings={n: hex(v) for n, v in bindings.items()}, virtual_entries=len(slots), owned_entries=owned,
    inherited_native_entries=native, original_bindings='fixed-collection-addresses', original_instructions_modified=False), indent=2) + '\n')
print(f'Built the owned Legacy backend on the iOS 26 class: {len(owned)} owned, {len(native)} native, {len(bindings)} original bindings')
